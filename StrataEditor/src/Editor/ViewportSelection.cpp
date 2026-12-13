#include "Editor/ViewportSelection.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"

#include <Strata/Core/Log.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Renderer/RenderDecals.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneGizmos.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstring>
#include <unordered_set>
#include <utility>

namespace Strata
{

	const char* BoxSelectModeToString(BoxSelectMode mode)
	{
		switch (mode)
		{
			case BoxSelectMode::Replace: return "replace";
			case BoxSelectMode::Add:     return "add";
			case BoxSelectMode::Remove:  return "remove";
		}
		return "replace";
	}

	std::optional<BoxSelectMode> BoxSelectModeFromString(std::string_view text)
	{
		for (const BoxSelectMode mode : { BoxSelectMode::Replace, BoxSelectMode::Add, BoxSelectMode::Remove })
		{
			if (text == BoxSelectModeToString(mode))
				return mode;
		}
		return std::nullopt;
	}

	const char* SimilarKindToString(SimilarKind kind)
	{
		switch (kind)
		{
			case SimilarKind::Prefab:   return "prefab";
			case SimilarKind::Mesh:     return "mesh";
			case SimilarKind::Material: return "material";
			case SimilarKind::Tag:      return "tag";
		}
		return "prefab";
	}

	std::optional<SimilarKind> SimilarKindFromString(std::string_view text)
	{
		for (const SimilarKind kind : { SimilarKind::Prefab, SimilarKind::Mesh, SimilarKind::Material, SimilarKind::Tag })
		{
			if (text == SimilarKindToString(kind))
				return kind;
		}
		return std::nullopt;
	}

	namespace ViewportSelection
	{

		namespace
		{

			// What a view leaves out of selection: hidden for editing, outside its local view, locked.
			bool IsUnselectable(Scene& scene, Entity entity, const EditorVisibility& visibility, uint32_t slot)
			{
				if (!entity || !scene.IsActiveInHierarchy(entity))
					return true;
				const ProxyVisibilityFilter filter = visibility.GetViewFilter(slot);
				return filter.Excludes(RenderScene::Get(scene).GetVisibilityBits(entity)) || visibility.IsLockedInScene(entity);
			}

			// The entity's origin in pixels of the view (top-left origin); nothing when it is behind the camera or outside its
			// depth range. Camera-relative, as SceneQuery projects.
			std::optional<glm::vec2> ProjectOrigin(Scene& scene, const SceneQueryView& view, Entity entity)
			{
				const SceneCamera& camera = *view.Camera;
				const glm::dvec3 world = glm::dvec3(glm::vec3(scene.GetWorldTransform(entity)[3]));
				const glm::vec3 relative = glm::vec3(world - glm::dvec3(camera.Position));
				const glm::vec4 clip = camera.Projection * glm::mat4(glm::mat3(camera.View)) * glm::vec4(relative, 1.0f);
				if (!(clip.w > 0.0f))
					return std::nullopt;
				const glm::vec3 ndc = glm::vec3(clip) / clip.w;
				if (!(ndc.z >= 0.0f && ndc.z <= 1.0f))
					return std::nullopt;
				return glm::vec2((ndc.x * 0.5f + 0.5f) * view.ViewportSize.x, (0.5f - ndc.y * 0.5f) * view.ViewportSize.y);
			}

			template<typename Component>
			void AddIcons(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const EditorVisibility& visibility, uint32_t slot,
				float iconDistance, std::vector<UUID>& found)
			{
				const glm::dvec3 cameraPosition(view.Camera->Position);
				for (const entt::entity handle : scene.GetRegistry().view<Component>())
				{
					const Entity entity(handle, &scene);
					if (IsUnselectable(scene, entity, visibility, slot))
						continue;
					// The view draws no icon further away (its gizmos' distance).
					const glm::dvec3 origin(glm::vec3(scene.GetWorldTransform(entity)[3]));
					if (glm::distance(origin, cameraPosition) > static_cast<double>(iconDistance))
						continue;
					const std::optional<glm::vec2> pixel = ProjectOrigin(scene, view, entity);
					if (pixel && pixel->x >= rect.Min.x && pixel->y >= rect.Min.y && pixel->x < rect.Max.x && pixel->y < rect.Max.y)
						found.push_back(entity.GetUUID());
				}
			}

