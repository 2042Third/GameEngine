#include "stpch.h"
#include "Strata/Renderer/SceneGizmos.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Math/Frustum.h"
#include "Strata/Math/Math.h"
#include "Strata/Reflection/ComponentGizmo.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Renderer/AreaLights.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr float c_DirectionalArrowLength = 1.5f;

		struct GizmoTransform
		{
			glm::vec3 Translation = glm::vec3(0.0f);
			glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 Scale = glm::vec3(1.0f);
		};

		bool Decompose(const glm::mat4& matrix, GizmoTransform& outTransform)
		{
			return Math::DecomposeTransform(matrix, outTransform.Translation, outTransform.Rotation, outTransform.Scale);
		}

		glm::vec4 LightColor(const glm::vec3& color)
		{
			return glm::vec4(glm::clamp(color, glm::vec3(0.0f), glm::vec3(1.0f)), 1.0f);
		}

		// The view leaves the entity out by its visibility bits (SceneGizmoSettings::Visibility).
		bool IsExcluded(const SceneGizmoSettings& settings, entt::entity entity)
		{
			return settings.VisibilityScene && settings.Visibility.IsActive() && settings.Visibility.Excludes(settings.VisibilityScene->GetVisibilityBits(entity));
		}

#ifdef ST_DEBUG
		// The settings' lists are searched by handle. Checked in Debug builds only (IsSortedByHandle), and a list several of
		// them share, as the editor's selection is, once.
		void CheckSorted(const SceneGizmoSettings& settings)
		{
			std::span<const Entity> checked;
			for (const std::span<const Entity> listed : { settings.ColliderEntities, settings.LightRangeEntities, settings.JointEntities, settings.DecalEntities,
				settings.PlaneEntities, settings.FaintPlanes, settings.CameraFrustumEntities })
			{
				if (listed.data() == checked.data() && listed.size() == checked.size())
					continue;
				ST_CORE_ASSERT(IsSortedByHandle(listed), "The entity lists of SceneGizmoSettings must be sorted by entity handle");
				checked = listed;
			}
		}
