#include <doctest/doctest.h>

#include "Editor/SceneEdit.h"
#include "Editor/UndoStack.h"

#include <string>
#include <vector>

using namespace Strata;

namespace
{

	// Adds a delta to a shared value; merges with following additions to the same value when mergeable.
	class AddAction final : public EditorAction
	{
	public:
		AddAction(int& value, int delta, bool mergeable = false, bool fails = false)
			: m_Value(value), m_Delta(delta), m_Mergeable(mergeable), m_Fails(fails), m_Name("Add " + std::to_string(delta))
		{
		}

		const std::string& GetName() const override { return m_Name; }

		bool Execute(std::string* outError) override
		{
			if (m_Fails)
			{
				if (outError)
					*outError = "Refused";
				return false;
			}
			m_Value += m_Delta;
			return true;
		}

		bool Undo(std::string* outError) override
		{
			if (m_UndoFails)
			{
				if (outError)
					*outError = "Blocked";
				return false;
			}
			m_Value -= m_Delta;
			return true;
		}

		bool MergeWith(const EditorAction& next) override
		{
			const auto* add = dynamic_cast<const AddAction*>(&next);
			if (!m_Mergeable || !add || !add->m_Mergeable || &add->m_Value != &m_Value)
				return false;
			m_Delta += add->m_Delta;
			return true;
		}

		bool IsNoOp() const override { return m_Delta == 0; }

		void SetFails(bool fails) { m_Fails = fails; }
		void SetUndoFails(bool fails) { m_UndoFails = fails; }
	private:
		int& m_Value;
		int m_Delta;
		bool m_Mergeable;
		bool m_Fails;
		bool m_UndoFails = false;
		std::string m_Name;
	};

	// An edit outside the scene (like an asset document's), which saves itself.
	class OutsideAction final : public EditorAction
	{
	public:
		explicit OutsideAction(int& value)
			: m_Value(value)
		{
		}

		const std::string& GetName() const override
		{
			static const std::string s_Name = "Outside";
			return s_Name;
		}

		bool Execute(std::string*) override
		{
			m_Value++;
			return true;
		}

		bool Undo(std::string*) override
		{
			m_Value--;
			return true;
		}
		bool ChangesScene() const override { return false; }
	private:
		int& m_Value;
	};

	// An edit outside the scene that something else changed since: its undo fails for good (EditorAction::DropOutdated).
	class OutdatedAction final : public EditorAction
	{
	public:
		const std::string& GetName() const override
		{
			static const std::string s_Name = "Outdated";
			return s_Name;
		}

		bool Execute(std::string*) override { return true; }

		bool Undo(std::string* outError) override
		{
			if (outError)
				*outError = "Changed since";
			return false;
		}

		bool ChangesScene() const override { return false; }
		OutdatedParts DropOutdated() override { return OutdatedParts::All; }
	};

	// An edit with given entity states before and after it.
	class EntityStatesAction final : public EditorAction
	{
	public:
		EntityStatesAction(std::vector<EntityState> before, std::vector<EntityState> after)
			: m_Before(CreateRef<const std::vector<EntityState>>(std::move(before))), m_After(CreateRef<const std::vector<EntityState>>(std::move(after)))
		{
		}

		const std::string& GetName() const override
		{
			static const std::string s_Name = "Entity states";
			return s_Name;
		}

		bool Execute(std::string*) override { return true; }
		bool Undo(std::string*) override { return true; }
		SceneChangeKind GetSceneChange() const override { return SceneChangeKind::Entities; }
		Ref<const std::vector<EntityState>> GetEntityStates(bool undone) const override { return undone ? m_Before : m_After; }
	private:
		Ref<const std::vector<EntityState>> m_Before;
		Ref<const std::vector<EntityState>> m_After;
	};

	// An edit that describes its effect on the scene as entity states, as scene edits do (SceneEditAction).
	class StatesAction final : public EditorAction
	{
	public:
		const std::string& GetName() const override
		{
			static const std::string s_Name = "States";
			return s_Name;
		}

		bool Execute(std::string*) override { return true; }
		bool Undo(std::string*) override { return true; }
		SceneChangeKind GetSceneChange() const override { return SceneChangeKind::Entities; }
		Ref<const std::vector<EntityState>> GetEntityStates(bool undone) const override { return undone ? m_Before : m_After; }
	private:
		Ref<const std::vector<EntityState>> m_Before = CreateRef<std::vector<EntityState>>(1);
		Ref<const std::vector<EntityState>> m_After = CreateRef<std::vector<EntityState>>(2);
	};

}

namespace
{

	// Writes each notification it gets into a shared log, as "<name>:<step>:<applied|undone>".
	class LoggingObserver final : public UndoStackObserver
	{
	public:
		LoggingObserver(std::string name, std::vector<std::string>& log)
			: m_Name(std::move(name)), m_Log(log)
		{
		}

