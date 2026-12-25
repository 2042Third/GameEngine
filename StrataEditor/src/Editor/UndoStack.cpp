#include "Editor/UndoStack.h"

#include "Editor/SceneEdit.h"

#include <Strata/Core/Log.h>

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace Strata
{

	UndoStack::UndoStack(size_t capacity)
		: m_Capacity(std::max<size_t>(capacity, 1))
	{
	}

	bool UndoStack::Execute(Scope<EditorAction> action, std::string* outError)
	{
		if (!action)
			return false;
		if (!action->Execute(outError))
			return false;
		Push(std::move(action));
		return true;
	}

	void UndoStack::Record(Scope<EditorAction> action)
	{
		if (action)
			Push(std::move(action));
	}

	void UndoStack::AddObserver(UndoStackObserver* observer)
	{
		if (observer && std::find(m_Observers.begin(), m_Observers.end(), observer) == m_Observers.end())
			m_Observers.push_back(observer);
	}

	void UndoStack::RemoveObserver(UndoStackObserver* observer)
	{
		std::erase(m_Observers, observer);
	}

	void UndoStack::NotifyApplied(const EditorAction& action, bool undone, bool merged)
	{
		for (UndoStackObserver* observer : m_Observers)
			observer->OnApplied(action, undone, merged);
	}

	void UndoStack::Push(Scope<EditorAction> action)
	{
		if (m_Group)
		{
			// Applied already: the observer hears it now, the history gets it with the group.
			m_Version++;
			const EditorAction& added = *action;
			m_Group->Add(std::move(action));
			NotifyApplied(added, false);
			return;
		}
		m_RecordCount++;
		m_Version++;
		// Recording after undoing discards the undone actions; a save point among them becomes unreachable. They are kept for as
		// long as the new step may turn out to be none (CutRedo).
		std::optional<CutRedo> cut;
		if (m_Position < m_Entries.size())
		{
			cut.emplace();
			for (size_t index = m_Position; index < m_Entries.size(); index++)
				cut->Entries.push_back(std::move(m_Entries[index]));
			if (m_SavedPosition != c_NoSavePoint && m_SavedPosition > m_Position)
				cut->SavedOffset = m_SavedPosition - m_Position;
			m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(m_Position), m_Entries.end());
			if (m_SavedPosition != c_NoSavePoint && m_SavedPosition > m_Position)
				m_SavedPosition = c_NoSavePoint;
			m_MergeBroken = true;
		}

		if (!m_MergeBroken && m_Position > 0 && m_SavedPosition != m_Position && m_Entries.back().Action->MergeWith(*action))
		{
			// Absorbed into the latest step (never across the save point, so saving ends a drag's step). A step that now
			// changes nothing is dropped, and the next edit starts a step of its own. Either way the scene holds what the
			// latest step describes now (a dropped one: what it started from).
			NotifyApplied(*m_Entries.back().Action, false, true);
			m_LastRecordedSerial = m_Entries.back().Serial;
			if (m_Entries.back().Action->IsNoOp())
			{
				m_LastRecordedSerial = 0;
				m_Entries.pop_back();
				m_Position--;
				m_MergeBroken = true;
				RestoreRedo(std::exchange(m_CutRedo, std::nullopt));
			}
			return;
		}

		if (cut)
			cut->Step = m_NextSerial;
		m_CutRedo = std::move(cut);
		m_LastRecordedSerial = m_NextSerial;
		m_Entries.push_back({ std::move(action), m_NextSerial++ });
		m_Position = m_Entries.size();
		m_MergeBroken = false;
		NotifyApplied(*m_Entries.back().Action, false);
		if (m_Entries.size() > m_Capacity)
		{
			// A save point before the dropped step stays at the front when that step did not change the scene (a material
			// edit): the scene there is the saved one. After a dropped scene edit, the saved scene can no longer be reached.
			const bool dropsSceneChange = m_Entries.front().Action->ChangesScene();
			if (dropsSceneChange)
				m_SceneTrims++;
			m_Entries.pop_front();
			m_Position--;
			if (m_SavedPosition == 0)
				m_SavedPosition = dropsSceneChange ? c_NoSavePoint : 0;
			else if (m_SavedPosition != c_NoSavePoint)
				m_SavedPosition--;
		}
	}

	void UndoStack::RestoreRedo(std::optional<CutRedo> cut)
	{
		if (!cut || m_Position != m_Entries.size())
			return;
		for (Entry& entry : cut->Entries)
			m_Entries.push_back(std::move(entry));
		if (cut->SavedOffset && m_SavedPosition == c_NoSavePoint)
			m_SavedPosition = m_Position + *cut->SavedOffset;
	}

	bool UndoStack::BeginGroup(std::string name)
	{
		if (m_Group)
			return false;
		m_Group = CreateScope<EditorActionGroup>(name);
		m_GroupName = std::move(name);
		return true;
	}

	bool UndoStack::EndGroup()
	{
		if (!m_Group)
			return false;
		Scope<EditorActionGroup> group = std::move(m_Group);
		m_Group.reset();
		if (group->IsEmpty())
			return false;
		// A step of its own, after whatever came before it; the observer heard its actions as they were applied.
		m_MergeBroken = true;
		std::vector<UndoStackObserver*> observers;
		observers.swap(m_Observers);
		Push(std::move(group));
		m_Observers.swap(observers);
		BreakMerge();
		return true;
	}

	bool UndoStack::CancelGroup(std::string* outError)
	{
		if (!m_Group)
			return true;
		if (m_Group->IsEmpty())
		{
			m_Group.reset();
			return true;
		}
		if (!m_Group->Undo(outError))
		{
			// Still applied: kept as the group's step, so that undo can try again once what blocks it is gone.
			EndGroup();
			return false;
		}
		m_Version++;
		NotifyApplied(*m_Group, true);
		m_Group.reset();
		return true;
	}

	bool UndoStack::Undo(std::string* outError)
	{
		if (m_Group)
		{
			if (outError)
				*outError = "Undo is not available while a batch runs (editor.batch makes its steps one undo step)";
			return false;
		}
		if (!CanUndo())
		{
			if (outError)
				*outError = "Nothing to undo";
			return false;
		}
		std::string error;
		if (!m_Entries[m_Position - 1].Action->Undo(&error))
		{
			// The step stays applied: nothing changed, and undoing it again works once what blocks it is gone. What never can be
			// undone any more goes instead, or it would keep the steps before it out of reach.
			std::string message = fmt::format("Undo of '{}' failed: {}", m_Entries[m_Position - 1].Action->GetName(), error);
			const OutdatedParts outdated = m_Entries[m_Position - 1].Action->DropOutdated();
			if (outdated == OutdatedParts::All)
			{
				message += m_Position > 1 ? ". This step left the history: undo again for the one before it" : ". This step left the history";
				m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(m_Position - 1));
				// It changed nothing in the scene, so the states before and after it are one.
				if (m_SavedPosition != c_NoSavePoint && m_SavedPosition >= m_Position)
					m_SavedPosition--;
				m_Position--;
			}
			else if (outdated == OutdatedParts::Some)
			{
				message += ". That part left the step: undo again for the rest of it";
			}
			ST_ERROR("{}", message);
			if (outError)
				*outError = message;
			m_MergeBroken = true;
			if (outdated != OutdatedParts::None)
			{
				BreakMerge();
				m_Version++;
			}
			return false;
		}
		m_Version++;
		m_Position--;
		BreakMerge();
		NotifyApplied(*m_Entries[m_Position].Action, true);
		return true;
	}

	bool UndoStack::DropLatest(std::string* outError)
	{
		std::optional<CutRedo> cut = m_CutRedo && m_CutRedo->Step == GetLatestSerial() ? std::exchange(m_CutRedo, std::nullopt) : std::nullopt;
		if (!Undo(outError))
			return false;
		m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(m_Position), m_Entries.end());
		if (m_SavedPosition != c_NoSavePoint && m_SavedPosition > m_Position)
			m_SavedPosition = c_NoSavePoint;
		RestoreRedo(std::move(cut));
		return true;
	}

	bool UndoStack::Redo(std::string* outError)
	{
		if (m_Group)
		{
			if (outError)
				*outError = "Redo is not available while a batch runs (editor.batch makes its steps one undo step)";
			return false;
		}
		if (!CanRedo())
		{
			if (outError)
				*outError = "Nothing to redo";
			return false;
		}
		// Also a failed redo changes the history (it drops the steps it cannot apply).
		m_Version++;
		std::string error;
		if (!m_Entries[m_Position].Action->Execute(&error))
		{
			// The world changed in a way the action cannot be reapplied to: drop it and everything after it.
			const std::string message = fmt::format("Redo of '{}' failed: {}", m_Entries[m_Position].Action->GetName(), error);
			ST_ERROR("{}", message);
			if (outError)
				*outError = message;
			m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(m_Position), m_Entries.end());
			if (m_SavedPosition != c_NoSavePoint && m_SavedPosition > m_Position)
				m_SavedPosition = c_NoSavePoint;
			return false;
		}
		m_Position++;
		m_MergeBroken = true;
		NotifyApplied(*m_Entries[m_Position - 1].Action, false);
		return true;
	}

	bool UndoStack::GoTo(size_t position)
	{
		if (position > m_Entries.size() || m_Group)
			return false;
		while (m_Position > position)
		{
			if (!Undo())
				return false;
		}
		while (m_Position < position)
		{
			if (!Redo())
				return false;
		}
		return true;
	}

	bool UndoStack::CombineLatest(uint64_t firstSerial, std::string name)
	{
		if (m_Group || m_Position != m_Entries.size())
			return false;
		const std::optional<size_t> first = FindSerial(firstSerial);
		if (!first || *first + 1 >= m_Position)
			return false;
		// The combined step takes the latest step's serial: a serial names the state after its step (SavePoint), and the state
		// after the combined step is the latest's. The serials of the steps before it go with the states they named, so that a
		// save taken among them (finishing later) never marks the combined step saved.
		const uint64_t latestSerial = m_Entries.back().Serial;
		Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>(std::move(name));
		for (size_t index = *first; index < m_Entries.size(); index++)
		{
			// What was recorded last is in the combined step now.
			if (m_LastRecordedSerial == m_Entries[index].Serial)
				m_LastRecordedSerial = latestSerial;
			group->Add(std::move(m_Entries[index].Action));
		}
		m_Entries.erase(m_Entries.begin() + static_cast<std::ptrdiff_t>(*first), m_Entries.end());
		m_Entries.push_back({ std::move(group), latestSerial });
		// The state after the latest step is the combined step's; those in between no longer exist.
		if (m_SavedPosition != c_NoSavePoint && m_SavedPosition > *first)
			m_SavedPosition = m_SavedPosition == m_Position ? *first + 1 : c_NoSavePoint;
		m_Position = m_Entries.size();
		BreakMerge();
		m_Version++;
		return true;
	}

	std::optional<size_t> UndoStack::FindSerial(uint64_t serial) const
	{
		// The step just recorded is the latest: found without a search through the history.
		if (!m_Entries.empty() && m_Entries.back().Serial == serial)
			return m_Entries.size() - 1;
		// Serials grow with the index: a binary search finds one in long histories.
		const auto it = std::lower_bound(m_Entries.begin(), m_Entries.end(), serial, [](const Entry& entry, uint64_t value) { return entry.Serial < value; });
		if (it == m_Entries.end() || it->Serial != serial)
			return std::nullopt;
		return static_cast<size_t>(it - m_Entries.begin());
	}

	std::string UndoStack::GetUndoName() const
	{
		return CanUndo() ? m_Entries[m_Position - 1].Action->GetName() : std::string();
	}

	std::string UndoStack::GetRedoName() const
	{
		return CanRedo() ? m_Entries[m_Position].Action->GetName() : std::string();
	}

	std::vector<std::string> UndoStack::GetHistory() const
	{
		std::vector<std::string> names;
		names.reserve(m_Entries.size());
		for (const Entry& entry : m_Entries)
			names.push_back(entry.Action->GetName());
		return names;
	}

	void UndoStack::MarkSaved()
	{
		m_SavedPosition = m_Position;
		BreakMerge();
		m_Version++;
	}

	UndoStack::SavePoint UndoStack::GetSavePoint() const
	{
		return SavePoint { m_Position, GetLatestSerial(), m_Generation, m_SceneTrims };
	}

	void UndoStack::MarkSaved(const SavePoint& point)
	{
		if (point.Generation != m_Generation)
			return;
		m_Version++;
		// What was on disk among the actions a drag cut off is not any more.
		if (m_CutRedo)
			m_CutRedo->SavedOffset.reset();
		if (point.Serial == 0)
		{
			// The state before every action: still the front of the history unless a scene change was trimmed off it since.
			m_SavedPosition = point.SceneTrims == m_SceneTrims ? 0 : c_NoSavePoint;
			return;
		}
		const std::optional<size_t> index = FindSerial(point.Serial);
		m_SavedPosition = index ? *index + 1 : c_NoSavePoint;
	}

	bool UndoStack::IsModified() const
	{
		// A save point that was trimmed or discarded can no longer be reached: whatever lies between is unknown.
		if (m_SavedPosition == c_NoSavePoint)
			return true;
		const size_t first = std::min(m_SavedPosition, m_Position);
		const size_t last = std::max(m_SavedPosition, m_Position);
		for (size_t index = first; index < last; index++)
		{
			if (m_Entries[index].Action->ChangesScene())
				return true;
		}
		return false;
	}

	void UndoStack::Clear()
	{
		// What an open group collected belongs to the history that goes.
		if (m_Group)
			m_Group = CreateScope<EditorActionGroup>(m_GroupName);
		m_Entries.clear();
		m_Position = 0;
		m_SavedPosition = 0;
		BreakMerge();
		m_Version++;
		m_Generation++;
		m_SceneTrims = 0;
	}

	bool UndoStack::TakeHistory(ParkedHistory& outHistory)
	{
		if (m_Group)
			return false;
		outHistory = ParkedHistory();
		for (Entry& entry : m_Entries)
		{
			outHistory.Actions.push_back(std::move(entry.Action));
			outHistory.Serials.push_back(entry.Serial);
		}
		outHistory.Position = m_Position;
		outHistory.SavedPosition = m_SavedPosition;
		outHistory.SceneTrims = m_SceneTrims;
		Clear();
		return true;
	}

	bool UndoStack::RestoreHistory(ParkedHistory history)
	{
		if (m_Group || history.Actions.size() != history.Serials.size() || history.Position > history.Actions.size())
			return false;
		Clear();
		for (size_t index = 0; index < history.Actions.size(); index++)
			m_Entries.push_back(Entry { std::move(history.Actions[index]), history.Serials[index] });
		m_Position = history.Position;
		m_SavedPosition = history.SavedPosition;
		m_SceneTrims = history.SceneTrims;
		m_LastRecordedSerial = 0;
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// EditorActionGroup
	////////////////////////////////////////////////////////////////////////////////

	EditorActionGroup::EditorActionGroup(std::string name)
		: m_Name(std::move(name))
	{
	}

	void EditorActionGroup::Add(Scope<EditorAction> action)
	{
		if (!action)
			return;
		m_Actions.push_back(std::move(action));
		m_MergedBefore = nullptr;
		m_MergedAfter = nullptr;
	}

	bool EditorActionGroup::Execute(std::string* outError)
	{
		for (size_t index = 0; index < m_Actions.size(); index++)
		{
			if (!m_Actions[index]->Execute(outError))
			{
				// The group happens as a whole or not at all. The actions that ran revert in the world they just made, so they
				// can; should one not, the log says so.
				for (size_t undone = index; undone > 0; undone--)
				{
					std::string error;
					if (!m_Actions[undone - 1]->Undo(&error))
						ST_ERROR("Reverting '{}' of '{}' failed: {}", m_Actions[undone - 1]->GetName(), m_Name, error);
				}
				return false;
			}
		}
		return true;
	}

	bool EditorActionGroup::Undo(std::string* outError)
	{
		for (size_t index = m_Actions.size(); index > 0; index--)
		{
			if (!m_Actions[index - 1]->Undo(outError))
			{
				// As a whole or not at all: the actions undone already are applied again.
				for (size_t redone = index; redone < m_Actions.size(); redone++)
				{
					std::string error;
					if (!m_Actions[redone]->Execute(&error))
						ST_ERROR("Applying '{}' of '{}' again failed: {}", m_Actions[redone]->GetName(), m_Name, error);
				}
				return false;
			}
		}
		return true;
	}

	bool EditorActionGroup::ChangesScene() const
	{
		for (const Scope<EditorAction>& action : m_Actions)
		{
			if (action->ChangesScene())
				return true;
		}
		return false;
	}

	bool EditorActionGroup::AppliesWhilePlaying() const
	{
		return !m_Actions.empty() && std::all_of(m_Actions.begin(), m_Actions.end(), [](const Scope<EditorAction>& action) { return action->AppliesWhilePlaying(); });
	}

	OutdatedParts EditorActionGroup::DropOutdated()
	{
		bool dropped = false;
		std::erase_if(m_Actions, [&dropped](const Scope<EditorAction>& action)
		{
			// What changes the scene stays: the steps before build on the scene as it left it.
			const OutdatedParts parts = action->ChangesScene() ? OutdatedParts::None : action->DropOutdated();
			dropped |= parts != OutdatedParts::None;
			return parts == OutdatedParts::All;
		});
		if (!dropped)
			return OutdatedParts::None;
		return m_Actions.empty() ? OutdatedParts::All : OutdatedParts::Some;
	}

	const EditorAction* EditorActionGroup::GetSceneMember() const
	{
		const EditorAction* member = nullptr;
		for (const Scope<EditorAction>& action : m_Actions)
		{
			if (action->GetSceneChange() == SceneChangeKind::None)
				continue;
			if (member)
				return nullptr;
			member = action.get();
		}
		return member;
	}

	bool EditorActionGroup::HasOnlyEntityMembers() const
	{
		size_t members = 0;
		for (const Scope<EditorAction>& action : m_Actions)
		{
			const SceneChangeKind kind = action->GetSceneChange();
			if (kind == SceneChangeKind::None)
				continue;
			if (kind != SceneChangeKind::Entities || !action->GetEntityStates(false) || !action->GetEntityStates(true))
				return false;
			members++;
		}
		return members > 1;
	}

	void EditorActionGroup::MergeEntityStates() const
	{
		// The entities in the order the members first name them; before: the first member's state (the scene before the group),
		// after: the last member's (the scene after it). A member's two lists name the same entities, so both orders agree.
		std::vector<EntityState> before;
		std::vector<EntityState> after;
		std::unordered_map<UUID, size_t> indexes;
		for (const Scope<EditorAction>& action : m_Actions)
		{
			if (action->GetSceneChange() == SceneChangeKind::None)
				continue;
			const std::vector<EntityState>& memberBefore = *action->GetEntityStates(true);
			const std::vector<EntityState>& memberAfter = *action->GetEntityStates(false);
			for (size_t index = 0; index < memberAfter.size(); index++)
			{
				const EntityState& state = memberAfter[index];
				const auto [found, added] = indexes.try_emplace(state.ID, after.size());
				if (added)
				{
					if (index < memberBefore.size())
					{
						before.push_back(memberBefore[index]);
					}
					else
					{
						EntityState missing;
						missing.ID = state.ID;
						before.push_back(std::move(missing));
					}
					after.push_back(state);
				}
				else
				{
					after[found->second] = state;
				}
			}
		}
		// An entity made and moved into another cell is undone from the cell it ends in.
		SceneEdit::LinkCells(before, after);
		m_MergedBefore = CreateRef<const std::vector<EntityState>>(std::move(before));
		m_MergedAfter = CreateRef<const std::vector<EntityState>>(std::move(after));
	}

	SceneChangeKind EditorActionGroup::GetSceneChange() const
	{
		if (const EditorAction* member = GetSceneMember())
			return member->GetSceneChange();
		if (HasOnlyEntityMembers())
			return SceneChangeKind::Entities;
		const bool any = std::any_of(m_Actions.begin(), m_Actions.end(), [](const Scope<EditorAction>& action)
		{
			return action->GetSceneChange() != SceneChangeKind::None;
		});
		return any ? SceneChangeKind::Other : SceneChangeKind::None;
	}

	Ref<const std::vector<EntityState>> EditorActionGroup::GetEntityStates(bool undone) const
	{
		if (const EditorAction* member = GetSceneMember())
			return member->GetEntityStates(undone);
		if (!HasOnlyEntityMembers())
			return nullptr;
		if (!m_MergedAfter)
			MergeEntityStates();
		return undone ? m_MergedBefore : m_MergedAfter;
	}

}