			// The values Select Similar compares for one entity; nothing when it has none of that kind.
			std::optional<UUID> GetSimilarKey(Entity entity, SimilarKind kind)
			{
				switch (kind)
				{
					case SimilarKind::Prefab:
					{
						const Entity root = PrefabInstances::FindInstanceRoot(entity);
						return root ? std::optional<UUID>(PrefabInstances::GetPrefab(root)) : std::nullopt;
					}
					case SimilarKind::Mesh:
					case SimilarKind::Material:
					{
						if (!entity.HasComponent<MeshRendererComponent>())
							return std::nullopt;
						const MeshRendererComponent& renderer = entity.GetComponent<MeshRendererComponent>();
						if (kind == SimilarKind::Mesh)
							return renderer.Mesh.IsValid() ? std::optional<UUID>(renderer.Mesh) : std::nullopt;
						// Without an override the mesh's own materials draw: those of one mesh look alike.
						return renderer.Material.IsValid() ? renderer.Material : renderer.Mesh;
					}
					case SimilarKind::Tag:
						return std::nullopt;
				}
				return std::nullopt;
			}

		}

		void Apply(EditorContext& context, std::span<const UUID> found, BoxSelectMode mode)
		{
			switch (mode)
			{
				case BoxSelectMode::Replace:
					context.SetSelection(std::vector<UUID>(found.begin(), found.end()));
					return;
				case BoxSelectMode::Add:
				{
					std::vector<UUID> selection = context.GetSelection();
					for (const UUID id : found)
					{
						if (std::find(selection.begin(), selection.end(), id) == selection.end())
							selection.push_back(id);
					}
					context.SetSelection(std::move(selection));
					return;
				}
				case BoxSelectMode::Remove:
				{
					std::vector<UUID> selection = context.GetSelection();
					std::erase_if(selection, [&](UUID id) { return std::find(found.begin(), found.end(), id) != found.end(); });
					if (selection.size() != context.GetSelection().size())
						context.SetSelection(std::move(selection));
					return;
				}
			}
		}

		std::vector<UUID> ResolveEntityIDs(Scene& scene, std::span<const uint8_t> pixels, const EditorVisibility& visibility, uint32_t slot)
		{
			ST_PROFILE_FUNCTION();
			std::vector<UUID> found;
			std::unordered_set<uint32_t> seen;
			uint32_t previous = 0;
			const size_t count = pixels.size() / sizeof(uint32_t);
			for (size_t index = 0; index < count; index++)
			{
				// Read as bytes (the readback's storage), a pixel at a time; a run of one ID asks the set once.
				uint32_t id = 0;
				std::memcpy(&id, pixels.data() + index * sizeof(uint32_t), sizeof(id));
				if (id == previous)
					continue;
				previous = id;
				if (id == 0 || !seen.insert(id).second)
					continue;
				const Entity entity = SceneRenderer::GetEntityFromID(scene, id);
				if (!IsUnselectable(scene, entity, visibility, slot))
					found.push_back(entity.GetUUID());
			}
			return found;
		}

		float GetIconDistance(bool gizmosShown)
		{
			return gizmosShown ? SceneGizmoSettings {}.MaxDistance : 0.0f;
		}

		std::vector<UUID> FindIconEntities(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const EditorVisibility& visibility,
			uint32_t slot, float iconDistance)
		{
			std::vector<UUID> found;
			if (!(iconDistance > 0.0f) || !view.Camera || !(view.ViewportSize.x > 0.0f) || !(view.ViewportSize.y > 0.0f) || !(rect.Max.x > rect.Min.x) || !(rect.Max.y > rect.Min.y))
				return found;
			AddIcons<DirectionalLightComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			AddIcons<PointLightComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			AddIcons<SpotLightComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			AddIcons<RectLightComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			AddIcons<CameraComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			AddIcons<DecalComponent>(scene, view, rect, visibility, slot, iconDistance, found);
			// An entity with two of them (a camera with a light) once.
			std::vector<UUID> unique;
			unique.reserve(found.size());
			for (const UUID id : found)
			{
				if (std::find(unique.begin(), unique.end(), id) == unique.end())
					unique.push_back(id);
			}
			return unique;
		}