		void OnApplied(const EditorAction& action, bool undone, bool) override
		{
			m_Log.push_back(m_Name + ":" + action.GetName() + ":" + (undone ? "undone" : "applied"));
		}
	private:
		std::string m_Name;
		std::vector<std::string>& m_Log;
	};

}

TEST_SUITE("Editor.Undo")
{
	TEST_CASE("Every observer hears every applied and undone step, in the order they were added")
	{
		int value = 0;
		std::vector<std::string> log;
		LoggingObserver recovery("recovery", log);
		LoggingObserver world("world", log);
		UndoStack stack;
		stack.AddObserver(&recovery);
		stack.AddObserver(&world);
		stack.AddObserver(&recovery); // Once is enough
		stack.AddObserver(nullptr);
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1)));
		CHECK(stack.Undo());
		CHECK(stack.Redo());
		CHECK(log == std::vector<std::string> { "recovery:Add 1:applied", "world:Add 1:applied", "recovery:Add 1:undone", "world:Add 1:undone",
			"recovery:Add 1:applied", "world:Add 1:applied" });

		// A removed observer hears nothing more; removing one twice changes nothing.
		log.clear();
		stack.RemoveObserver(&recovery);
		stack.RemoveObserver(&recovery);
		CHECK(stack.Execute(CreateScope<AddAction>(value, 2)));
		CHECK(log == std::vector<std::string> { "world:Add 2:applied" });
		stack.RemoveObserver(&world);
		CHECK(stack.Undo());
		CHECK(log.size() == 1);
		CHECK(value == 1);
	}

	TEST_CASE("A group collects what is recorded into one step, or reverts it all when cancelled")
	{
		int value = 0;
		UndoStack stack;
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1, true)));
		const uint64_t records = stack.GetRecordCount();

		// Collected actions apply at once, merge with nothing before them and count once the group is recorded.
		REQUIRE(stack.BeginGroup("Batch of 2 commands"));
		CHECK_FALSE(stack.BeginGroup("Nested"));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 10, true)));
		stack.Record(CreateScope<AddAction>(value, 0)); // Applied already (nothing to apply here)
		CHECK(value == 11);
		CHECK(stack.GetRecordCount() == records);
		std::string error;
		CHECK_FALSE(stack.Undo(&error));
		CHECK_FALSE(error.empty());
		CHECK_FALSE(stack.Redo());
		CHECK_FALSE(stack.GoTo(0));
		CHECK(stack.EndGroup());
		CHECK_FALSE(stack.IsGrouping());
		CHECK(stack.GetRecordCount() == records + 1);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Batch of 2 commands" });
		CHECK(stack.Undo());
		CHECK(value == 1);
		CHECK(stack.Redo());
		CHECK(value == 11);

		// An empty group records nothing; a cancelled one reverts what it collected and records nothing.
		REQUIRE(stack.BeginGroup("Empty"));
		CHECK_FALSE(stack.EndGroup());
		REQUIRE(stack.BeginGroup("Cancelled"));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 100)));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1000)));
		CHECK(value == 1111);
		CHECK(stack.CancelGroup(&error));
		CHECK(value == 11);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Batch of 2 commands" });

		// Clear empties the group with the history; it stays open.
		REQUIRE(stack.BeginGroup("Cleared"));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 5)));
		stack.Clear();
		CHECK(stack.IsGrouping());
		CHECK_FALSE(stack.EndGroup());
		CHECK(stack.GetCount() == 0);
	}

	TEST_CASE("CombineLatest makes the steps from one to the latest one step with the latest's serial, and moves a save point after them")
	{
		int value = 0;
		UndoStack stack;
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1)));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 10)));
		const uint64_t first = stack.GetLatestSerial();
		CHECK_FALSE(stack.CombineLatest(first, "Alone")); // The latest alone: nothing to combine
		CHECK(stack.Execute(CreateScope<AddAction>(value, 100, true)));
		stack.Record(CreateScope<AddAction>(value, 0, true)); // Merges into the step before
		const uint64_t version = stack.GetVersion();
		const uint64_t steps = stack.GetStepCount();
		stack.MarkSaved();
		CHECK_FALSE(stack.CombineLatest(12345, "Unknown"));

		const uint64_t latest = stack.GetLatestSerial();
		CHECK(stack.CombineLatest(first, "Add 10 and Move"));
		CHECK(value == 111);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Add 10 and Move" });
		CHECK(stack.GetLatestSerial() == latest);
		CHECK(stack.GetLastRecordedSerial() == latest);
		CHECK_FALSE(stack.FindSerial(first).has_value());
		CHECK(stack.GetStepCount() == steps);
		CHECK(stack.GetVersion() > version);
		CHECK_FALSE(stack.IsModified()); // Saved after the latest: still saved
		// The next record starts a step of its own (no merge into the combined one).
		CHECK(stack.Execute(CreateScope<AddAction>(value, 5, true)));
		CHECK(stack.GetCount() == 3);
		CHECK(stack.Undo());
		CHECK(value == 111);

		CHECK(stack.Undo());
		CHECK(value == 1);
		CHECK(stack.IsModified());
		CHECK(stack.Redo());
		CHECK(value == 111);
		CHECK_FALSE(stack.IsModified());

		// Undone steps, or an open group, refuse.
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1000)));
		const uint64_t later = stack.GetLatestSerial();
		CHECK(stack.Execute(CreateScope<AddAction>(value, 2000)));
		CHECK(stack.Undo());
		CHECK_FALSE(stack.CombineLatest(later, "Undone"));
		CHECK(stack.Redo());
		REQUIRE(stack.BeginGroup("Group"));
		CHECK_FALSE(stack.CombineLatest(later, "Grouping"));
		CHECK_FALSE(stack.EndGroup());

		// A save point between the combined steps is no longer in the history.
		CHECK(stack.Undo());
		stack.MarkSaved();
		CHECK(stack.Redo());
		CHECK(stack.CombineLatest(later, "Add 1000 and 2000"));
		CHECK(stack.IsModified());
		CHECK(stack.Undo());
		CHECK(value == 111);
		CHECK(stack.IsModified());
	}

	TEST_CASE("A save taken between steps that CombineLatest joins, finishing after it, leaves the scene modified")
	{
		// A background save took its point after the first step (Shift+D's duplicate) and finishes once the move joined it:
		// the file holds the state after the duplicate alone, which the history no longer has.
		int value = 0;
		UndoStack stack;
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1)));
		const uint64_t duplicate = stack.GetLatestSerial();
		stack.BreakMerge();
		const UndoStack::SavePoint saving = stack.GetSavePoint();
		CHECK(stack.Execute(CreateScope<AddAction>(value, 10)));
		REQUIRE(stack.CombineLatest(duplicate, "Add 1 and Move"));
		const UndoStack::SavePoint now = stack.GetSavePoint();
		// An export waiting for the save of the current state (EditorContext::FindSaveOfCurrentState) never takes this one.
		CHECK_FALSE(now == saving);
		stack.MarkSaved(saving);
		CHECK(stack.IsModified());
		// A save of the combined state marks it saved.
		stack.MarkSaved(now);
		CHECK_FALSE(stack.IsModified());
		CHECK(stack.Undo());
		CHECK(stack.IsModified());
		stack.MarkSaved(saving);
		CHECK(stack.IsModified());
	}

	TEST_CASE("Actions are undone and redone in order")
	{
		int value = 0;
		UndoStack stack;
		CHECK_FALSE(stack.CanUndo());
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1)));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 10)));
		CHECK(value == 11);
		CHECK(stack.GetUndoName() == "Add 10");

		CHECK(stack.Undo());
		CHECK(value == 1);
		CHECK(stack.GetRedoName() == "Add 10");
		CHECK(stack.Undo());
		CHECK(value == 0);
		CHECK_FALSE(stack.Undo());

		CHECK(stack.Redo());
		CHECK(value == 1);
		// A new action discards the redo history.
		CHECK(stack.Execute(CreateScope<AddAction>(value, 100)));
		CHECK_FALSE(stack.CanRedo());
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Add 100" });
		CHECK(value == 101);
	}

	TEST_CASE("Failed actions are not recorded")
	{
		int value = 0;
		UndoStack stack;
		std::string error;
		CHECK_FALSE(stack.Execute(CreateScope<AddAction>(value, 5, false, true), &error));
		CHECK(error == "Refused");
		CHECK_FALSE(stack.CanUndo());
		CHECK(value == 0);
	}

	TEST_CASE("Continuous edits merge into one step until the merge is broken")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1, true));
		stack.Execute(CreateScope<AddAction>(value, 2, true));
		stack.Execute(CreateScope<AddAction>(value, 3, true));
		CHECK(stack.GetHistory().size() == 1);
		stack.BreakMerge(); // Mouse released
		stack.Execute(CreateScope<AddAction>(value, 4, true));
		CHECK(stack.GetHistory().size() == 2);
		CHECK(value == 10);
		stack.Undo();
		CHECK(value == 6);
		stack.Undo();
		CHECK(value == 0);
	}

	TEST_CASE("A continuous edit that returns to its start leaves no step")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 5));
		stack.MarkSaved();
		stack.Execute(CreateScope<AddAction>(value, 2, true));
		CHECK(stack.IsModified());
		stack.Execute(CreateScope<AddAction>(value, -2, true));
		CHECK(value == 5);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 5" });
		CHECK(stack.GetPosition() == 1);
		CHECK_FALSE(stack.IsModified());

		// The next edit is a step of its own, even though it could have merged.
		stack.Execute(CreateScope<AddAction>(value, 3, true));
		stack.Execute(CreateScope<AddAction>(value, 1, true));
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 5", "Add 3" });
		REQUIRE(stack.Undo());
		CHECK(value == 5);
	}

	TEST_CASE("DropLatest undoes the latest step for good")
	{
		UndoStack stack;
		int value = 0;
		CHECK_FALSE(stack.DropLatest());
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 1)));
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 10)));
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 100)));
		REQUIRE(stack.Undo());
		// The redo history goes with it: it began from the dropped step.
		REQUIRE(stack.DropLatest());
		CHECK(value == 1);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1" });
		CHECK_FALSE(stack.CanRedo());
		// A save point after the dropped step cannot be reached any more.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 5)));
		stack.MarkSaved();
		REQUIRE(stack.DropLatest());
		CHECK(stack.IsModified());
		// The next edit starts a step of its own.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 2, true)));
		CHECK(stack.GetCount() == 2);

		// A step that cannot be undone stays.
		auto blocked = CreateScope<AddAction>(value, 3);
		blocked->SetUndoFails(true);
		REQUIRE(stack.Execute(std::move(blocked)));
		std::string error;
		CHECK_FALSE(stack.DropLatest(&error));
		CHECK_FALSE(error.empty());
		CHECK(stack.GetCount() == 3);
	}

	TEST_CASE("A step that is dropped or changes nothing in the end brings back what could be redone before it")
	{
		UndoStack stack;
		int value = 0;
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 1)));
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 10)));
		stack.MarkSaved();
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 100)));
		const std::vector<std::string> history = stack.GetHistory();
		const auto isBack = [&]()
		{
			CHECK(value == 1);
			CHECK(stack.GetHistory() == history);
			CHECK(stack.GetPosition() == 1);
			CHECK(stack.CanRedo());
			CHECK(stack.IsModified());
		};
		REQUIRE(stack.Undo());
		REQUIRE(stack.Undo());

		// A drag that is cancelled.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 2, true)));
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 3, true)));
		CHECK_FALSE(stack.CanRedo());
		REQUIRE(stack.DropLatest());
		isBack();
		// One that ends where it started.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 2, true)));
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, -2, true)));
		isBack();
		// The save point among them is reached again.
		REQUIRE(stack.Redo());
		CHECK(value == 11);
		CHECK_FALSE(stack.IsModified());
		REQUIRE(stack.Undo());

		// Once the edit is over, dropping its step brings back nothing: it was an edit like any other.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 2, true)));
		stack.BreakMerge();
		REQUIRE(stack.DropLatest());
		CHECK(value == 1);
		CHECK_FALSE(stack.CanRedo());
		CHECK(stack.GetCount() == 1);
	}

	TEST_CASE("Dropping a step after the save point leads back to the saved state")
	{
		UndoStack stack;
		int value = 0;
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 1)));
		stack.MarkSaved();
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 2, true)));
		CHECK(stack.IsModified());
		REQUIRE(stack.DropLatest());
		CHECK_FALSE(stack.IsModified());

		// A save while the dragged step is the latest: what was saved among the undone steps is on disk no more.
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 10)));
		stack.MarkSaved();
		REQUIRE(stack.Undo());
		REQUIRE(stack.Execute(CreateScope<AddAction>(value, 5, true)));
		stack.MarkSaved(stack.GetSavePoint());
		REQUIRE(stack.DropLatest());
		CHECK(stack.IsModified());
		REQUIRE(stack.CanRedo());
		REQUIRE(stack.Redo());
		CHECK(stack.IsModified());
	}

	TEST_CASE("The save point tracks modifications")
	{
		int value = 0;
		UndoStack stack;
		CHECK_FALSE(stack.IsModified());
		stack.Execute(CreateScope<AddAction>(value, 1, true));
		CHECK(stack.IsModified());
		stack.MarkSaved();
		CHECK_FALSE(stack.IsModified());

		// Saving ends a merge: the next edit is its own step, so undo returns to the saved state.
		stack.Execute(CreateScope<AddAction>(value, 2, true));
		CHECK(stack.GetHistory().size() == 2);
		CHECK(stack.IsModified());
		stack.Undo();
		CHECK_FALSE(stack.IsModified());
		CHECK(value == 1);
		stack.Undo();
		CHECK(stack.IsModified());

		// A save point in a discarded redo history can never be reached again.
		stack.Redo();
		stack.Undo();
		stack.Execute(CreateScope<AddAction>(value, 5));
		CHECK(stack.IsModified());
		stack.Undo();
		CHECK(stack.IsModified());
	}

	TEST_CASE("A save point taken before edits is marked saved once its save finished, and later edits stay unsaved")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1));
		// A save takes its point (breaking the merge first), edits go on while it writes, then it finishes.
		stack.Execute(CreateScope<AddAction>(value, 2, true));
		stack.BreakMerge();
		const UndoStack::SavePoint point = stack.GetSavePoint();
		CHECK(point.Position == 2);
		CHECK(point.Serial == stack.GetLatestSerial());
		// A continuous edit does not merge into the saved step: it starts one of its own.
		stack.Execute(CreateScope<AddAction>(value, 3, true));
		stack.Execute(CreateScope<AddAction>(value, 4, true));
		CHECK(stack.GetCount() == 3);
		stack.MarkSaved(point);
		CHECK(stack.IsModified());
		// Undoing what came after the point reaches the saved state.
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());
		REQUIRE(stack.Redo());
		CHECK(stack.IsModified());

		// Undone past the point while the save ran: the point is still in the history (redo reaches it).
		const UndoStack::SavePoint second = stack.GetSavePoint();
		REQUIRE(stack.Undo());
		REQUIRE(stack.Undo());
		stack.MarkSaved(second);
		CHECK(stack.IsModified());
		REQUIRE(stack.Redo());
		REQUIRE(stack.Redo());
		CHECK_FALSE(stack.IsModified());

		// Undone past the point and edited: the saved state is gone from the history, the scene stays modified.
		const UndoStack::SavePoint third = stack.GetSavePoint();
		REQUIRE(stack.Undo());
		stack.Execute(CreateScope<AddAction>(value, 5));
		stack.MarkSaved(third);
		CHECK(stack.IsModified());
		while (stack.Undo())
		{
		}
		CHECK(stack.IsModified());
	}

	TEST_CASE("A group recorded while a save writes stays unsaved once the save marks its point, and a cancelled one changes nothing")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1, true));
		// A save takes its point, then a batch (editor.batch) records its steps as one group while the save writes.
		stack.BreakMerge();
		const UndoStack::SavePoint point = stack.GetSavePoint();
		REQUIRE(stack.BeginGroup("Batch of 2 commands"));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 10, true)));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 100, true)));
		REQUIRE(stack.EndGroup());
		stack.MarkSaved(point);
		CHECK(stack.IsModified());
		// Undoing the group reaches the saved state; redoing it leaves it again.
		REQUIRE(stack.Undo());
		CHECK(value == 1);
		CHECK_FALSE(stack.IsModified());
		REQUIRE(stack.Redo());
		CHECK(value == 111);
		CHECK(stack.IsModified());

		// A group cancelled while a save writes records nothing: the scene is the saved one again once the save marks it.
		stack.BreakMerge();
		const UndoStack::SavePoint second = stack.GetSavePoint();
		REQUIRE(stack.BeginGroup("Cancelled"));
		CHECK(stack.Execute(CreateScope<AddAction>(value, 1000)));
		REQUIRE(stack.CancelGroup());
		CHECK(value == 111);
		stack.MarkSaved(second);
		CHECK_FALSE(stack.IsModified());
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Batch of 2 commands" });
	}

	TEST_CASE("A save point before every action holds until a scene change is trimmed off, and a cleared history marks nothing")
	{
		int value = 0;
		int outside = 0;
		UndoStack stack(2);
		const UndoStack::SavePoint start = stack.GetSavePoint();
		CHECK(start.Serial == 0);
		stack.Execute(CreateScope<AddAction>(value, 1));
		stack.MarkSaved(start);
		CHECK(stack.IsModified());
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());

		// Material edits trimmed off the front keep the state before every action; a trimmed scene change does not.
		stack.Execute(CreateScope<OutsideAction>(outside));
		stack.Execute(CreateScope<OutsideAction>(outside));
		stack.Execute(CreateScope<OutsideAction>(outside));
		stack.MarkSaved(start);
		CHECK_FALSE(stack.IsModified());
		const UndoStack::SavePoint beforeTrim = UndoStack::SavePoint { 0, 0, start.Generation, start.SceneTrims };
		stack.Execute(CreateScope<AddAction>(value, 2));
		stack.Execute(CreateScope<AddAction>(value, 3));
		stack.Execute(CreateScope<AddAction>(value, 4)); // Trims the edit of 2
		stack.MarkSaved(beforeTrim);
		CHECK(stack.IsModified());

		// Another history (another scene): its points name nothing of this one, and the saved state stays.
		const UndoStack::SavePoint old = stack.GetSavePoint();
		stack.Clear();
		stack.Execute(CreateScope<AddAction>(value, 1));
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());
		REQUIRE(stack.Redo());
		stack.MarkSaved(old);
		CHECK(stack.IsModified());
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());
	}

	TEST_CASE("Steps that do not change the scene never make it unsaved")
	{
		int value = 0;
		int outside = 0;
		UndoStack stack;
		stack.Execute(CreateScope<OutsideAction>(outside));
		CHECK_FALSE(stack.IsModified());
		stack.Execute(CreateScope<AddAction>(value, 1));
		CHECK(stack.IsModified());
		stack.Execute(CreateScope<OutsideAction>(outside));
		stack.MarkSaved();
		CHECK_FALSE(stack.IsModified());

		// Undoing and redoing outside steps on either side of the save point changes nothing saving the scene would save.
		stack.Execute(CreateScope<OutsideAction>(outside));
		CHECK_FALSE(stack.IsModified());
		stack.Undo();
		stack.Undo();
		CHECK(outside == 1);
		CHECK_FALSE(stack.IsModified());
		stack.Undo();
		CHECK(value == 0);
		CHECK(stack.IsModified());
		stack.Redo();
		CHECK_FALSE(stack.IsModified());
		stack.Redo();
		stack.Redo();
		CHECK(outside == 3);
		CHECK_FALSE(stack.IsModified());
	}

	TEST_CASE("The capacity drops the oldest steps")
	{
		int value = 0;
		UndoStack stack(3);
		stack.MarkSaved();
		for (int step = 1; step <= 5; step++)
			stack.Execute(CreateScope<AddAction>(value, step));
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 3", "Add 4", "Add 5" });
		while (stack.Undo())
		{
		}
		CHECK(value == 3); // 1 + 2 cannot be undone any more
		CHECK(stack.IsModified()); // The saved state (0) was trimmed away
	}

	TEST_CASE("Trimming steps that do not change the scene keeps the save point")
	{
		int value = 0;
		int outside = 0;
		UndoStack stack(3);
		stack.MarkSaved();
		// Many material edits after a save: the oldest are dropped, the scene is still as saved.
		for (int step = 0; step < 5; step++)
			stack.Execute(CreateScope<OutsideAction>(outside));
		CHECK(stack.GetHistory().size() == 3);
		CHECK_FALSE(stack.IsModified());
		// A scene edit after them makes it modified, and undoing it returns to the saved scene.
		stack.Execute(CreateScope<AddAction>(value, 1));
		CHECK(stack.IsModified());
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());
		// Once a scene edit right after the save point is dropped, the saved state cannot be reached any more.
		stack.Clear();
		stack.MarkSaved();
		stack.Execute(CreateScope<AddAction>(value, 1));
		for (int step = 0; step < 3; step++)
			stack.Execute(CreateScope<OutsideAction>(outside));
		CHECK(stack.IsModified());
		while (stack.Undo())
		{
		}
		CHECK(stack.IsModified());
	}

	TEST_CASE("A redo that fails drops the redo history and the save point in it")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1));
		Scope<AddAction> second = CreateScope<AddAction>(value, 2);
		AddAction* secondAction = second.get();
		stack.Execute(std::move(second));
		stack.Execute(CreateScope<AddAction>(value, 3));
		stack.MarkSaved();
		stack.Undo();
		stack.Undo();
		CHECK(value == 1);

		secondAction->SetFails(true); // The world changed so that it cannot be applied again
		CHECK_FALSE(stack.Redo());
		CHECK(value == 1);
		CHECK_FALSE(stack.CanRedo());
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1" });
		CHECK(stack.IsModified()); // The saved state (all three applied) is unreachable now
	}

	TEST_CASE("An undo that fails keeps the step applied, says why, and works once nothing blocks it")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1));
		Scope<AddAction> second = CreateScope<AddAction>(value, 2);
		AddAction* secondAction = second.get();
		stack.Execute(std::move(second));
		stack.MarkSaved();
		const uint64_t changes = stack.GetVersion();

		secondAction->SetUndoFails(true);
		std::string error;
		CHECK_FALSE(stack.Undo(&error));
		CHECK(error == "Undo of 'Add 2' failed: Blocked");
		CHECK(value == 3);
		CHECK(stack.GetPosition() == 2);
		CHECK_FALSE(stack.CanRedo());
		CHECK_FALSE(stack.IsModified());
		CHECK(stack.GetVersion() == changes);

		secondAction->SetUndoFails(false);
		CHECK(stack.Undo());
		CHECK(value == 1);
		CHECK(stack.Redo());
		CHECK(value == 3);

		// With nothing to undo or redo, the reason says so.
		UndoStack empty;
		CHECK_FALSE(empty.Undo(&error));
		CHECK(error == "Nothing to undo");
		CHECK_FALSE(empty.Redo(&error));
		CHECK(error == "Nothing to redo");
	}

	TEST_CASE("A group whose member cannot be undone stays applied as a whole")
	{
		int value = 0;
		UndoStack stack;
		Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>("Three");
		Scope<AddAction> first = CreateScope<AddAction>(value, 1);
		AddAction* firstAction = first.get();
		group->Add(std::move(first));
		group->Add(CreateScope<AddAction>(value, 2));
		group->Add(CreateScope<AddAction>(value, 4));
		REQUIRE(stack.Execute(std::move(group)));
		REQUIRE(value == 7);

		// The members after the first are undone before the first refuses: they are applied again.
		firstAction->SetUndoFails(true);
		std::string error;
		CHECK_FALSE(stack.Undo(&error));
		CHECK(error == "Undo of 'Three' failed: Blocked");
		CHECK(value == 7);
		CHECK(stack.GetPosition() == 1);
		firstAction->SetUndoFails(false);
		CHECK(stack.Undo());
		CHECK(value == 0);
	}

	TEST_CASE("A step that can never be undone any more leaves the history alone, and the steps around it stay")
	{
		// The save point is before the step, after it, or after the step that is undone: each stays where the scene is as saved.
		for (size_t saved = 1; saved <= 3; saved++)
		{
			CAPTURE(saved);
			int value = 0;
			UndoStack stack;
			auto markAt = [&](size_t position)
			{
				if (position == saved)
					stack.MarkSaved();
			};
			stack.Execute(CreateScope<AddAction>(value, 1));
			markAt(1);
			stack.Execute(CreateScope<OutdatedAction>());
			markAt(2);
			stack.Execute(CreateScope<AddAction>(value, 4));
			markAt(3);
			REQUIRE(stack.Undo());
			REQUIRE(stack.IsModified() == (saved == 3));
			const uint64_t version = stack.GetVersion();

			std::string error;
			CHECK_FALSE(stack.Undo(&error));
			CHECK(error == "Undo of 'Outdated' failed: Changed since. This step left the history: undo again for the one before it");
			CHECK(value == 1);
			CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Add 4" });
			CHECK(stack.GetPosition() == 1);
			CHECK(stack.GetVersion() != version);
			CHECK(stack.IsModified() == (saved == 3));

			// Both ways from here: what was undone after it can be redone, and the step before it undone.
			REQUIRE(stack.Redo());
			CHECK(value == 5);
			CHECK(stack.IsModified() == (saved != 3));
			REQUIRE(stack.Undo());
			REQUIRE(stack.Undo());
			CHECK(value == 0);
			CHECK(stack.IsModified());
		}

		// The only step: nothing is left to undo.
		UndoStack stack;
		stack.Execute(CreateScope<OutdatedAction>());
		std::string error;
		CHECK_FALSE(stack.Undo(&error));
		CHECK(error == "Undo of 'Outdated' failed: Changed since. This step left the history");
		CHECK_FALSE(stack.CanUndo());
		CHECK_FALSE(stack.CanRedo());
	}

	TEST_CASE("A group drops the members that can never be undone any more and stays a step with the rest")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1));
		Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>("Both");
		group->Add(CreateScope<AddAction>(value, 2));
		group->Add(CreateScope<OutdatedAction>());
		group->Add(CreateScope<AddAction>(value, 4));
		REQUIRE(stack.Execute(std::move(group)));

		std::string error;
		CHECK_FALSE(stack.Undo(&error));
		CHECK(error == "Undo of 'Both' failed: Changed since. That part left the step: undo again for the rest of it");
		CHECK(value == 7);
		CHECK(stack.GetPosition() == 2);
		CHECK(stack.Undo());
		CHECK(value == 1);
		CHECK(stack.Redo());
		CHECK(value == 7);

		// With nothing else in it, the group goes as a single step does.
		Scope<EditorActionGroup> outdated = CreateScope<EditorActionGroup>("Alone");
		outdated->Add(CreateScope<OutdatedAction>());
		REQUIRE(stack.Execute(std::move(outdated)));
		CHECK_FALSE(stack.Undo(&error));
		CHECK(stack.GetHistory() == std::vector<std::string> { "Add 1", "Both" });
		CHECK(stack.GetPosition() == 2);
	}

	TEST_CASE("Clearing resets history and modification state")
	{
		int value = 0;
		UndoStack stack;
		stack.Execute(CreateScope<AddAction>(value, 1));
		stack.Clear();
		CHECK_FALSE(stack.CanUndo());
		CHECK_FALSE(stack.CanRedo());
		CHECK_FALSE(stack.IsModified());
	}

	TEST_CASE("A group is one step: it runs as a whole or not at all, and undoes in reverse order")
	{
		int value = 0;
		int outside = 0;
		UndoStack stack;
		Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>("Both");
		group->Add(CreateScope<OutsideAction>(outside));
		group->Add(nullptr); // Left out
		group->Add(CreateScope<AddAction>(value, 2));
		CHECK(group->ChangesScene()); // One of its actions does
		const uint64_t changes = stack.GetVersion();
		CHECK(stack.Execute(std::move(group)));
		CHECK(stack.GetVersion() > changes);
		CHECK(value == 2);
		CHECK(outside == 1);
		CHECK(stack.GetHistory() == std::vector<std::string> { "Both" });
		CHECK(stack.Undo());
		CHECK(value == 0);
		CHECK(outside == 0);
		CHECK(stack.Redo());
		CHECK(value == 2);

		// A failing member undoes those that ran before it.
		Scope<EditorActionGroup> failing = CreateScope<EditorActionGroup>("Refused");
		failing->Add(CreateScope<AddAction>(value, 5));
		failing->Add(CreateScope<AddAction>(value, 7, false, true));
		std::string error;
		CHECK_FALSE(stack.Execute(std::move(failing), &error));
		CHECK(error == "Refused");
		CHECK(value == 2);
		CHECK(stack.GetHistory().size() == 1);

		// Only actions outside the scene: the group does not change it either.
		EditorActionGroup files("Files");
		files.Add(CreateScope<OutsideAction>(outside));
		CHECK_FALSE(files.ChangesScene());
	}

	TEST_CASE("A group describes its change of the scene by its one member that changes the scene")
	{
		int outside = 0;
		int value = 0;
		// Files and one scene edit (prefab.apply, a linking prefab.create): the edit's entity states are the group's, so the
		// recovery journal follows the step without a snapshot of the scene.
		EditorActionGroup filesAndStates("Files and states");
		filesAndStates.Add(CreateScope<OutsideAction>(outside));
		Scope<StatesAction> states = CreateScope<StatesAction>();
		const StatesAction& member = *states;
		filesAndStates.Add(std::move(states));
		CHECK(filesAndStates.GetSceneChange() == SceneChangeKind::Entities);
		CHECK(filesAndStates.GetEntityStates(false) == member.GetEntityStates(false));
		CHECK(filesAndStates.GetEntityStates(true) == member.GetEntityStates(true));

		// Two members that change the scene: only a snapshot captures what they did together.
		EditorActionGroup two("Two");
		two.Add(CreateScope<StatesAction>());
		two.Add(CreateScope<AddAction>(value, 1));
		CHECK(two.GetSceneChange() == SceneChangeKind::Other);
		CHECK(two.GetEntityStates(false) == nullptr);

		// Files only: the scene does not change.
		EditorActionGroup files("Files");
		files.Add(CreateScope<OutsideAction>(outside));
		CHECK(files.GetSceneChange() == SceneChangeKind::None);
		CHECK(files.GetEntityStates(false) == nullptr);
	}

	TEST_CASE("A group of several entity edits (Shift+D's duplicate and move) is an entity step: each entity before the first, after the last")
	{
		const UUID copy(0x10);
		const UUID other(0x20);
		const AssetHandle cellA(0xA);
		const AssetHandle cellB(0xB);
		auto state = [](UUID id, bool exists, float x, AssetHandle cell)
		{
			EntityState entity;
			entity.ID = id;
			entity.Exists = exists;
			entity.Components = { { "x", x } };
			entity.Cell = cell;
			return entity;
		};
		// The duplicate makes the copy in cell A; the move takes it to x 2 in cell B and moves another entity too.
		EditorActionGroup group("Duplicate 'Crate' and Move");
		group.Add(CreateScope<EntityStatesAction>(std::vector<EntityState> { state(copy, false, 0.0f, cellA) },
			std::vector<EntityState> { state(copy, true, 0.0f, cellA) }));
		group.Add(CreateScope<EntityStatesAction>(std::vector<EntityState> { state(copy, true, 0.0f, cellA), state(other, true, 5.0f, cellA) },
			std::vector<EntityState> { state(copy, true, 2.0f, cellB), state(other, true, 6.0f, cellA) }));
		CHECK(group.GetSceneChange() == SceneChangeKind::Entities);
		const Ref<const std::vector<EntityState>> after = group.GetEntityStates(false);
		const Ref<const std::vector<EntityState>> before = group.GetEntityStates(true);
		REQUIRE(after);
		REQUIRE(before);
		// Asked again: the same shared lists.
		CHECK(group.GetEntityStates(false) == after);
		REQUIRE(after->size() == 2);
		REQUIRE(before->size() == 2);
		CHECK((*after)[0] == state(copy, true, 2.0f, cellB));
		CHECK((*after)[1] == state(other, true, 6.0f, cellA));
		// The copy did not exist before; undoing the step removes it from the cell it ends in.
		CHECK((*before)[0] == state(copy, false, 0.0f, cellB));
		CHECK((*before)[1] == state(other, true, 5.0f, cellA));

		// A member that changes the scene some other way: only a snapshot captures it.
		int value = 0;
		group.Add(CreateScope<AddAction>(value, 1));
		CHECK(group.GetSceneChange() == SceneChangeKind::Other);
		CHECK(group.GetEntityStates(false) == nullptr);
	}
}
