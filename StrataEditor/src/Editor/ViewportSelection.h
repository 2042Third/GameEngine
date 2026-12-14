#pragma once

#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"

#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Math/Ray.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Entity.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	class EditorVisibility;
	class Scene;
	class TextureReadback;

	// How a box selection changes the selection (selection.box {mode}; a left drag from empty space, Shift adds, Ctrl removes).
	enum class BoxSelectMode : uint8_t
	{
		Replace = 0, // What the box found becomes the selection (nothing found: it clears)
		Add,         // What it found joins the selection
		Remove       // What it found leaves the selection
	};

	// "replace", "add", "remove".
	const char* BoxSelectModeToString(BoxSelectMode mode);
	std::optional<BoxSelectMode> BoxSelectModeFromString(std::string_view text);

	// What Select Similar compares (selection.similar {by}; Blender's Shift+G).
	enum class SimilarKind : uint8_t
	{
		Prefab = 0, // Instances of the same prefab (their roots; Select Linked)
		Mesh,       // Mesh renderers of the same mesh
		Material,   // The same material override (no override: the same mesh without one)
		Tag         // The same tag (not empty)
	};

	// "prefab", "mesh", "material", "tag".
	const char* SimilarKindToString(SimilarKind kind);
	std::optional<SimilarKind> SimilarKindFromString(std::string_view text);

	// Selection in the Scene view beyond a click (Blender's): box selection through the view's entity-ID image or, with Select
	// Through, through the scene's triangles (SceneQuery::QueryFrustum); a second click at one spot cycling along the ray;
	// Select Similar and Linked. Nothing here draws: the Scene view's panel and the selection.* commands call it. What is
	// hidden for editing, outside the view's local view or locked is never selected from the view (EditorVisibility). Main
	// thread only.
	namespace ViewportSelection
	{

		// A second click within this many pixels of the last one picks the next entity along the ray (click cycling).
		constexpr float c_CycleRadiusPixels = 3.0f;
		// A box readback that has not finished after this long is dropped (a lost or hung device).
		constexpr std::chrono::seconds c_BoxTimeout { 5 };

		// Changes the selection by what a box found (its order kept; the primary selection is the last one found, or stays).
		void Apply(EditorContext& context, std::span<const UUID> found, BoxSelectMode mode);

		// The entities a box finds among the IDs of the view's entity-ID image inside it (`pixels`: 4-byte IDs as read back;
		// each once, by first appearance in rows top first): IDs resolved in `scene` (GetEntityFromID), what the view leaves
		// out or what is locked dropped. Runs of one ID (a floor, a wall) cost one comparison a pixel.
		std::vector<UUID> ResolveEntityIDs(Scene& scene, std::span<const uint8_t> pixels, const EditorVisibility& visibility, uint32_t slot);

		// How far from the camera a view draws light and camera icons (its gizmos' SceneGizmoSettings::MaxDistance), or 0 when
		// it draws none (Gizmos off): a box takes only icons the view shows.
		float GetIconDistance(bool gizmosShown);

		// The lights, cameras and decals (drawn as icons, no surface of their own to hit) whose origin the view shows inside the rectangle, within
		// `iconDistance` of the camera (GetIconDistance; 0: none), and that the view does not leave out and are not locked:
		// what a box selects of them, through or not.
		std::vector<UUID> FindIconEntities(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const EditorVisibility& visibility,
			uint32_t slot, float iconDistance);

		// Select Through's box: every surface in the rectangle, behind others too (QueryFrustum), and the icons.
		std::vector<UUID> FindThrough(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const EditorVisibility& visibility,
			uint32_t slot, float iconDistance);

		// A box selection that reads the view's entity-ID image: started on the renderer's last frame, polled once per frame.
		class BoxReadback
		{
		public:
			// Null when the renderer has no frame of `imageSize` (being resized, never rendered) or the copy cannot be made.
			// `camera` is the camera the image was rendered through, for the icons' origins.
			static Scope<BoxReadback> Start(SceneRenderer& renderer, const Ref<Scene>& renderedScene, const glm::uvec2& imageSize,
				const SceneScreenRect& rect, const SceneCamera& camera, uint32_t slot, float iconDistance);
			~BoxReadback();

			BoxReadback(const BoxReadback&) = delete;
			BoxReadback& operator=(const BoxReadback&) = delete;

			// While the readback is pending: nothing, with `outFailed` false. Once it is ready: the entities found (resolved in
			// the scene that was rendered, which must still be the active one; ResolveEntityIDs and FindIconEntities). A timeout,
			// a failed map or another active scene: nothing, with `outFailed` true and `outError` saying why.
			std::optional<std::vector<UUID>> Poll(EditorContext& context, bool& outFailed, std::string* outError = nullptr);
		private:
			BoxReadback() = default;
		private:
			Scope<TextureReadback> m_Readback;
			std::weak_ptr<Scene> m_Scene;
			SceneScreenRect m_Rect;
			SceneCamera m_Camera;
			glm::vec2 m_ImageSize = glm::vec2(0.0f);
			uint32_t m_Slot = 1;
			float m_IconDistance = 0.0f;
			std::chrono::steady_clock::time_point m_Started;
		};

		// Click cycling: the entity after `current` along the ray's hits (nearest first, wrapping), when `current` is one of
		// them; invalid otherwise.
		Entity FindNextAlongRay(std::span<const SceneRayHit> hits, UUID current);

		// A decal covers less of a surface than this (RenderDecals::GetCoverage) where a click lands: the click takes the surface.
		constexpr float c_DecalPickCoverage = 0.05f;
		// The decal a click on a surface picks (what the person sees there): the topmost decal (drawing order) whose box holds
		// the hit point and that covers it at least c_DecalPickCoverage as the renderer weighs it (its material's alpha aside:
		// its textures are on the GPU), where the hit mesh receives decals and the decal can draw and changes something; one
		// the view leaves out or that is locked is passed over. Invalid when none does.
		Entity FindDecalAt(Scene& scene, const SceneRayHit& hit, const EditorVisibility& visibility, uint32_t slot);

		// Select Similar: the selection's own entities, then every other entity of the scene like one of them (`kind`),
		// leaving out what the Scene view hides for editing and what is locked, as Blender leaves out what cannot be selected.
		// Prefab compares the instances (the selected entity's instance root, every root of the same prefab). The selection's
		// primary stays the primary. Empty for an empty selection.
		std::vector<UUID> FindSimilar(Scene& scene, std::span<const UUID> selection, SimilarKind kind, const EditorVisibility& visibility);
		// Whether a selected entity belongs to a prefab instance (Select Linked has something to follow).
		bool HasPrefabInstance(Scene& scene, std::span<const UUID> selection);
		// Whether a selected entity has what `kind` compares (a prefab instance, a mesh renderer with a mesh, a tag): the menus
		// offer only kinds that can find something, as Blender greys out the others.
		bool CanFindSimilar(Scene& scene, std::span<const UUID> selection, SimilarKind kind);

	}

}
