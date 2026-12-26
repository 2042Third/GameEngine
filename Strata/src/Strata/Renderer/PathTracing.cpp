#include "stpch.h"
#include "Strata/Renderer/PathTracing.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata::PathTracing
{

	std::string DescribeMissing(const std::array<uint32_t, static_cast<size_t>(PathTracingGap::Count)>& missing)
	{
		std::string text;
		for (const GapName& gap : c_Gaps)
		{
			const uint32_t count = missing[static_cast<size_t>(gap.Gap)];
			if (count == 0)
				continue;
			if (!text.empty())
				text += ", ";
			if (gap.Plural)
				text += fmt::format("{} {}", count, count == 1 ? gap.Name : gap.Plural);
			else
				text += gap.Name;
		}
		return text;
	}

	bool Progress::Follow(const Inputs& inputs, bool changed)
	{
		if (m_Started && !changed && m_Inputs == inputs)
			return false;
		// The first picture of a view is a start, not a restart.
		if (m_Started)
			m_Restarts++;
		m_Started = true;
		m_Inputs = inputs;
		m_Samples = 0;
		return true;
	}

	uint32_t Progress::Take(uint32_t count)
	{
		const uint32_t first = m_Samples;
		m_Samples += count;
		return first;
	}

	uint32_t Budget::Choose(float milliseconds, uint32_t remaining) const
	{
		if (remaining == 0)
			return 0;
		uint32_t samples = 1;
		if (milliseconds > 0.0f && m_SampleMilliseconds > 0.0f)
		{
			const float fitting = std::floor(milliseconds / m_SampleMilliseconds);
			samples = static_cast<uint32_t>(std::clamp(fitting, 1.0f, static_cast<float>(c_MaxSamplesPerFrame)));
			samples = std::min(samples, std::max(m_LatestSamples * 2, 1u));
		}
		return std::min(samples, remaining);
	}

	void Budget::Record(uint64_t record, uint32_t samples)
	{
		m_LatestSamples = samples;
		if (samples == 0)
			return;
		m_Frames[m_NextFrame] = { record, samples };
		m_NextFrame = (m_NextFrame + 1) % m_Frames.size();
	}

	void Budget::Measure(uint64_t record, float milliseconds)
	{
		if (!std::isfinite(milliseconds) || milliseconds <= 0.0f)
			return;
		for (Frame& frame : m_Frames)
		{
			if (frame.Samples == 0 || frame.Record != record)
				continue;
			m_SampleMilliseconds = milliseconds / static_cast<float>(frame.Samples);
			frame.Samples = 0;
			return;
		}
	}

}
