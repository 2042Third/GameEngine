#include "Editor/BakedProbeFiles.h"

#include "Editor/AssetReferences.h"
#include "Editor/EditorContext.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		// What the scene's probes name.
		std::unordered_set<AssetHandle> GetNamedFiles(Scene& scene)
		{
			std::unordered_set<AssetHandle> named;
			for (const auto [entity, probe] : scene.GetRegistry().view<ReflectionProbeComponent>().each())
			{
				named.insert(probe.Capture);
				named.insert(probe.RoomLight);
			}
			return named;
		}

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
				|| std::any_of(m_Trashed.begin(), m_Trashed.end(), [&path](const TrashedAssets& trashed) { return trashed.Path == path; });
		};
		std::string name = stem;
		for (uint32_t index = 1; isTaken(name); index++)
			name = fmt::format("{} ({})", stem, index);
		return name;
	}

	bool BakedProbeFiles::IsDiskKnown() const
	{
		const EditorAssetManager* assets = m_Context.GetAssetManager();
		return assets && !assets->IsScanning() && !assets->HasPendingReferenceSearches() && !m_Context.GetDocumentSaver().IsBusy();
	}

	void BakedProbeFiles::Update()
	{
		if (!m_SweepDue || !IsDiskKnown())
			return;
		m_SweepDue = false;
		TrashUnused();
	}

	void BakedProbeFiles::OnSceneGoes(bool everything)
	{
		// Nothing waits here: without knowing what the disk names, every file stays.
		if (IsDiskKnown())
			TrashUnused();
		if (everything)
		{
			m_Files.clear();
			m_Trashed.clear();
			m_SweepDue = false;
			return;
		}
		const std::unordered_set<AssetHandle> named = GetNamedFiles(*m_Context.GetEditScene());
		std::erase_if(m_Files, [&named](AssetHandle file) { return named.contains(file); });
	}

	void BakedProbeFiles::TrashUnused()
	{
		EditorAssetManager* assets = m_Context.GetAssetManager();
		if (!assets || m_Files.empty())
			return;
		for (const AssetHandle file : AssetReferences::FindUnused(m_Context, m_Files))
		{
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(file);
			if (!metadata)
				continue; // Deleted meanwhile (asset.delete, whose undo brings it back)
			TrashedAssets trashed;
			std::string error;
			if (!assets->MoveToTrash(metadata->Path, trashed, &error))
			{
				// Tried again with the next save.
				ST_WARN("The baked '{}', which nothing uses any more, stays in the project: {}", metadata->Path, error);
				continue;
			}
			std::erase(m_Files, file);
			m_Trashed.push_back(std::move(trashed));
		}
	}

	void BakedProbeFiles::OnApplied(const EditorAction& action, bool /*undone*/, bool /*merged*/)
	{
		EditorAssetManager* assets = m_Context.GetAssetManager();
		if (m_Trashed.empty() || !assets || !action.ChangesScene())
			return;
		const std::unordered_set<AssetHandle> named = GetNamedFiles(*m_Context.GetEditScene());
		for (auto it = m_Trashed.begin(); it != m_Trashed.end();)
		{
			const AssetHandle file = it->Handles.front(); // One file each (TrashUnused)
			std::string error;
			if (!named.contains(file))
			{
				++it;
				continue;
			}
			if (assets->RestoreFromTrash(*it, &error))
			{
				Track(file);
				it = m_Trashed.erase(it);
				continue;
			}
			ST_WARN("The baked '{}', which '{}' names again, could not be brought back from the trash (bake the probe again): {}", it->Path, action.GetName(),
				error);
			++it;
		}
	}

}
