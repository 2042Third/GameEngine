#include "Editor/BakedProbeFiles.h"

#include "Editor/AssetReferences.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneEdit.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		// How much of a frame a sweep takes; it moves at least one file a frame.
		constexpr std::chrono::milliseconds c_SweepBudget { 2 };

	}

	BakedProbeFiles::BakedProbeFiles(EditorContext& context)
		: m_Context(context)
	{
	}

	void BakedProbeFiles::Track(AssetHandle file)
	{
		if (file.IsValid() && std::find(m_Files.begin(), m_Files.end(), file) == m_Files.end())
			m_Files.push_back(file);
	}

	std::string BakedProbeFiles::MakeName(const std::string& directory, const std::string& stem) const
	{
		const EditorAssetManager* assets = m_Context.GetAssetManager();
		const auto isTaken = [&](const std::string& name)
		{
			const std::string path = fmt::format("{}/{}.hdr", directory, name);
			return (assets && FileSystem::Exists(assets->GetAssetDirectory() / FileSystem::FromUTF8(path)))
				|| std::any_of(m_Trashed.begin(), m_Trashed.end(), [&path](const TrashedFile& trashed) { return trashed.Assets.Path == path; });
		};
		std::string name = stem;
		for (uint32_t index = 1; isTaken(name); index++)
			name = fmt::format("{} ({})", stem, index);
		return name;
	}

	bool BakedProbeFiles::IsBakedPath(std::string_view path)
	{
		constexpr size_t c_IdDigits = 16;
		if (!path.starts_with("Lighting/") || !path.ends_with(".hdr"))
			return false;
		const std::string_view name = path.substr(path.rfind('/') + 1);
		return name.size() > c_IdDigits && std::all_of(name.begin(), name.begin() + c_IdDigits, [](char digit) { return (digit >= '0' && digit <= '9') || (digit >= 'A' && digit <= 'F'); })
			&& (name[c_IdDigits] == '.' || name[c_IdDigits] == ' ');
	}

	bool BakedProbeFiles::IsDiskKnown() const
	{
		const EditorAssetManager* assets = m_Context.GetAssetManager();
		return assets && !assets->IsScanning() && !assets->HasPendingReferenceSearches() && !m_Context.GetDocumentSaver().IsBusy();
	}

	void BakedProbeFiles::Update()
	{
		if (!IsSweepDue())
			return;
		if (!IsDiskKnown())
		{
			// What is written meanwhile may name what was unused.
			if (!m_Unused.empty())
				m_SweepDue = true;
			m_Unused.clear();
			return;
		}
		if (std::exchange(m_LookDue, false))
			RestoreUsedOnDisk();
		if (std::exchange(m_SweepDue, false))
			m_Unused = AssetReferences::FindUnused(m_Context, m_Files);
		TrashUnused(false);
	}

	void BakedProbeFiles::OnSceneGoes(bool everything)
	{
		const bool known = IsDiskKnown();
		m_Unused.clear();
		if (known)
		{
			RestoreUsedOnDisk();
			m_Unused = AssetReferences::FindUnused(m_Context, m_Files);
			TrashUnused(true);
		}
		if (known && everything)
		{
			m_Files.clear();
			m_Trashed.clear();
		}
		else
		{
			// Its unsaved changes keep what they name for good: nothing follows the recovery data.
			const std::unordered_set<AssetHandle> files(m_Files.begin(), m_Files.end());
			std::unordered_set<AssetHandle> named;
			for (const SceneEntityReference& reference : AssetReferences::FindInScene(*m_Context.GetEditScene(), files, std::numeric_limits<size_t>::max()))
				named.insert(reference.Asset);
			std::erase_if(m_Files, [&named](AssetHandle file) { return named.contains(file); });
		}
		m_SweepDue = !known && !m_Files.empty();
		m_LookDue = !known && !m_Trashed.empty();
	}

	void BakedProbeFiles::OnProjectCloses()
	{
		// A document still being searched may name any of them.
		if (m_LookDue)
		{
			const std::vector<AssetHandle> trashed = GetTrashed();
			Restore({ trashed.begin(), trashed.end() }, "a document of the project");
		}
		m_Files.clear();
		m_Unused.clear();
		m_Trashed.clear();
		m_SweepDue = false;
		m_LookDue = false;
	}

	void BakedProbeFiles::TrashUnused(bool all)
	{
		EditorAssetManager* assets = m_Context.GetAssetManager();
		const auto end = std::chrono::steady_clock::now() + c_SweepBudget;
		while (assets && !m_Unused.empty())
		{
			const AssetHandle file = m_Unused.back();
			m_Unused.pop_back();
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(file);
			// Deleted meanwhile (asset.delete, whose undo brings it back), or named by a document since the sweep looked.
			if (metadata && AssetReferences::FindUsedOnDisk(m_Context, { file }).empty())
			{
				TrashedFile trashed;
				std::string error;
				if (assets->MoveToTrash(metadata->Path, trashed.Assets, &error))
				{
					std::erase(m_Files, file);
					m_Trashed.push_back(std::move(trashed));
				}
				else
				{
					// Tried again with the next save.
					ST_WARN("The baked '{}', which nothing uses any more, stays in the project: {}", metadata->Path, error);
				}
			}
			if (!all && std::chrono::steady_clock::now() >= end)
				return;
		}
	}

	std::vector<AssetHandle> BakedProbeFiles::GetTrashed() const
	{
		std::vector<AssetHandle> trashed;
		trashed.reserve(m_Trashed.size());
		for (const TrashedFile& file : m_Trashed)
			trashed.push_back(file.Assets.Handles.front());
		return trashed;
	}

	void BakedProbeFiles::Restore(const std::unordered_set<AssetHandle>& used, std::string_view user)
	{
		EditorAssetManager* assets = m_Context.GetAssetManager();
		if (!assets)
			return;
		for (auto it = m_Trashed.begin(); it != m_Trashed.end();)
		{
			const AssetHandle file = it->Assets.Handles.front();
			std::string error;
			if (!used.contains(file))
			{
				++it;
				continue;
			}
			if (assets->RestoreFromTrash(it->Assets, &error))
			{
				Track(file);
				it = m_Trashed.erase(it);
				continue;
			}
			if (!std::exchange(it->Reported, true))
				ST_WARN("The baked '{}', which {} names again, could not be brought back from the trash (bake the probe again): {}", it->Assets.Path, user, error);
			++it;
		}
	}

	void BakedProbeFiles::RestoreUsedOnDisk()
	{
		if (!m_Trashed.empty())
			Restore(AssetReferences::FindUsedOnDisk(m_Context, GetTrashed()), "a document of the project");
	}

	void BakedProbeFiles::OnApplied(const EditorAction& action, bool undone, bool merged)
	{
		// What a sweep found unused may be used now.
		if (!m_Unused.empty())
		{
			m_Unused.clear();
			m_SweepDue = true;
		}
		// A merged step (a frame of a drag) follows one that was looked at, and picks no asset that is not in the project.
		if (m_Trashed.empty() || merged)
			return;
		const std::vector<AssetHandle> files = GetTrashed();
		const std::unordered_set<AssetHandle> trashed(files.begin(), files.end());
		std::vector<SceneEntityReference> references;
		if (action.ChangesScene())
		{
			Scene& scene = *m_Context.GetEditScene();
			// Only what the step touched can name them again, where the step says what that is.
			const Ref<const std::vector<EntityState>> states = action.GetSceneChange() == SceneChangeKind::Entities ? action.GetEntityStates(undone) : nullptr;
			if (states)
			{
				std::vector<UUID> entities;
				entities.reserve(states->size());
				for (const EntityState& state : *states)
					entities.push_back(state.ID);
				references = AssetReferences::FindInEntities(scene, entities, trashed);
			}
			else
			{
				references = AssetReferences::FindInScene(scene, trashed, std::numeric_limits<size_t>::max());
			}
		}
		std::unordered_set<AssetHandle> used = AssetReferences::FindUsedOnDisk(m_Context, files);
		for (const SceneEntityReference& reference : references)
			used.insert(reference.Asset);
		Restore(used, fmt::format("'{}'", action.GetName()));
		// What a document it wrote names may be searched for only later.
		m_LookDue = !m_Trashed.empty();
	}

}