		std::vector<UUID> FindThrough(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const EditorVisibility& visibility,
			uint32_t slot, float iconDistance)
		{
			std::vector<UUID> found;
			for (const Entity entity : SceneQuery::QueryFrustum(scene, view, rect, visibility.MakeQueryFilter(slot)))
				found.push_back(entity.GetUUID());
			for (const UUID id : FindIconEntities(scene, view, rect, visibility, slot, iconDistance))
			{
				if (std::find(found.begin(), found.end(), id) == found.end())
					found.push_back(id);
			}
			return found;
		}

		Scope<BoxReadback> BoxReadback::Start(SceneRenderer& renderer, const Ref<Scene>& renderedScene, const glm::uvec2& imageSize,
			const SceneScreenRect& rect, const SceneCamera& camera, uint32_t slot, float iconDistance)
		{
			if (!renderedScene || renderer.GetViewportSize() != imageSize || imageSize.x == 0 || imageSize.y == 0)
				return nullptr;
			// Whole pixels the rectangle covers, inside the image.
			const glm::vec2 limit(imageSize);
			const glm::vec2 min = glm::clamp(glm::floor(rect.Min), glm::vec2(0.0f), limit);
			const glm::vec2 max = glm::clamp(glm::ceil(rect.Max), glm::vec2(0.0f), limit);
			if (!(max.x > min.x) || !(max.y > min.y))
				return nullptr;
			Scope<TextureReadback> readback = renderer.ReadEntityIDRegionAsync(static_cast<uint32_t>(min.x), static_cast<uint32_t>(min.y),
				static_cast<uint32_t>(max.x - min.x), static_cast<uint32_t>(max.y - min.y));
			if (!readback)
				return nullptr;
			Scope<BoxReadback> box(new BoxReadback());
			box->m_Readback = std::move(readback);
			box->m_Scene = renderedScene;
			box->m_Rect = rect;
			box->m_Camera = camera;
			box->m_ImageSize = limit;
			box->m_Slot = slot;
			box->m_IconDistance = iconDistance;
			box->m_Started = std::chrono::steady_clock::now();
			return box;
		}

		BoxReadback::~BoxReadback() = default;

		std::optional<std::vector<UUID>> BoxReadback::Poll(EditorContext& context, bool& outFailed, std::string* outError)
		{
			outFailed = false;
			const auto fail = [&](std::string message) -> std::optional<std::vector<UUID>>
			{
				outFailed = true;
				if (outError)
					*outError = std::move(message);
				return std::nullopt;
			};
			if (!m_Readback->IsReady())
			{
				if (std::chrono::steady_clock::now() - m_Started > c_BoxTimeout)
					return fail("the GPU did not finish reading the view's entity IDs back");
				return std::nullopt;
			}
			ReadbackImage image;
			if (!m_Readback->GetResult(image) || image.BytesPerPixel != sizeof(uint32_t))
				return fail("the view's entity IDs could not be read");
			const Ref<Scene> scene = m_Scene.lock();
			if (!scene || scene != context.GetActiveScene())
				return fail("the view showed another scene (play mode started or stopped)");
			const EditorVisibility& visibility = context.GetViewport().GetVisibility();
			std::vector<UUID> found = ResolveEntityIDs(*scene, image.Pixels, visibility, m_Slot);
			const SceneQueryView view { &m_Camera, m_ImageSize };
			for (const UUID id : FindIconEntities(*scene, view, m_Rect, visibility, m_Slot, m_IconDistance))
			{
				if (std::find(found.begin(), found.end(), id) == found.end())
					found.push_back(id);
			}
			return found;
		}

		Entity FindNextAlongRay(std::span<const SceneRayHit> hits, UUID current)
		{
			for (size_t index = 0; index < hits.size(); index++)
			{
				if (hits[index].HitEntity && hits[index].HitEntity.GetUUID() == current)
					return hits[(index + 1) % hits.size()].HitEntity;
			}
			return {};
		}

