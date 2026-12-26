#pragma once

#include "Editor/PlanarReflectionFit.h"
#include "Editor/ViewportRenderer.h"

#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;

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
			std::optional<PlanarReflectionReport> Report; // Null: the view does not look at mirrors (a debug view of values)
			RendererQualitySettings Quality;
			uint32_t Drawn = 0;                      // Planes the view draws
			std::optional<float> FrameMilliseconds; // ViewportRenderer::GetFrameMilliseconds
		};

		// "Drawn at 1920 x 1080: 0.8 ms of the frame's 6.4 on the GPU", "Not drawn: the camera is behind it...".
		std::string DescribeState(const View& view, float maxDistance);
		// Why its cost is worth a look and what lowers it; empty where it is not.
		std::string DescribeCost(const View& view, float resolution);

		// The view the person looks at: the active view of the Scene view, else the Game view. Null where neither draws the active
		// scene (no GPU, both closed).
		const ViewportRenderer* FindShownRenderer(const EditorContext& context);
		View Look(const ViewportRenderer& renderer, Entity entity);

	}

	// One plane's status for the Inspector, looked at anew a few times a second: its numbers would flicker, and the rays that look at
	// its surface take their time in a dense mesh. Main thread.
	class PlanarReflectionWatch
	{
	public:
		static constexpr double c_RefreshSeconds = 0.25;
		// How fast the times shown follow the measured ones: the share of a new one, per refresh.
		static constexpr float c_CostResponse = 0.35f;

		struct Status
		{
			std::string State; // Empty where nothing draws the scene
			std::string Cost;
			std::string Surface;
			PlanarReflectionFit::SurfaceReport SurfaceReport;
			bool QualityOff = false; // The graphics quality draws no planes
		};
		// `now`: seconds of any steady clock.
		const Status& Update(EditorContext& context, Entity entity, double now);
	private:
		UUID m_Entity = UUID::Null();
		double m_Next = -std::numeric_limits<double>::infinity();
		uint64_t m_EditVersion = 0;
		std::optional<float> m_Milliseconds;
		std::optional<float> m_FrameMilliseconds;
		Status m_Status;
	};

}
