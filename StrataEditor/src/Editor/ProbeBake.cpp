#include "Editor/ProbeBake.h"

#include <Strata/Core/Assert.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <system_error>
#include <unordered_map>

namespace Strata::ProbeBake
{

	namespace
	{

		struct FaceBasis
		{
			glm::vec3 Forward;
			glm::vec3 Up;
		};

		// +X, -X, +Y, -Y, +Z, -Z, each looking along its axis; the vertical faces keep -Z and +Z up.
		constexpr FaceBasis c_Faces[6] = {
			{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
			{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
			{ { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
			{ { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
			{ { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f } },
			{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } }
		};

		uint32_t SelectFace(const glm::vec3& direction)
		{
			const glm::vec3 magnitude = glm::abs(direction);
			if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z)
				return direction.x >= 0.0f ? 0u : 1u;
			if (magnitude.y >= magnitude.z)
				return direction.y >= 0.0f ? 2u : 3u;
			return direction.z >= 0.0f ? 4u : 5u;
		}

		// A face's RGB at a continuous pixel position (texel centers at +0.5), bilinear, clamped to the face.
		glm::vec3 SampleFace(const std::vector<float>& face, float x, float y)
		{
			const float maximum = static_cast<float>(c_FaceSize - 1);
			const float sx = std::clamp(x - 0.5f, 0.0f, maximum);
			const float sy = std::clamp(y - 0.5f, 0.0f, maximum);
			const uint32_t x0 = static_cast<uint32_t>(sx);
			const uint32_t y0 = static_cast<uint32_t>(sy);
			const uint32_t x1 = std::min(x0 + 1, c_FaceSize - 1);
			const uint32_t y1 = std::min(y0 + 1, c_FaceSize - 1);
			const float fx = sx - static_cast<float>(x0);
			const float fy = sy - static_cast<float>(y0);
			auto texel = [&](uint32_t tx, uint32_t ty)
			{
				const size_t index = (static_cast<size_t>(ty) * c_FaceSize + tx) * 3;
				return glm::vec3(face[index], face[index + 1], face[index + 2]);
			};
			const glm::vec3 top = glm::mix(texel(x0, y0), texel(x1, y0), fx);
			const glm::vec3 bottom = glm::mix(texel(x0, y1), texel(x1, y1), fx);
			return glm::mix(top, bottom, fy);
		}

	}

	SceneCamera GetFaceCamera(const glm::vec3& position, uint32_t face)
	{
		ST_CORE_ASSERT(face < 6, "Cube face {} out of range", face);
		SceneCamera camera;
		camera.View = glm::lookAt(position, position + c_Faces[face].Forward, c_Faces[face].Up);
		camera.Projection = Math::PerspectiveReverseZ(glm::half_pi<float>(), 1.0f, c_Near, c_Far);
		camera.Position = position;
		camera.Near = c_Near;
		camera.Far = c_Far;
		camera.VerticalFOV = glm::half_pi<float>();
		return camera;
	}

	std::vector<float> AssembleEquirect(const std::array<std::vector<float>, 6>& faces, float scale)
	{
		// One expression: in Dist the assertion is compiled out, and a loop around it would leave its variable unused.
		ST_CORE_ASSERT(std::all_of(faces.begin(), faces.end(), [](const std::vector<float>& face) { return face.size() == static_cast<size_t>(c_FaceSize) * c_FaceSize * 3; }),
			"A face does not hold {} values", static_cast<size_t>(c_FaceSize) * c_FaceSize * 3);
		std::vector<float> image(static_cast<size_t>(c_CaptureWidth) * c_CaptureHeight * 3);
		const float size = static_cast<float>(c_FaceSize);
		for (uint32_t y = 0; y < c_CaptureHeight; y++)
		{
			// Include/IBL.slang's mapping: u = atan(z, x) / 2 pi + 0.5 around +Y from -X, v from +Y (row 0) down to -Y.
			const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(c_CaptureHeight) * glm::pi<float>();
			for (uint32_t x = 0; x < c_CaptureWidth; x++)
			{
				const float phi = ((static_cast<float>(x) + 0.5f) / static_cast<float>(c_CaptureWidth) - 0.5f) * glm::two_pi<float>();
				const glm::vec3 direction(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
				const uint32_t face = SelectFace(direction);
				// Where the face's view sees the direction: its right and up over its depth, the view's 90 degrees making them NDC.
				const glm::vec3 forward = c_Faces[face].Forward;
				const glm::vec3 right = glm::normalize(glm::cross(forward, c_Faces[face].Up));
				const glm::vec3 up = glm::cross(right, forward);
				const float depth = glm::dot(direction, forward);
				const float ndcX = glm::dot(direction, right) / depth;
				const float ndcY = glm::dot(direction, up) / depth;
				// The framebuffer's origin is its top-left corner, NDC +Y up.
				const glm::vec3 color = SampleFace(faces[face], (ndcX * 0.5f + 0.5f) * size, (0.5f - ndcY * 0.5f) * size) * scale;
				const size_t index = (static_cast<size_t>(y) * c_CaptureWidth + x) * 3;
				image[index] = color.r;
				image[index + 1] = color.g;
				image[index + 2] = color.b;
			}
		}
		return image;
	}

	float ChoosePreExposure(Scene& scene)
	{
		float brightest = 0.0f;
		for (auto [entity, light, world] : scene.GetRegistry().view<DirectionalLightComponent, WorldTransformComponent>().each())
		{
			if (!world.ActiveInHierarchy)
				continue;
			const float illuminance = light.Intensity * std::max({ light.Color.r, light.Color.g, light.Color.b });
			if (std::isfinite(illuminance))
				brightest = std::max(brightest, illuminance);
		}
		// A power of two keeps the scaling exact; at most 2^-30 (a billion lux is no sun).
		const float stops = std::min(std::floor(std::log2(std::max(brightest, 1.0f))), 30.0f);
		return std::exp2(-stops);
	}

	std::vector<float> SummarizeLuminance(const std::vector<float>& image)
	{
		std::vector<float> summary(static_cast<size_t>(c_SummaryWidth) * c_SummaryHeight, 0.0f);
		if (image.size() != static_cast<size_t>(c_CaptureWidth) * c_CaptureHeight * 3)
			return summary;
		constexpr uint32_t blockWidth = c_CaptureWidth / c_SummaryWidth;
		constexpr uint32_t blockHeight = c_CaptureHeight / c_SummaryHeight;
		constexpr float texels = static_cast<float>(blockWidth * blockHeight);
		for (uint32_t y = 0; y < c_CaptureHeight; y++)
		{
			for (uint32_t x = 0; x < c_CaptureWidth; x++)
			{
				const float* rgb = image.data() + (static_cast<size_t>(y) * c_CaptureWidth + x) * 3;
				// Rec. 709 luminance; a texel that is not finite (it never should be) counts as black.
				const float luminance = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
				if (std::isfinite(luminance))
					summary[static_cast<size_t>(y / blockHeight) * c_SummaryWidth + x / blockWidth] += luminance / texels;
			}
		}
		return summary;
	}

	float CompareCaptures(const std::vector<float>& previous, const std::vector<float>& next)
	{
		const size_t size = static_cast<size_t>(c_SummaryWidth) * c_SummaryHeight;
		if (previous.size() != size || next.size() != size)
			return 1.0f;
		// The solid angle of an equirectangular row goes with the cosine of its latitude: the poles' rows cover little.
		std::array<double, c_SummaryHeight> weights;
		double weightSum = 0.0;
		double mean = 0.0;
		for (uint32_t row = 0; row < c_SummaryHeight; row++)
		{
			const double latitude = (0.5 - (row + 0.5) / c_SummaryHeight) * glm::pi<double>();
			weights[row] = std::cos(latitude);
			for (uint32_t column = 0; column < c_SummaryWidth; column++)
			{
				const size_t index = static_cast<size_t>(row) * c_SummaryWidth + column;
				mean += weights[row] * std::max(static_cast<double>(next[index]), static_cast<double>(previous[index]));
				weightSum += weights[row];
			}
		}
		mean /= weightSum;
		if (!(mean > 0.0))
			return 0.0f; // Two black pictures
		const double dim = c_DimBlockShare * mean;
		double change = 0.0;
		for (uint32_t row = 0; row < c_SummaryHeight; row++)
		{
			for (uint32_t column = 0; column < c_SummaryWidth; column++)
			{
				const size_t index = static_cast<size_t>(row) * c_SummaryWidth + column;
				const double before = previous[index];
				const double after = next[index];
				change += weights[row] * std::abs(after - before) / std::max({ before, after, dim });
			}
		}
		return static_cast<float>(change / weightSum);
	}

	SettleState JudgeSettling(std::span<const float> changes, uint32_t bakes)
	{
		if (bakes >= 2 && !changes.empty() && changes.back() < c_SettledChange)
			return SettleState::Settled;
		return bakes >= c_MaxSettleBakes ? SettleState::GaveUp : SettleState::Continue;
	}

	Ref<Texture> CreateMemoryCapture(const std::vector<float>& image, std::string* outError)
	{
		const size_t texels = static_cast<size_t>(c_CaptureWidth) * c_CaptureHeight;
		if (image.size() != texels * 3)
		{
			if (outError)
				*outError = fmt::format("the image holds {} values, not the {} of a {} x {} capture", image.size(), texels * 3, c_CaptureWidth, c_CaptureHeight);
			return nullptr;
		}
		// Every level down to 1 x 1, each the mean of four texels of the one above (the conversion reads a coarser level than the
		// first at the lower qualities, as it does of an imported capture's).
		std::vector<TextureMip> levels;
		std::vector<float> rgba(texels * 4);
		for (size_t texel = 0; texel < texels; texel++)
		{
			for (size_t channel = 0; channel < 3; channel++)
				rgba[texel * 4 + channel] = image[texel * 3 + channel];
			rgba[texel * 4 + 3] = 1.0f;
		}
		uint32_t width = c_CaptureWidth;
		uint32_t height = c_CaptureHeight;
		while (true)
		{
			TextureMip level;
			level.Width = width;
			level.Height = height;
			level.Data.resize(static_cast<size_t>(width) * height * 4 * sizeof(uint16_t));
			for (size_t value = 0; value < static_cast<size_t>(width) * height * 4; value++)
			{
				const uint16_t half = glm::packHalf1x16(rgba[value]);
				std::memcpy(level.Data.data() + value * sizeof(uint16_t), &half, sizeof(half));
			}
			levels.push_back(std::move(level));
			if (width == 1 && height == 1)
				break;
			const uint32_t nextWidth = std::max(width / 2, 1u);
			const uint32_t nextHeight = std::max(height / 2, 1u);
			std::vector<float> next(static_cast<size_t>(nextWidth) * nextHeight * 4, 0.0f);
			for (uint32_t y = 0; y < nextHeight; y++)
			{
				for (uint32_t x = 0; x < nextWidth; x++)
				{
					for (uint32_t channel = 0; channel < 4; channel++)
					{
						float sum = 0.0f;
						for (uint32_t dy = 0; dy < 2; dy++)
						{
							for (uint32_t dx = 0; dx < 2; dx++)
							{
								const uint32_t sx = std::min(x * 2 + dx, width - 1);
								const uint32_t sy = std::min(y * 2 + dy, height - 1);
								sum += rgba[(static_cast<size_t>(sy) * width + sx) * 4 + channel];
							}
						}
						next[(static_cast<size_t>(y) * nextWidth + x) * 4 + channel] = 0.25f * sum;
					}
				}
			}
			rgba = std::move(next);
			width = nextWidth;
			height = nextHeight;
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Filter = TextureFilter::Linear;
		specification.Wrap = TextureWrap::Clamp;
		specification.DebugName = "ProbeBake.MemoryCapture";
		return Texture::Create(specification, std::move(levels), outError);
	}

	Ref<Texture> CreateBlackCapture()
	{
		constexpr uint32_t c_Width = 4;
		constexpr uint32_t c_Height = 2;
		TextureMip level;
		level.Width = c_Width;
		level.Height = c_Height;
		level.Data.assign(static_cast<size_t>(c_Width) * c_Height * 4 * sizeof(uint16_t), 0);
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Filter = TextureFilter::Linear;
		specification.Wrap = TextureWrap::Clamp;
		specification.DebugName = "ProbeBake.BlackCapture";
		std::vector<TextureMip> levels;
		levels.push_back(std::move(level));
		Ref<Texture> texture = Texture::Create(specification, std::move(levels));
		ST_CORE_VERIFY(texture, "A black capture of {} x {} could not be made", c_Width, c_Height);
		return texture;
	}

	namespace
	{

		// The probes being baked (RunningBake), main thread.
		std::unordered_map<UUID, BakeProgress> s_RunningBakes;

	}

	std::optional<BakeProgress> FindRunningBake(const UUID& probe)
	{
		const auto it = s_RunningBakes.find(probe);
		if (it == s_RunningBakes.end())
			return std::nullopt;
		return it->second;
	}

	RunningBake::RunningBake(std::vector<UUID> probes, uint32_t maxBakes)
		: m_Probes(std::move(probes))
	{
		for (const UUID& probe : m_Probes)
			s_RunningBakes[probe] = BakeProgress { 1, maxBakes };
	}

	RunningBake::~RunningBake()
	{
		for (const UUID& probe : m_Probes)
			s_RunningBakes.erase(probe);
	}

	void RunningBake::SetBake(uint32_t bake)
	{
		for (const UUID& probe : m_Probes)
		{
			const auto it = s_RunningBakes.find(probe);
			if (it != s_RunningBakes.end())
				it->second.Bake = bake;
		}
	}

	JobHandle RemoveStaging(const std::filesystem::path& directory, const JobHandle& writer, const JobHandle& reader)
	{
		return JobSystem::SubmitIO([directory, writer, reader]()
		{
			// A job no thread has started yet runs here (JobSystem::Wait), so waiting on an I/O thread cannot deadlock.
			JobSystem::Wait(writer);
			JobSystem::Wait(reader);
			std::error_code error;
			std::filesystem::remove_all(directory, error); // A leftover staging folder holds nothing the project uses
		});
	}

}