		Entity FindDecalAt(Scene& scene, const SceneRayHit& hit, const EditorVisibility& visibility, uint32_t slot)
		{
			if (!hit.HitEntity || !hit.OnTriangle)
				return {};
			const MeshRendererComponent* receiver = hit.HitEntity.TryGetComponent<MeshRendererComponent>();
			if (!receiver || !receiver->ReceiveDecals)
				return {};
			entt::registry& registry = scene.GetRegistry();
			Entity top;
			int32_t topOrder = 0;
			for (auto [handle, decal, world] : registry.view<DecalComponent, WorldTransformComponent>().each())
			{
				const Entity entity(handle, &scene);
				if (!decal.Material.IsValid() || IsUnselectable(scene, entity, visibility, slot))
					continue;
				// Where the scene draws it (RenderDecals' records): between fixed steps while it interpolates.
				const glm::mat4* drawn = scene.FindDrawnTransform(handle);
				RenderData::DecalData data;
				glm::vec4 bounds;
				if (!RenderDecals::MakeData(drawn ? *drawn : world.Matrix, decal, 0u, data, bounds) || !RenderDecals::ChangesSurfaces(data))
					continue;
				if (RenderDecals::GetCoverage(data, hit.Point, hit.Normal, hit.Distance) < c_DecalPickCoverage)
					continue;
				const int32_t order = std::clamp(decal.SortOrder, -DecalComponent::c_SortOrderRange, DecalComponent::c_SortOrderRange);
				if (!top || RenderDecals::LiesUnder(topOrder, top.GetUUID(), order, entity.GetUUID()))
				{
					top = entity;
					topOrder = order;
				}
			}
			return top;
		}

		std::vector<UUID> FindSimilar(Scene& scene, std::span<const UUID> selection, SimilarKind kind, const EditorVisibility& visibility)
		{
			std::vector<UUID> result;
			if (selection.empty())
				return result;
			std::unordered_set<UUID> keys;
			std::unordered_set<std::string> tags;
			for (const UUID id : selection)
			{
				const Entity entity = scene.GetEntityByUUID(id);
				if (!entity)
					continue;
				if (kind == SimilarKind::Tag)
				{
					if (entity.HasComponent<TagComponent>() && !entity.GetComponent<TagComponent>().Tag.empty())
						tags.insert(entity.GetComponent<TagComponent>().Tag);
				}
				else if (const std::optional<UUID> key = GetSimilarKey(entity, kind))
				{
					keys.insert(*key);
				}
			}
			// The selection first (its primary, the last, moved to the end afterwards), then the matches in the scene's order.
			result.assign(selection.begin(), selection.end());
			std::unordered_set<UUID> chosen(selection.begin(), selection.end());
			const auto consider = [&](Entity entity)
			{
				if (chosen.contains(entity.GetUUID()) || visibility.IsHiddenInScene(entity) || visibility.IsLockedInScene(entity))
					return;
				chosen.insert(entity.GetUUID());
				result.push_back(entity.GetUUID());
			};
			if (kind == SimilarKind::Prefab)
			{
				for (const UUID prefab : keys)
				{
					for (const Entity root : PrefabInstances::FindInstanceRoots(scene, prefab))
						consider(root);
				}
			}
			else if (kind == SimilarKind::Tag)
			{
				if (!tags.empty())
				{
					for (const auto [handle, tag] : scene.GetRegistry().view<TagComponent>().each())
					{
						if (tags.contains(tag.Tag))
							consider(Entity(handle, &scene));
					}
				}
			}
			else if (!keys.empty())
			{
				for (const entt::entity handle : scene.GetRegistry().view<MeshRendererComponent>())
				{
					const Entity entity(handle, &scene);
					const std::optional<UUID> key = GetSimilarKey(entity, kind);
					if (key && keys.contains(*key))
						consider(entity);
				}
			}
			// Keep the primary selection the primary (the last).
			const UUID primary = selection.back();
			std::erase(result, primary);
			result.push_back(primary);
			return result;
		}

		bool CanFindSimilar(Scene& scene, std::span<const UUID> selection, SimilarKind kind)
		{
			return std::any_of(selection.begin(), selection.end(), [&](UUID id)
			{
				const Entity entity = scene.GetEntityByUUID(id);
				if (!entity)
					return false;
				if (kind == SimilarKind::Tag)
					return entity.HasComponent<TagComponent>() && !entity.GetComponent<TagComponent>().Tag.empty();
				return GetSimilarKey(entity, kind).has_value();
			});
		}

		bool HasPrefabInstance(Scene& scene, std::span<const UUID> selection)
		{
			return std::any_of(selection.begin(), selection.end(), [&](UUID id)
			{
				const Entity entity = scene.GetEntityByUUID(id);
				return entity && PrefabInstances::FindInstanceRoot(entity);
			});
		}

	}

}
