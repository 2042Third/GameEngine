#pragma once

#include "Editor/PlanarReflectionFit.h"
#include "Editor/SceneQuery.h"
#include "Editor/ViewportRenderer.h"

#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;
	class Scene;

	// What the Inspector says of a Planar Reflection: whether the view draws it and why not, what it costs, and what keeps the
	// surface under it from showing it.
	namespace PlanarReflectionStatus
	{

		// A mirror that takes this much of the GPU's time, and this share of the frame, is worth a hint. The share leaves an idle GPU out,
		// whose low clocks stretch the whole frame alike.
		constexpr float c_CostlyMilliseconds = 1.5f;
		constexpr float c_CostlyShare = 0.15f;

		struct View
		{
			bool Shows = true;                            // The view looks at mirrors (not a debug view of values)
			std::optional<PlanarReflectionReport> Report; // Null: it has not drawn a frame with this one yet
			RendererQualitySettings Quality;
			std::optional<float> FrameMilliseconds;       // ViewportRenderer::GetFrameMilliseconds
		};

		// "Drawn at 1920 x 1080: 0.8 ms of the frame's 6.4 on the GPU", "Not drawn: the camera is behind it...".
		std::string DescribeState(const View& view, float maxDistance);
		// Why its cost is worth a look and what lowers it; empty where it is not.
		std::string DescribeCost(const View& view, float resolution);

		// The Planar Reflection that shows the room in a mirror's plate: that of its children (lighting.addMirror, addPlanarReflection
		// with a surface). Null for an entity that draws no mesh or has none.
		Entity FindOfSurface(Entity surface);
		// What to say after another one was added to a scene that has more of them than a view draws at once in this quality; empty
		// while each can be drawn.
		std::string DescribeTooMany(const Scene& scene, const RendererQualitySettings& quality);

		// The view the person looks at: the active view of the Scene view, else the Game view. Null where neither draws the active
		// scene (no GPU, both closed).
		const ViewportRenderer* FindShownRenderer(const EditorContext& context);
		View Look(const ViewportRenderer& renderer, Entity entity);

	}

	// One plane's status for the Inspector, looked at anew a few times a second: its numbers would flicker. The surface, whose looking
	// at takes time in a dense mesh, is judged again only when something it depends on changed. Main thread.
	class PlanarReflectionWatch
	{
	public:
		static constexpr double c_RefreshSeconds = 0.25;
		// How fast the times shown follow the measured ones: the share of a new one, per refresh.
		static constexpr float c_CostResponse = 0.35f;
		// The most of the main thread's time judging takes while things move all the time (a playing scene), and after the person's edits.
		static constexpr double c_JudgingShare = 0.02;
		static constexpr double c_EditJudgingShare = 0.1;

		struct Status
		{
			std::string State;   // Empty where nothing draws the scene
			std::string Cost;
			std::string Surface; // What keeps the surface from showing it
			std::string Hint;    // Without a problem: what is worth knowing (PlanarReflectionFit::DescribeEdge, DescribeFaint)
			PlanarReflectionFit::SurfaceReport SurfaceReport;
			bool OfferMirror = false; // The built-in Mirror material on the surface would show it (more)
			bool OfferQuality = false; // The graphics quality keeps it from being drawn
		};
		// `now`: seconds of any steady clock.
		const Status& Update(EditorContext& context, Entity entity, double now);
		// How often the surface was judged (for tests).
		uint64_t GetJudgedCount() const { return m_Judged; }
	private:
		// What the last judgement of the surface depended on.
		struct Judged
		{
			SceneQueryState Scene;
			glm::mat4 World = glm::mat4(1.0f);
			glm::vec2 Size = glm::vec2(0.0f);
			float Thickness = 0.0f;
			float MaxRoughness = 0.0f;

			bool operator==(const Judged&) const = default;
		};
		void Judge(Scene& scene, Entity entity, bool anew, bool edited, double now);
	private:
		std::weak_ptr<Scene> m_Scene; // An entity has the same id in the edited scene and in the running copy
		UUID m_Entity = UUID::Null();
		double m_Next = -std::numeric_limits<double>::infinity();
		uint64_t m_EditVersion = 0;
		std::optional<float> m_Milliseconds;
		std::optional<float> m_FrameMilliseconds;
		std::optional<Judged> m_JudgedState;
		double m_JudgedAt = 0.0;
		double m_JudgingSeconds = 0.0; // What the last judgement took
		uint64_t m_Judged = 0;
		Status m_Status;
	};

}