#endif

		// What the settings' view lets through: shapes in its frustum and distance, and whether they show as icons.
		class GizmoView
		{
		public:
			explicit GizmoView(const SceneGizmoSettings& settings)
				: m_Settings(settings)
			{
				if (settings.View)
				{
					m_Frustum.emplace(settings.View->ViewProjection);
					m_TanHalfFOV = std::tan(settings.View->VerticalFOV * 0.5f);
				}
			}

			// Whether a shape within the sphere is drawn at all.
			bool IsVisible(const glm::vec3& center, float radius) const
			{
				if (!m_Settings.View)
					return true;
				if (glm::length(center - m_Settings.View->Position) - radius > m_Settings.MaxDistance)
					return false;
				return m_Frustum->IsSphereVisible(center, radius);
			}

			// Whether a shape of this bounding sphere would be too small on screen to read (MinShapePixels): an icon then.
			bool IsIcon(const glm::vec3& center, float radius) const
			{
				return m_Settings.View && 2.0f * radius < GetWorldSize(center, m_Settings.MinShapePixels);
			}

			// The world size of an icon at a position.
			float GetIconSize(const glm::vec3& center) const
			{
				return GetWorldSize(center, m_Settings.IconPixels);
			}

			// A diamond facing the view, `size` across, in a packed color (DebugDraw::PackColor).
			void DrawDiamond(DebugDraw& debugDraw, const glm::vec3& center, float size, uint32_t color, DebugDrawDepth depth) const
			{
				const glm::vec3 right = m_Settings.View->Right * (size * 0.5f);
				const glm::vec3 up = m_Settings.View->Up * (size * 0.5f);
				debugDraw.Line(center + up, center + right, color, depth);
				debugDraw.Line(center + right, center - up, color, depth);
				debugDraw.Line(center - up, center - right, color, depth);
				debugDraw.Line(center - right, center + up, color, depth);
			}

			const SceneGizmoView& GetView() const { return *m_Settings.View; }
		private:
			// The world size of `pixels` (of the viewport's height) at a position.
			float GetWorldSize(const glm::vec3& center, float pixels) const
			{
				const SceneGizmoView& view = *m_Settings.View;
				const float fraction = std::max(pixels, 1.0f) / std::max(view.ViewportHeight, 1.0f);
				if (view.Orthographic)
					return fraction * view.VerticalFOV;
				const float distance = std::max(glm::length(center - view.Position), 1.0e-3f);
				return fraction * 2.0f * distance * m_TanHalfFOV;
			}
		private:
			const SceneGizmoSettings& m_Settings;
			std::optional<Frustum> m_Frustum;
			float m_TanHalfFOV = 0.0f;
		};

		// The color of a shape of a group's gizmo.
		glm::vec4 GetShapeColor(ComponentGizmoGroup group, ComponentGizmoShape::Shade shade, const SceneGizmoSettings& settings)
		{
			if (shade == ComponentGizmoShape::Shade::Warning)
				return settings.JointWarningColor;
			if (shade == ComponentGizmoShape::Shade::Muted)
				return settings.JointMutedColor;
			if (shade == ComponentGizmoShape::Shade::Shut)
				return settings.ShutColor;
			if (shade == ComponentGizmoShape::Shade::Open)
				return settings.OpenColor;
			if (group == ComponentGizmoGroup::Joint)
				return shade == ComponentGizmoShape::Shade::Secondary ? settings.JointSecondaryColor : settings.JointColor;
			return settings.ColliderColor;
		}

		// A unit direction, or the fallback for a degenerate one.
		glm::vec3 NormalizeOr(const glm::vec3& direction, const glm::vec3& fallback)
		{
			const float length = glm::length(direction);
			return length > 1e-6f && std::isfinite(length) ? direction / length : fallback;
		}

		// A shape of a component's gizmo (ComponentInfoBuilder::Gizmo), culled by the view, in a color. Mesh bounds show only
		// for a mesh that is loaded: gizmos never request assets.
		void DrawShape(DebugDraw& debugDraw, const ComponentGizmoShape& shape, const glm::vec4& color, DebugDrawDepth depth, const AssetManagerBase* assets,
			const SceneGizmoSettings& settings, const GizmoView& view)
		{
			const glm::vec3 origin(shape.Transform[3]);
			switch (shape.Type)
			{
				case ComponentGizmoShape::Kind::Box:
				{
					if (view.IsVisible(origin, glm::length(shape.HalfExtents)))
						debugDraw.Box(shape.Transform, shape.HalfExtents, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Sphere:
				{
					if (view.IsVisible(origin, shape.Radius))
						debugDraw.Sphere(origin, shape.Radius, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Capsule:
				{
					if (view.IsVisible(origin, shape.Radius + shape.HalfHeight))
						debugDraw.Capsule(shape.Transform, shape.Radius, shape.HalfHeight, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::MeshBounds:
				{
					const Ref<Mesh> mesh = assets && assets->GetAssetState(shape.Mesh) == AssetState::Ready ? assets->PeekLoadedAsset<Mesh>(shape.Mesh) : nullptr;
					if (!mesh || !mesh->GetBounds().IsValid())
						return;
					const AABB& bounds = mesh->GetBounds();
					const AABB worldBounds = bounds.Transformed(shape.Transform);
					if (view.IsVisible(worldBounds.GetCenter(), glm::length(worldBounds.GetExtents())))
						debugDraw.Box(shape.Transform * glm::translate(glm::mat4(1.0f), bounds.GetCenter()), bounds.GetExtents(), color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Segment:
				case ComponentGizmoShape::Kind::Arrow:
				{
					if (!view.IsVisible((shape.Start + shape.End) * 0.5f, glm::length(shape.End - shape.Start) * 0.5f))
						return;
					if (shape.Type == ComponentGizmoShape::Kind::Arrow)
						debugDraw.Arrow(shape.Start, shape.End, color, depth, 0.1f);
					else
						debugDraw.Line(shape.Start, shape.End, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Arc:
				{
					if (view.IsVisible(origin, shape.Radius))
						debugDraw.Arc(origin, glm::vec3(shape.Transform[1]), glm::vec3(shape.Transform[0]), shape.Radius, shape.StartAngle, shape.EndAngle, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Cone:
				{
					// Its sides from the apex to the rim, and the rim; any width up to a half turn (DebugDraw::Cone stops short of
					// a quarter turn).
					const float halfAngle = std::clamp(shape.HalfAngle, 0.0f, glm::pi<float>());
					if (!(shape.Radius > 0.0f) || !std::isfinite(shape.Radius) || !view.IsVisible(origin, shape.Radius))
						return;
					const glm::vec3 axis = NormalizeOr(glm::vec3(shape.Transform[1]), glm::vec3(0.0f, 1.0f, 0.0f));
					const glm::vec3 axisU = NormalizeOr(glm::vec3(shape.Transform[0]) - axis * glm::dot(glm::vec3(shape.Transform[0]), axis), glm::vec3(1.0f, 0.0f, 0.0f));
					const glm::vec3 axisV = glm::cross(axis, axisU);
					const glm::vec3 rimCenter = origin + axis * (shape.Radius * std::cos(halfAngle));
					const float rimRadius = shape.Radius * std::sin(halfAngle);
					const uint32_t packed = DebugDraw::PackColor(color);
					for (const glm::vec3& side : { axisU, axisV, -axisU, -axisV })
						debugDraw.Line(origin, rimCenter + side * rimRadius, packed, depth);
					if (rimRadius > 1e-4f)
						debugDraw.Circle(rimCenter, axis, rimRadius, color, depth);
					return;
				}
				case ComponentGizmoShape::Kind::Point:
				case ComponentGizmoShape::Kind::Marker:
				{
					// In a view, a diamond facing it, as large on screen at any distance (a marker as an icon, a point half that);
					// without one, three crossed lines.
					if (settings.View)
					{
						const float size = view.GetIconSize(origin) * (shape.Type == ComponentGizmoShape::Kind::Marker ? 1.0f : 0.5f);
						if (view.IsVisible(origin, size))
							view.DrawDiamond(debugDraw, origin, size, DebugDraw::PackColor(color), depth);
						return;
					}
					const float half = std::max(shape.Radius, 0.0f) * 0.5f;
					const uint32_t packed = DebugDraw::PackColor(color);
					debugDraw.Line(origin - glm::vec3(half, 0.0f, 0.0f), origin + glm::vec3(half, 0.0f, 0.0f), packed, depth);
					debugDraw.Line(origin - glm::vec3(0.0f, half, 0.0f), origin + glm::vec3(0.0f, half, 0.0f), packed, depth);
					debugDraw.Line(origin - glm::vec3(0.0f, 0.0f, half), origin + glm::vec3(0.0f, 0.0f, half), packed, depth);
					return;
				}
			}
		}

		// The shapes of a component's gizmo in its group's colors. Joints sit on or inside their bodies (a door's hinge, a wheel's
		// axle), and so do passages (a door's box): what the scene's geometry hides of them is drawn again on top, faint. Points and markers of any group (a joint's
		// anchor, a body's center of mass) are inside bodies too and small: they are drawn again on top whole, as handles.
		void DrawShapes(DebugDraw& debugDraw, const ComponentGizmoShapes& shapes, ComponentGizmoGroup group, const AssetManagerBase* assets,
			const SceneGizmoSettings& settings, const GizmoView& view)
		{
			const bool tested = settings.Depth == DebugDrawDepth::Tested;
			for (uint32_t index = 0; index < shapes.Count; index++)
			{
				const ComponentGizmoShape& shape = shapes.Shapes[index];
				const glm::vec4 color = GetShapeColor(group, shape.Color, settings);
				DrawShape(debugDraw, shape, color, settings.Depth, assets, settings, view);
				const bool handle = shape.Type == ComponentGizmoShape::Kind::Point || shape.Type == ComponentGizmoShape::Kind::Marker;
				const bool passage = shape.Color == ComponentGizmoShape::Shade::Shut || shape.Color == ComponentGizmoShape::Shade::Open;
				if (tested && (handle || passage || group == ComponentGizmoGroup::Joint))
				{
					const float alpha = handle ? 1.0f : passage ? settings.PassageHiddenAlpha : settings.JointHiddenAlpha;
					DrawShape(debugDraw, shape, glm::vec4(glm::vec3(color), color.a * alpha), DebugDrawDepth::OnTop, assets, settings, view);
				}
			}
		}

		// What the modules' gizmo functions ask of the scene: ids, and which entities show their whole joint gizmo.
		class GizmoScene final : public ComponentGizmoScene
		{
		public:
			GizmoScene(const Scene& scene, const SceneGizmoSettings& settings, const GizmoView& view)
				: m_Scene(scene), m_Settings(settings), m_View(view)
			{
			}

			entt::entity FindEntity(UUID id) const override
			{
				const Entity entity = id.IsValid() ? m_Scene.GetEntityByUUID(id) : Entity();
				return entity ? entity.GetHandle() : entt::entity(entt::null);
			}

			bool IsDetailed(entt::entity entity) const override
			{
				return m_Settings.AllJoints || (entity != entt::null && IsListed(m_Settings.JointEntities, m_Scene, entity));
			}

			bool IsInView(const glm::vec3& center, float radius) const override
			{
				return m_View.IsVisible(center, radius);
			}
		private:
			const Scene& m_Scene;
			const SceneGizmoSettings& m_Settings;
			const GizmoView& m_View;
		};

		// What drawing gizmos reuses from component to component: one shape list (a gizmo fills at most c_MaxShapes).
		struct GizmoDrawContext
		{
			DebugDraw& Draw;
			const entt::registry& Registry;
			const AssetManagerBase* Assets;
			const SceneGizmoSettings& Settings;
			const GizmoView& View;
			const GizmoScene& Scene;
			ComponentGizmoShapes Shapes;
		};

		// The gizmo of one component of an entity of the scene, when it has one.
		void DrawComponentGizmo(GizmoDrawContext& draw, entt::entity entity, const ComponentInfo& info, const void* component, const glm::mat4& world)
		{
			if (IsExcluded(draw.Settings, entity))
				return;
			draw.Shapes.Count = 0;
			if (info.Gizmo(ComponentGizmoContext { draw.Registry, entity, component, world, draw.Scene }, draw.Shapes))
				DrawShapes(draw.Draw, draw.Shapes, info.GizmoGroup, draw.Assets, draw.Settings, draw.View);
		}

		// Every component of a group of one entity (an entity of the settings' list).
		void DrawEntityGizmos(GizmoDrawContext& draw, entt::entity entity, ComponentGizmoGroup group)
		{
			const WorldTransformComponent* world = draw.Registry.try_get<WorldTransformComponent>(entity);
			if (!world || !world->ActiveInHierarchy)
				return;
			for (const ComponentInfo* info : ComponentRegistry::GetAll())
			{
				if (!info->Gizmo || info->GizmoGroup != group)
					continue;
				const entt::sparse_set* storage = draw.Registry.storage(info->TypeId);
				if (storage && storage->contains(entity))
					DrawComponentGizmo(draw, entity, *info, storage->value(entity), world->Matrix);
			}
		}

		// The gizmos of a group's components, type by type in registration order, of every active entity that `include` accepts.
		template<typename Include>
		void DrawAllGizmos(GizmoDrawContext& draw, ComponentGizmoGroup group, const Include& include)
		{
			const auto* worlds = draw.Registry.storage<WorldTransformComponent>();
			if (!worlds)
				return;
			for (const ComponentInfo* info : ComponentRegistry::GetAll())
			{
				if (!info->Gizmo || info->GizmoGroup != group)
					continue;
				const entt::sparse_set* storage = draw.Registry.storage(info->TypeId);
				if (!storage)
					continue;
				for (const entt::entity entity : *storage)
				{
					const WorldTransformComponent* world = worlds->contains(entity) ? &worlds->get(entity) : nullptr;
					if (!world || !world->ActiveInHierarchy || !include(entity))
						continue;
					DrawComponentGizmo(draw, entity, *info, storage->value(entity), world->Matrix);
				}
			}
		}

	}

	bool IsListed(std::span<const Entity> listed, const Scene& scene, entt::entity entity)
	{
		const auto it = std::lower_bound(listed.begin(), listed.end(), entity, [](const Entity& a, entt::entity b) { return a.GetHandle() < b; });
		return it != listed.end() && it->GetHandle() == entity && it->GetScene() == &scene;
	}

	bool IsSortedByHandle(std::span<const Entity> listed)
	{
		return std::is_sorted(listed.begin(), listed.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
	}

	void DrawSceneGizmos(DebugDraw& debugDraw, const Scene& scene, const SceneGizmoSettings& settings)
	{
		ST_PROFILE_FUNCTION();
#ifdef ST_DEBUG
		CheckSorted(settings);
#endif
		const entt::registry& registry = scene.GetRegistry();
		const DebugDrawDepth depth = settings.Depth;
		const GizmoView view(settings);

		if (settings.Lights)
		{
			for (auto [entity, light, world] : registry.view<DirectionalLightComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity))
					continue;
				if (!world.ActiveInHierarchy)
					continue;
				const glm::vec3 position(world.Matrix[3]);
				const glm::vec3 direction(world.Matrix * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
				const float length = glm::length(direction);
				if (!(length > 1e-6f) || !view.IsVisible(position, c_DirectionalArrowLength))
					continue;
				if (view.IsIcon(position, c_DirectionalArrowLength))
				{
					const float size = view.GetIconSize(position);
					const uint32_t color = DebugDraw::PackColor(LightColor(light.Color));
					view.DrawDiamond(debugDraw, position, size, color, depth);
					debugDraw.Line(position, position + direction / length * size, color, depth);
					continue;
				}
				debugDraw.Arrow(position, position + direction / length * c_DirectionalArrowLength, LightColor(light.Color), depth);
			}
			for (auto [entity, light, world] : registry.view<PointLightComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity))
					continue;
				const glm::vec3 position(world.Matrix[3]);
				// A light whose range is not shown is its icon wherever it is (only with a view: icons face it).
				const bool ranged = settings.AllLightRanges || IsListed(settings.LightRangeEntities, scene, entity);
				if (!world.ActiveInHierarchy || (!ranged && !settings.View) || (ranged && !view.IsVisible(position, light.Range)))
					continue;
				if (!ranged || view.IsIcon(position, light.Range))
				{
					// Far away, a point light is a diamond with a cross, small and the same size on screen at any distance.
					const float size = view.GetIconSize(position);
					if (!view.IsVisible(position, size))
						continue;
					const uint32_t color = DebugDraw::PackColor(LightColor(light.Color));
					const glm::vec3 right = view.GetView().Right * (size * 0.25f);
					const glm::vec3 up = view.GetView().Up * (size * 0.25f);
					view.DrawDiamond(debugDraw, position, size, color, depth);
					debugDraw.Line(position - right, position + right, color, depth);
					debugDraw.Line(position - up, position + up, color, depth);
					continue;
				}
				debugDraw.Sphere(position, light.Range, LightColor(light.Color), depth);
			}
			for (auto [entity, light, world] : registry.view<SpotLightComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity))
					continue;
				if (!world.ActiveInHierarchy)
					continue;
				const glm::vec3 position(world.Matrix[3]);
				const glm::vec3 direction(world.Matrix * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
				const float directionLength = glm::length(direction);
				const float outer = glm::radians(std::clamp(light.OuterConeAngle, 0.1f, 89.9f));
				// The cone's slant edge is as long as the range.
				const float coneLength = light.Range * std::cos(outer);
				const float baseRadius = light.Range * std::sin(outer);
				const glm::vec3 axis = directionLength > 1e-6f ? direction / directionLength : glm::vec3(0.0f, 0.0f, -1.0f);
				const glm::vec3 coneCenter = position + axis * (coneLength * 0.5f);
				const float coneRadius = std::sqrt(coneLength * coneLength * 0.25f + baseRadius * baseRadius);
				const bool ranged = settings.AllLightRanges || IsListed(settings.LightRangeEntities, scene, entity);
				if ((!ranged && !settings.View) || (ranged && !view.IsVisible(coneCenter, coneRadius)))
					continue;
				if (!ranged || view.IsIcon(coneCenter, coneRadius))
				{
					// A diamond with a stroke along the light's direction.
					const float size = view.GetIconSize(position);
					if (!view.IsVisible(position, size))
						continue;
					const uint32_t color = DebugDraw::PackColor(LightColor(light.Color));
					view.DrawDiamond(debugDraw, position, size, color, depth);
					debugDraw.Line(position, position + axis * size, color, depth);
					continue;
				}
				debugDraw.Cone(position, direction, coneLength, outer, LightColor(light.Color), depth);
			}
			for (auto [entity, light, world] : registry.view<RectLightComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity))
					continue;
				if (!world.ActiveInHierarchy)
					continue;
				// The face as the renderer shades it (its record's axes and size; an unlit light's face too), and its reach.
				const AreaLights::Record face = AreaLights::MakeRecord(world.Matrix, true, glm::vec3(1.0f), 1.0f, glm::vec2(light.Width, light.Height) * 0.5f,
					std::max(light.Range, 0.01f), light.TwoSided);
				if (!face.Drawn)
					continue;
				const glm::vec3 axisX = face.AxisX * face.HalfExtents.x;
				const glm::vec3 axisY = face.AxisY * face.HalfExtents.y;
				const float halfDiagonal = glm::length(face.HalfExtents);
				const bool ranged = settings.AllLightRanges || IsListed(settings.LightRangeEntities, scene, entity);
				if (!view.IsVisible(face.Center, ranged ? face.BoundsRadius : halfDiagonal))
					continue;
				const glm::vec4 color = LightColor(light.Color);
				if (view.IsIcon(face.Center, halfDiagonal))
				{
					// Far away, a rect light is a diamond with a small rectangle in it, facing the view.
					const float size = view.GetIconSize(face.Center);
					if (!view.IsVisible(face.Center, size))
						continue;
					const uint32_t packed = DebugDraw::PackColor(color);
					const glm::vec3 right = view.GetView().Right * (size * 0.25f);
					const glm::vec3 up = view.GetView().Up * (size * 0.125f);
					view.DrawDiamond(debugDraw, face.Center, size, packed, depth);
					debugDraw.Line(face.Center - right - up, face.Center + right - up, packed, depth);
					debugDraw.Line(face.Center + right - up, face.Center + right + up, packed, depth);
					debugDraw.Line(face.Center + right + up, face.Center - right + up, packed, depth);
					debugDraw.Line(face.Center - right + up, face.Center - right - up, packed, depth);
					continue;
				}
				// The face's outline, a stroke along the way it shines (both ways when two-sided) a quarter of its shorter side
				// long, and its reach where ranges show.
				const glm::vec3 corners[4] = { face.Center - axisX - axisY, face.Center + axisX - axisY, face.Center + axisX + axisY, face.Center - axisX + axisY };
				for (uint32_t corner = 0; corner < 4; corner++)
					debugDraw.Line(corners[corner], corners[(corner + 1) % 4], color, depth);
				const float stroke = 0.5f * std::min(face.HalfExtents.x, face.HalfExtents.y);
				debugDraw.Line(face.Center, face.Center + face.Normal * stroke, color, depth);
				if (light.TwoSided)
					debugDraw.Line(face.Center, face.Center - face.Normal * stroke, color, depth);
				if (ranged)
					debugDraw.Sphere(face.Center, face.BoundsRadius, color, depth);
			}
		}

		if (settings.Decals)
		{
			const uint32_t packed = DebugDraw::PackColor(settings.DecalColor);
			for (auto [entity, decal, world] : registry.view<DecalComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity) || !world.ActiveInHierarchy)
					continue;
				// The box as RenderDecals projects it: a unit cube scaled by the decal's Size, then by the entity's transform.
				const glm::vec3 halfExtents = decal.GetBoxSize() * 0.5f;
				const glm::vec3 center(world.Matrix[3]);
				const glm::vec3 up = glm::vec3(world.Matrix[1]) * halfExtents.y;
				const float radius = glm::length(glm::mat3(world.Matrix) * halfExtents);
				const bool detailed = settings.AllDecals || IsListed(settings.DecalEntities, scene, entity);
				// A transform that is not finite draws nothing (nor does the renderer).
				if (!std::isfinite(radius) || !std::isfinite(center.x + center.y + center.z) || !std::isfinite(up.x + up.y + up.z))
					continue;
				if ((!detailed && !settings.View) || !view.IsVisible(center, detailed ? radius : 0.0f))
					continue;
				if (!detailed || view.IsIcon(center, radius))
				{
					// A diamond with a stroke along the way the decal projects.
					const float size = view.GetIconSize(center);
					if (!view.IsVisible(center, size))
						continue;
					view.DrawDiamond(debugDraw, center, size, packed, depth);
					const float upLength = glm::length(up);
					if (upLength > 1e-6f)
						debugDraw.Line(center, center - up * (size * 0.5f / upLength), packed, depth);
					continue;
				}
				debugDraw.Box(world.Matrix, halfExtents, settings.DecalColor, depth);
				// From the top face's center to the bottom's: the surfaces it lies on face the arrow's tail.
				debugDraw.Arrow(center + up, center - up, settings.DecalColor, depth, 0.4f * glm::length(up));
			}
		}

		if (settings.Planes)
		{
			for (auto [entity, component, world] : registry.view<PlanarReflectionComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity) || !world.ActiveInHierarchy)
					continue;
				// The rectangle the renderer mirrors at; one without an area draws nothing, here as there.
				PlanarReflectionOrder::Plane plane;
				if (!PlanarReflectionOrder::MakePlane(world.Matrix, component.Size, plane))
					continue;
				const glm::vec3 center(plane.Center);
				if (!view.IsVisible(center, glm::length(glm::abs(plane.HalfX) + glm::abs(plane.HalfZ))))
					continue;
				glm::vec4 color = settings.PlaneColor;
				if (settings.AllPlanesFaint || IsListed(settings.FaintPlanes, scene, entity))
					color.a *= SceneGizmoSettings::c_FaintPlaneAlpha;
				const uint32_t packed = DebugDraw::PackColor(color);
				// Drawn just above the surface the plane lies on, whose own depth would otherwise break the lines up.
				const auto lift = [&settings, &plane](const glm::vec3& point)
				{
					constexpr float c_Lift = 0.002f; // Of the distance to the view: about two pixels
					return settings.View ? point + plane.Normal * (c_Lift * glm::distance(point, settings.View->Position)) : point;
				};
				const glm::vec3 middle = lift(center);
				const glm::vec3 corners[4] = { lift(center - plane.HalfX - plane.HalfZ), lift(center + plane.HalfX - plane.HalfZ),
					lift(center + plane.HalfX + plane.HalfZ), lift(center - plane.HalfX + plane.HalfZ) };
				for (uint32_t corner = 0; corner < 4; corner++)
					debugDraw.Line(corners[corner], corners[(corner + 1) % 4], packed, depth);
				if (settings.AllPlaneArrows || IsListed(settings.PlaneEntities, scene, entity))
				{
					const float length = 0.5f * std::min(glm::length(plane.HalfX), glm::length(plane.HalfZ));
					debugDraw.Arrow(middle, middle + plane.Normal * length, color, depth, 0.4f * length);
				}
			}
		}

		if (settings.Cameras)
		{
			for (auto [entity, camera, world] : registry.view<CameraComponent, WorldTransformComponent>().each())
			{
				if (IsExcluded(settings, entity))
					continue;
				GizmoTransform transform;
				if (!world.ActiveInHierarchy || !Decompose(world.Matrix, transform))
					continue;
				CameraComponent shown = camera;
				const bool full = settings.AllCameraFrustums || IsListed(settings.CameraFrustumEntities, scene, entity);
				const float maxLength = std::max(full ? settings.MaxCameraFrustumLength : settings.CameraDisplaySize, 1e-3f);
				float length = 0.0f;
				float halfHeight = 0.0f;
				if (shown.Projection == ProjectionType::Perspective)
				{
					shown.PerspectiveFar = std::min(shown.PerspectiveFar, std::max(maxLength, shown.PerspectiveNear + 1e-3f));
					length = shown.PerspectiveFar;
					halfHeight = length * std::tan(glm::radians(shown.PerspectiveFOV) * 0.5f);
				}
				else
				{
					shown.OrthographicFar = std::min(shown.OrthographicFar, std::max(maxLength, shown.OrthographicNear + 1e-3f));
					length = shown.OrthographicFar;
					halfHeight = shown.OrthographicSize * 0.5f;
				}
				// The frustum's corners are within this distance of the camera.
				const float radius = std::sqrt(length * length + halfHeight * halfHeight * (1.0f + settings.CameraAspectRatio * settings.CameraAspectRatio));
				if (!std::isfinite(radius) || !view.IsVisible(transform.Translation, radius))
					continue;
				if (view.IsIcon(transform.Translation, radius))
				{
					// A small body facing the view, with a stroke along the camera's view direction.
					const float size = view.GetIconSize(transform.Translation);
					if (!view.IsVisible(transform.Translation, size))
						continue;
					const glm::vec3 right = view.GetView().Right * (size * 0.5f);
					const glm::vec3 up = view.GetView().Up * (size * 0.35f);
					const glm::vec3& center = transform.Translation;
					const uint32_t color = DebugDraw::PackColor(settings.CameraColor);
					debugDraw.Line(center - right - up, center + right - up, color, depth);
					debugDraw.Line(center + right - up, center + right + up, color, depth);
					debugDraw.Line(center + right + up, center - right + up, color, depth);
					debugDraw.Line(center - right + up, center - right - up, color, depth);
					debugDraw.Line(center, center + transform.Rotation * glm::vec3(0.0f, 0.0f, -size), color, depth);
					continue;
				}
				// The view ignores the entity's scale, like SceneCamera::FromEntity.
				const glm::mat4 cameraView = glm::inverse(glm::translate(glm::mat4(1.0f), transform.Translation) * glm::mat4_cast(transform.Rotation));
				debugDraw.Frustum(shown.GetProjection(settings.CameraAspectRatio) * cameraView, settings.CameraColor, depth);
			}
		}

		const GizmoScene gizmoScene(scene, settings, view);
		GizmoDrawContext draw { debugDraw, registry, scene.GetAssetManager(), settings, view, gizmoScene, {} };
		if (settings.Joints)
		{
			// Every active joint: its function draws a marker, or its whole shape where IsDetailed says so.
			DrawAllGizmos(draw, ComponentGizmoGroup::Joint, [](entt::entity) { return true; });
		}

		if (!settings.Colliders)
			return;
		// The modules' collider components (physics' colliders and character controller, a rigid body's moved center of mass),
		// drawn type by type in registration order.
		if (settings.AllColliders)
		{
			DrawAllGizmos(draw, ComponentGizmoGroup::Collider, [](entt::entity) { return true; });
			return;
		}

		// The listed entities' colliders, from whichever side is smaller: a large selection in a scene with few colliders
		// costs the colliders, a small selection in a scene with many costs the selection.
		const std::span<const Entity> listed = settings.ColliderEntities;
		size_t colliders = 0;
		for (const ComponentInfo* info : ComponentRegistry::GetAll())
		{
			if (!info->Gizmo || info->GizmoGroup != ComponentGizmoGroup::Collider)
				continue;
			const entt::sparse_set* storage = registry.storage(info->TypeId);
			colliders += storage ? storage->size() : 0;
		}
		if (colliders < listed.size())
		{
			DrawAllGizmos(draw, ComponentGizmoGroup::Collider, [&](entt::entity entity) { return IsListed(listed, scene, entity); });
			return;
		}
		for (const Entity& entity : listed)
		{
			if (entity.GetScene() == &scene && entity.IsValid())
				DrawEntityGizmos(draw, entity.GetHandle(), ComponentGizmoGroup::Collider);
		}
	}

}
