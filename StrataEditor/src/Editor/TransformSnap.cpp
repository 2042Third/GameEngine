#include "Editor/TransformSnap.h"

#include "Editor/BoxResize.h"
#include "Editor/EditorPlacement.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Math/AABB.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		struct SnapTargetNames
		{
			SnapTarget Target;
			const char* Name;
			const char* Label;
			const char* Readout;
		};

		constexpr SnapTargetNames c_SnapTargetNames[] = {
			{ SnapTarget::Increment, "Increment", "Increment", "increment" },
			{ SnapTarget::Grid, "Grid", "Grid (absolute)", "grid" },
			{ SnapTarget::Vertex, "Vertex", "Vertex", "vertex" },
			{ SnapTarget::Edge, "Edge", "Edge", "edge" },
			{ SnapTarget::EdgeCenter, "EdgeCenter", "Edge Center", "edge center" },
			{ SnapTarget::Surface, "Surface", "Surface", "surface" },
			{ SnapTarget::Cursor, "Cursor", "3D Cursor", "cursor" } };

		constexpr std::pair<SnapBase, const char*> c_SnapBaseNames[] = {
			{ SnapBase::Closest, "Closest" },
			{ SnapBase::Center, "Center" },
			{ SnapBase::Median, "Median" },
			{ SnapBase::Active, "Active" } };

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		const SnapTargetNames& FindNames(SnapTarget target)
		{
			for (const SnapTargetNames& names : c_SnapTargetNames)
			{
				if (names.Target == target)
					return names;
			}
			return c_SnapTargetNames[0];
		}

		// Where a world point shows in a view (pixels from its top left), nothing behind the camera.
		std::optional<glm::vec2> ProjectToView(const SceneQueryView& view, const glm::vec3& point)
		{
			const glm::vec4 clip = view.Camera->Projection * view.Camera->View * glm::vec4(point, 1.0f);
			if (!(clip.w > 1e-6f))
				return std::nullopt;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return glm::vec2((ndc.x * 0.5f + 0.5f) * view.ViewportSize.x, (0.5f - ndc.y * 0.5f) * view.ViewportSize.y);
		}

		// The rotation that turns `from` onto `to` (both of unit length) the shortest way; half a turn about any axis square to
		// them when they point apart.
		glm::quat RotationBetween(const glm::vec3& from, const glm::vec3& to)
		{
			const float cosine = glm::dot(from, to);
			if (cosine > 1.0f - 1e-6f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			if (cosine < -1.0f + 1e-6f)
			{
				glm::vec3 axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), from);
				if (glm::dot(axis, axis) < 1e-6f)
					axis = glm::cross(glm::vec3(0.0f, 0.0f, 1.0f), from);
				return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
			}
			const glm::vec3 axis = glm::cross(from, to);
			const float s = std::sqrt((1.0f + cosine) * 2.0f);
			return glm::normalize(glm::quat(s * 0.5f, axis.x / s, axis.y / s, axis.z / s));
		}

		glm::vec3 KeepConstrained(const glm::vec3& offset, const SnapConstraint& constraint)
		{
			if (constraint.Count == 0)
				return offset;
			glm::vec3 kept(0.0f);
			for (uint32_t index = 0; index < constraint.Count && index < 2; index++)
				kept += constraint.Axes[index] * glm::dot(offset, constraint.Axes[index]);
			return kept;
		}

	}

	const char* SnapTargetToString(SnapTarget target)
	{
		return FindNames(target).Name;
	}

	std::optional<SnapTarget> SnapTargetFromString(std::string_view text)
	{
		for (const SnapTargetNames& names : c_SnapTargetNames)
		{
			if (text == names.Name)
				return names.Target;
		}
		return std::nullopt;
	}

	const char* GetSnapTargetLabel(SnapTarget target)
	{
		return FindNames(target).Label;
	}

	const char* GetSnapTargetReadout(SnapTarget target)
	{
		return FindNames(target).Readout;
	}

	const char* SnapBaseToString(SnapBase base)
	{
		for (const auto& [value, name] : c_SnapBaseNames)
		{
			if (value == base)
				return name;
		}
		return "Closest";
	}

	std::optional<SnapBase> SnapBaseFromString(std::string_view text)
	{
		for (const auto& [value, name] : c_SnapBaseNames)
		{
			if (text == name)
				return value;
		}
		return std::nullopt;
	}

	void SnapTargets::Set(SnapTarget target, bool on)
	{
		if (!on)
		{
			m_Bits &= ~Bit(target);
			return;
		}
		// One step at a time: Increment and Grid exclude each other.
		if (target == SnapTarget::Increment)
			m_Bits &= ~Bit(SnapTarget::Grid);
		else if (target == SnapTarget::Grid)
			m_Bits &= ~Bit(SnapTarget::Increment);
		m_Bits |= Bit(target);
	}

	std::optional<SnapTarget> SnapTargets::GetStep() const
	{
		if (Has(SnapTarget::Increment))
			return SnapTarget::Increment;
		if (Has(SnapTarget::Grid))
			return SnapTarget::Grid;
		return std::nullopt;
	}

	uint32_t SnapTargets::GetFeatureKinds() const
	{
		uint32_t kinds = 0;
		if (Has(SnapTarget::Vertex))
			kinds |= SceneFeatureMask::Vertex;
		if (Has(SnapTarget::Edge))
			kinds |= SceneFeatureMask::Edge;
		if (Has(SnapTarget::EdgeCenter))
			kinds |= SceneFeatureMask::EdgeCenter;
		return kinds;
	}

	namespace TransformSnap
	{

		std::optional<SnapHit> FindTarget(Scene& scene, const SnapRequest& request, const SceneQueryExclude& exclude)
		{
			ST_PROFILE_FUNCTION();
			const SnapTargets& targets = request.Targets;
			if (!targets.HasElements() || !request.View.Camera || !(request.View.ViewportSize.x > 0.0f) || !(request.View.ViewportSize.y > 0.0f))
				return std::nullopt;
			const SceneQueryFilter filter { request.Visibility, exclude };

			// Point targets (a vertex, an edge center, the cursor) before an edge, then the nearest on the screen.
			std::optional<SnapHit> point;
			float pointDistance = std::numeric_limits<float>::max();
			std::optional<SnapHit> edge;
			if (const uint32_t kinds = targets.GetFeatureKinds(); kinds != 0)
			{
				if (const std::optional<SceneFeature> feature = SceneQuery::FindNearestFeature(scene, request.View, request.Point, request.RadiusPixels,
					kinds, filter, request.Occlusion))
				{
					SnapHit hit;
					hit.Point = feature->Point;
					hit.EdgeStart = feature->EdgeStart;
					hit.EdgeEnd = feature->EdgeEnd;
					hit.HitEntity = feature->FeatureEntity;
					switch (feature->Kind)
					{
						case SceneFeatureKind::Vertex:     hit.Target = SnapTarget::Vertex; break;
						case SceneFeatureKind::Edge:       hit.Target = SnapTarget::Edge; break;
						case SceneFeatureKind::EdgeCenter: hit.Target = SnapTarget::EdgeCenter; break;
					}
					if (hit.Target == SnapTarget::Edge)
					{
						edge = hit;
					}
					else
					{
						point = hit;
						pointDistance = feature->PixelDistance;
					}
				}
			}
			if (targets.Has(SnapTarget::Cursor) && request.Cursor)
			{
				if (const std::optional<glm::vec2> screen = ProjectToView(request.View, *request.Cursor))
				{
					const float distance = glm::length(*screen - request.Point);
					if (distance <= request.RadiusPixels && distance < pointDistance)
					{
						SnapHit hit;
						hit.Target = SnapTarget::Cursor;
						hit.Point = *request.Cursor;
						point = hit;
						pointDistance = distance;
					}
				}
			}
			if (point)
				return point;
			if (edge)
				return edge;

			if (targets.Has(SnapTarget::Surface))
			{
				const glm::vec2 ndc(request.Point.x / request.View.ViewportSize.x * 2.0f - 1.0f, 1.0f - request.Point.y / request.View.ViewportSize.y * 2.0f);
				const Ray ray = EditorPlacement::MakeViewRay(*request.View.Camera, ndc);
				if (const std::optional<SceneRayHit> hit = SceneQuery::CastNearest(scene, ray, std::numeric_limits<float>::max(), filter))
				{
					SnapHit surface;
					surface.Target = SnapTarget::Surface;
					surface.Point = hit->Point;
					surface.Normal = hit->Normal;
					surface.HitEntity = hit->HitEntity;
					return surface;
				}
			}
			return std::nullopt;
		}

	}

	SnapSources SnapSources::Measure(const Scene& scene, std::span<const Entity> moved, UUID primary, std::span<const glm::mat4> startWorlds,
		size_t maxVertices)
	{
		ST_PROFILE_FUNCTION();
		SnapSources sources;
		AssetManagerBase* assets = scene.GetAssetManager();
		size_t vertices = 0;
		AABB box;
		glm::vec3 sum(0.0f);
		std::vector<Entity> pending;
		for (size_t index = 0; index < moved.size(); index++)
		{
			const Entity root = moved[index];
			if (!root || root.GetScene() != &scene)
				continue;
			const uint32_t owner = static_cast<uint32_t>(sources.m_Origins.size());
			const glm::mat4 nowWorld = scene.GetWorldTransform(root);
			// What takes the subtree from where it is back to where the move started (its descendants follow it).
			glm::mat4 back(1.0f);
			if (index < startWorlds.size() && startWorlds[index] != nowWorld && std::abs(glm::determinant(nowWorld)) > Scene::c_MinInvertibleDeterminant)
				back = startWorlds[index] * glm::inverse(nowWorld);
			const glm::mat4 rootWorld = back * nowWorld;
			const glm::vec3 origin(rootWorld[3]);
			sources.m_Origins.push_back(origin);
			sum += origin;
			if (root.GetUUID() == primary)
			{
				sources.m_Active = origin;
				const glm::vec3 up(rootWorld[1]);
				const float length = glm::length(up);
				if (length > 1e-8f && std::isfinite(length))
					sources.m_Up = up / length;
			}

			pending.assign(1, root);
			while (!pending.empty())
			{
				const Entity entity = pending.back();
				pending.pop_back();
				if (!sources.m_Moved.insert(entity.GetHandle()).second)
					continue;
				for (const Entity child : entity.GetChildren())
					pending.push_back(child);

				const glm::mat4 world = entity == root ? rootWorld : back * scene.GetWorldTransform(entity);
				auto add = [&](const glm::vec3& local)
				{
					const glm::vec3 point(world * glm::vec4(local, 1.0f));
					if (!IsFinite(point))
						return;
					sources.m_Points.push_back({ point, owner });
					box.Expand(point);
				};
				const AABB bounds = BoxResize::GetLocalBounds(scene, entity);
				if (bounds.IsValid())
				{
					for (uint32_t corner = 0; corner < 8; corner++)
					{
						add(glm::vec3(corner & 1 ? bounds.Max.x : bounds.Min.x, corner & 2 ? bounds.Max.y : bounds.Min.y,
							corner & 4 ? bounds.Max.z : bounds.Min.z));
					}
				}
				else if (entity == root)
				{
					// Nothing to measure: the entity lands by its origin.
					add(glm::vec3(0.0f));
				}
				// The loaded mesh's own vertices, within the budget (a mesh still loading is measured by its bounds).
				const MeshRendererComponent* renderer = entity.TryGetComponent<MeshRendererComponent>();
				if (!renderer || !renderer->Mesh.IsValid() || !assets)
					continue;
				const Ref<Mesh> mesh = assets->GetAsset<Mesh>(renderer->Mesh);
				if (!mesh || vertices + mesh->GetPositions().size() > maxVertices)
					continue;
				vertices += mesh->GetPositions().size();
				for (const glm::vec3& position : mesh->GetPositions())
					add(position);
			}
		}
		if (!sources.m_Origins.empty())
			sources.m_Median = sum / static_cast<float>(sources.m_Origins.size());
		if (box.IsValid())
			sources.m_BoxCenter = box.GetCenter();
		return sources;
	}

	SnapMove SnapSources::Resolve(const SnapHit& hit, const glm::vec3& freeOffset, const SnapConstraint& constraint, SnapBase base, bool align,
		const glm::vec3& center, const glm::vec3& moveBase, bool individualOrigins) const
	{
		SnapMove move;
		const bool surface = hit.Target == SnapTarget::Surface;
		glm::vec3 normal = hit.Normal;
		const float normalLength = glm::length(normal);
		normal = normalLength > 1e-6f && std::isfinite(normalLength) ? normal / normalLength : glm::vec3(0.0f, 1.0f, 0.0f);
		if (align && surface)
			move.Rotation = RotationBetween(m_Up, normal);
		const glm::mat3 rotation = glm::mat3_cast(move.Rotation);
		// Where a point of the selection is once the move's rotation turned it (around the center, or its entity's origin).
		auto turned = [&](const SourcePoint& source)
		{
			const glm::vec3 around = individualOrigins && source.Owner < m_Origins.size() ? m_Origins[source.Owner] : center;
			return around + rotation * (source.Point - around);
		};
		// A base point once turned: around the center; with individual origins every entity turns around its own origin, which
		// stays where it is, so the origins and their mean (Median, Active, and Center, the move base) are not turned at all.
		auto turnedPoint = [&](const glm::vec3& point) { return individualOrigins ? point : center + rotation * (point - center); };

		glm::vec3 offset(0.0f);
		if (base == SnapBase::Closest && surface && !m_Points.empty())
		{
			// Resting on the surface: the box's center over the target, its lowest point along the normal on the surface. The box
			// is the turned points' (where the parts are once turned).
			AABB turnedBox;
			for (const SourcePoint& source : m_Points)
				turnedBox.Expand(turned(source));
			const glm::vec3 boxCenter = turnedBox.GetCenter();
			float lift = std::numeric_limits<float>::lowest();
			for (const SourcePoint& source : m_Points)
				lift = std::max(lift, glm::dot(boxCenter - turned(source), normal));
			offset = hit.Point - boxCenter + normal * lift;
			move.Source = m_BoxCenter;
		}
		else if (base == SnapBase::Closest && !m_Points.empty())
		{
			// The selection's point nearest the target where the mouse took it.
			float best = std::numeric_limits<float>::max();
			const SourcePoint* nearest = &m_Points.front();
			for (const SourcePoint& source : m_Points)
			{
				const glm::vec3 delta = turned(source) + freeOffset - hit.Point;
				const float distance = glm::dot(delta, delta);
				if (distance < best)
				{
					best = distance;
					nearest = &source;
				}
			}
			offset = hit.Point - turned(*nearest);
			move.Source = nearest->Point;
		}
		else
		{
			glm::vec3 point = moveBase;
			if (base == SnapBase::Median)
				point = m_Median;
			else if (base == SnapBase::Active)
				point = m_Active;
			offset = hit.Point - turnedPoint(point);
			move.Source = point;
		}
		move.Translation = KeepConstrained(offset, constraint);
		return move;
	}

}
