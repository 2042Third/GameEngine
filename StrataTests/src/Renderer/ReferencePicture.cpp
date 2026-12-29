#include "Renderer/ReferencePicture.h"

#include "Renderer/PictureCanvas.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>

namespace Strata::Tests
{

	namespace
	{

		// The smallest ratio told apart from no light at all (as GetRatioStatistics).
		constexpr float c_MinRatio = 1e-4f;
		// The diffuse view's share of a dielectric's light: the rest (F0 0.04) is the specular's.
		constexpr float c_DiffuseShare = 0.96f;

		float Luminance(const glm::vec3& color)
		{
			return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
		}

		float BrightestChannel(const glm::vec3& color)
		{
			return std::max({ color.r, color.g, color.b });
		}

		// The smallest value `share` of the values do not exceed (sorts them).
		float Percentile(std::vector<float>& values, float share)
		{
			if (values.empty())
				return 0.0f;
			std::sort(values.begin(), values.end());
			return values[std::min(values.size() - 1, static_cast<size_t>(share * static_cast<float>(values.size() - 1) + 0.5f))];
		}

		std::optional<uint32_t> ParseCount(std::string_view text)
		{
			uint32_t value = 0;
			const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (error != std::errc() || end != text.data() + text.size() || value == 0)
				return std::nullopt;
			return value;
		}

	}

	PictureSurfaces FindPictureSurfaces(const TriangleTracer& tracer, const SceneCamera& camera, const glm::uvec2& size)
	{
		// How far a ray goes on behind a face it passes: the tracer's own offset off a surface.
		constexpr float c_PassOffset = 2e-4f;
		constexpr uint32_t c_MaxPassedFaces = 64;
		const size_t count = static_cast<size_t>(size.x) * size.y;
		PictureSurfaces surfaces;
		surfaces.Size = size;
		surfaces.Kinds.resize(count, PictureSurface::None);
		surfaces.Points.resize(count);
		surfaces.Albedos.resize(count, glm::vec3(0.0f));
		const glm::mat4 inverseViewProjection = glm::inverse(camera.Projection * glm::mat4(glm::mat3(camera.View)));
		ParallelFor(count, [&](size_t index)
		{
			const glm::vec2 pixel(static_cast<float>(index % size.x) + 0.5f, static_cast<float>(index / size.x) + 0.5f);
			const glm::vec2 ndc(pixel.x / static_cast<float>(size.x) * 2.0f - 1.0f, 1.0f - pixel.y / static_cast<float>(size.y) * 2.0f);
			const glm::vec4 onNearPlane = inverseViewProjection * glm::vec4(ndc, 1.0f, 1.0f);
			const glm::vec3 nearPoint = glm::vec3(onNearPlane) / onNearPlane.w; // Relative to the camera; reversed-Z: the near plane is 1
			const glm::vec3 direction = glm::normalize(nearPoint);
			float minimum = glm::length(nearPoint);
			for (uint32_t face = 0; face < c_MaxPassedFaces; face++)
			{
				const std::optional<TraceHit> hit = tracer.Intersect(camera.Position, direction, minimum);
				if (!hit)
					return;
				const bool reflects = Luminance(hit->Albedo) > 0.0f;
				const bool emits = Luminance(hit->Emission) > 0.0f;
				if (!hit->FrontFace && !reflects && !emits)
				{
					minimum = hit->Distance + c_PassOffset;
					continue;
				}
				surfaces.Kinds[index] = reflects ? PictureSurface::Diffuse : PictureSurface::Lamp;
				surfaces.Points[index] = { camera.Position + direction * hit->Distance, hit->Normal };
				surfaces.Albedos[index] = hit->Albedo;
				return;
			}
		});
		return surfaces;
	}

	std::vector<glm::vec3> AverageOnSurface(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, uint32_t radius)
	{
		constexpr float c_MinCosine = 0.97f;
		constexpr float c_MaxPlaneDistance = 0.01f;
		std::vector<glm::vec3> averaged = values;
		if (radius == 0)
			return averaged;
		const int width = static_cast<int>(surfaces.Size.x);
		const int height = static_cast<int>(surfaces.Size.y);
		const int reach = static_cast<int>(radius);
		ParallelFor(values.size(), [&](size_t index)
		{
			if (surfaces.Kinds[index] != PictureSurface::Diffuse)
				return;
			const TracePoint& center = surfaces.Points[index];
			const int x = static_cast<int>(index) % width;
			const int y = static_cast<int>(index) / width;
			glm::vec3 sum(0.0f);
			float count = 0.0f;
			for (int otherY = std::max(y - reach, 0); otherY <= std::min(y + reach, height - 1); otherY++)
			{
				for (int otherX = std::max(x - reach, 0); otherX <= std::min(x + reach, width - 1); otherX++)
				{
					const size_t other = static_cast<size_t>(otherY) * surfaces.Size.x + static_cast<size_t>(otherX);
					if (surfaces.Kinds[other] != PictureSurface::Diffuse)
						continue;
					const TracePoint& point = surfaces.Points[other];
					if (glm::dot(point.Normal, center.Normal) < c_MinCosine || std::abs(glm::dot(point.Point - center.Point, center.Normal)) > c_MaxPlaneDistance)
						continue;
					sum += values[other];
					count += 1.0f;
				}
			}
			averaged[index] = sum / count; // The pixel itself always counts
		});
		return averaged;
	}

	ReferencePicture TraceReferencePicture(const TriangleTracer& tracer, const PictureSurfaces& surfaces, uint32_t paths, uint32_t averageRadius, uint64_t seed)
	{
		const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
		const uint32_t half = std::max(paths / 2, 1u);
		std::vector<glm::vec3> halves[2];
		for (uint64_t index = 0; index < 2; index++)
		{
			std::vector<glm::vec3> values(surfaces.Kinds.size(), glm::vec3(0.0f));
			const uint64_t halfSeed = seed + index * c_SecondHalfSeed;
			ParallelFor(values.size(), [&](size_t pixel)
			{
				if (surfaces.Kinds[pixel] == PictureSurface::Diffuse)
					values[pixel] = tracer.Trace(surfaces.Points[pixel], TriangleTracer::c_EveryBounce, half, halfSeed + pixel);
			});
			halves[index] = AverageOnSurface(surfaces, values, averageRadius);
		}
		ReferencePicture picture;
		picture.Paths = 2 * half;
		picture.Values.resize(surfaces.Kinds.size(), glm::vec3(0.0f));
		std::vector<float> noise;
		for (size_t pixel = 0; pixel < picture.Values.size(); pixel++)
		{
			if (surfaces.Kinds[pixel] != PictureSurface::Diffuse)
				continue;
			picture.Values[pixel] = 0.5f * (halves[0][pixel] + halves[1][pixel]);
			const float first = Luminance(halves[0][pixel]);
			const float second = Luminance(halves[1][pixel]);
			// The halves differ by the root of two times one half's error, their mean is off by one half's over the root of two.
			if (first > 0.0f && second > 0.0f)
				noise.push_back(0.5f * std::abs(std::log2(first / second)));
		}
		picture.Noise = Percentile(noise, 0.5f);
		picture.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		return picture;
	}

	glm::u8vec3 GetLightColor(const glm::vec3& value, float white)
	{
		glm::u8vec3 color;
		for (int channel = 0; channel < 3; channel++)
		{
			const float share = value[channel] / white;
			const float linear = share > 0.0f ? std::min(share, 1.0f) : 0.0f; // 0 for what is no number, which fails the comparison
			const float encoded = linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
			color[channel] = static_cast<uint8_t>(encoded * 255.0f + 0.5f);
		}
		return color;
	}

	float ChooseWhite(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values)
	{
		constexpr float c_Share = 0.98f;
		std::vector<float> brightest;
		for (size_t pixel = 0; pixel < values.size(); pixel++)
		{
			if (surfaces.Kinds[pixel] == PictureSurface::Diffuse)
				brightest.push_back(BrightestChannel(values[pixel]));
		}
		const float value = Percentile(brightest, c_Share);
		if (!(value > 0.0f))
			return 1.0f;
		const float step = std::pow(10.0f, std::floor(std::log10(value)) - 1.0f);
		return std::ceil(value / step) * step;
	}

	float GetClippedShare(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, float white)
	{
		size_t diffuse = 0;
		size_t clipped = 0;
		for (size_t pixel = 0; pixel < values.size(); pixel++)
		{
			if (surfaces.Kinds[pixel] != PictureSurface::Diffuse)
				continue;
			diffuse++;
			clipped += BrightestChannel(values[pixel]) > white ? 1 : 0;
		}
		return diffuse > 0 ? static_cast<float>(clipped) / static_cast<float>(diffuse) : 0.0f;
	}

	glm::u8vec3 GetDifferenceColor(float ratio)
	{
		// From two stops too dark to two too bright, half the range apart; blue and red stay apart for every common color blindness.
		constexpr glm::vec3 c_Colors[] = { { 8.0f, 48.0f, 120.0f }, { 90.0f, 160.0f, 215.0f }, { 255.0f, 255.0f, 255.0f }, { 240.0f, 125.0f, 90.0f },
			{ 125.0f, 0.0f, 20.0f } };
		const float stops = std::log2(ratio > c_MinRatio ? ratio : c_MinRatio); // Not std::max, which lets what is no number through
		const float position = (std::clamp(stops / c_DifferenceStops, -1.0f, 1.0f) + 1.0f) * 2.0f;
		const int first = std::min(static_cast<int>(position), 3);
		return glm::u8vec3(glm::mix(c_Colors[first], c_Colors[first + 1], position - static_cast<float>(first)) + 0.5f);
	}

	DifferenceStatistics GetDifferenceStatistics(const std::vector<float>& ratios)
	{
		DifferenceStatistics statistics;
		statistics.Count = ratios.size();
		if (ratios.empty())
			return statistics;
		std::vector<float> sorted = ratios;
		statistics.MedianRatio = Percentile(sorted, 0.5f);
		std::vector<float> errors;
		size_t within = 0;
		for (const float ratio : ratios)
		{
			errors.push_back(std::abs(std::log2(std::max(ratio, c_MinRatio))));
			within += errors.back() <= std::log2(1.25f) ? 1 : 0;
		}
		statistics.MedianAbsLog2 = Percentile(errors, 0.5f);
		statistics.Within125 = static_cast<float>(within) / static_cast<float>(ratios.size());
		return statistics;
	}

	glm::u8vec3 GetMarkColor(PictureSurface kind, size_t pixel, uint32_t width)
	{
		const bool stripe = (pixel % width + pixel / width) % 10 < 4;
		if (kind == PictureSurface::Lamp)
			return stripe ? glm::u8vec3(214, 158, 46) : glm::u8vec3(120, 92, 36);
		if (kind == PictureSurface::None)
			return stripe ? glm::u8vec3(104, 106, 112) : glm::u8vec3(78, 80, 86);
		return stripe ? glm::u8vec3(170, 100, 200) : glm::u8vec3(124, 66, 150);
	}

	PictureDifference ComparePictures(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, const std::vector<glm::vec3>& references)
	{
		PictureDifference difference;
		difference.Pixels.resize(values.size());
		std::vector<float> ratios;
		for (size_t pixel = 0; pixel < values.size(); pixel++)
		{
			const PictureSurface kind = surfaces.Kinds[pixel];
			const float reference = Luminance(references[pixel]);
			if (kind != PictureSurface::Diffuse || !(reference > 0.0f))
			{
				difference.Pixels[pixel] = GetMarkColor(kind == PictureSurface::Diffuse ? PictureSurface::LeftOut : kind, pixel, surfaces.Size.x);
				continue;
			}
			const float ratio = Luminance(values[pixel]) / reference;
			ratios.push_back(ratio);
			difference.Pixels[pixel] = GetDifferenceColor(ratio);
		}
		difference.Statistics = GetDifferenceStatistics(ratios);
		return difference;
	}

	PictureView ReadPictureView(const MeasuredView& view, PictureSurfaces& surfaces)
	{
		REQUIRE(view.Image.Width == surfaces.Size.x);
		REQUIRE(view.Image.Height == surfaces.Size.y);
		REQUIRE(view.Positions.size() == surfaces.Kinds.size());
		PictureView picture;
		picture.Values.resize(surfaces.Kinds.size(), glm::vec3(0.0f));
		for (size_t pixel = 0; pixel < picture.Values.size(); pixel++)
		{
			if (surfaces.Kinds[pixel] != PictureSurface::Diffuse)
				continue;
			const TracePoint& point = surfaces.Points[pixel];
			const float distance = glm::distance(point.Point, view.Camera.Position);
			const std::optional<glm::vec3>& position = view.Positions[pixel];
			if (!position || glm::distance(*position, point.Point) > 0.03f + 0.02f * distance)
			{
				picture.Apart++;
				surfaces.Kinds[pixel] = PictureSurface::LeftOut;
				continue;
			}
			const uint32_t x = static_cast<uint32_t>(pixel % surfaces.Size.x);
			const uint32_t y = static_cast<uint32_t>(pixel / surfaces.Size.x);
			const glm::vec3 value = glm::vec3(ReadHalfTexel(view.Image, x, y)) / view.PreExposure;
			if (!std::isfinite(value.r) || !std::isfinite(value.g) || !std::isfinite(value.b))
			{
				picture.NonFinite++;
				surfaces.Kinds[pixel] = PictureSurface::LeftOut;
				continue;
			}
			picture.Values[pixel] = value;
		}
		return picture;
	}

	std::optional<ReferencePictureSettings> ParseReferencePictureSettings(std::string_view directory, std::string_view size, std::string_view paths,
		std::string_view level)
	{
		ReferencePictureSettings settings;
		settings.Directory = FileSystem::FromUTF8(std::string(directory));
		if (!size.empty())
		{
			const size_t separator = size.find('x');
			if (separator == std::string_view::npos)
				return std::nullopt;
			const std::optional<uint32_t> width = ParseCount(size.substr(0, separator));
			const std::optional<uint32_t> height = ParseCount(size.substr(separator + 1));
			if (!width || !height)
				return std::nullopt;
			settings.Size = glm::uvec2(*width, *height);
		}
		if (!paths.empty())
		{
			const std::optional<uint32_t> count = ParseCount(paths);
			if (!count)
				return std::nullopt;
			settings.Paths = *count;
		}
		if (!level.empty())
		{
			const std::optional<GlobalIlluminationLevel> asked = RendererQuality::GlobalIlluminationLevelFromString(level);
			if (!asked || *asked == GlobalIlluminationLevel::Off)
				return std::nullopt;
			settings.Level = *asked;
		}
		return settings;
	}

	ReferenceScene MakeReferenceScene(const std::string& name, const glm::uvec2& size, uint32_t paths)
	{
		const std::string directory = Platform::GetEnvVar("STRATA_REFERENCE_PICTURES_DIR").value_or("");
		const std::string askedSize = Platform::GetEnvVar("STRATA_REFERENCE_PICTURES_SIZE").value_or("");
		const std::string askedPaths = Platform::GetEnvVar("STRATA_REFERENCE_PICTURES_PATHS").value_or("");
		const std::string askedLevel = Platform::GetEnvVar("STRATA_REFERENCE_PICTURES_LEVEL").value_or("");
		const std::optional<ReferencePictureSettings> settings = ParseReferencePictureSettings(directory, askedSize, askedPaths, askedLevel);
		REQUIRE_MESSAGE(settings.has_value(), "malformed: STRATA_REFERENCE_PICTURES_SIZE \"" << askedSize << "\" (<width>x<height>), "
			"STRATA_REFERENCE_PICTURES_PATHS \"" << askedPaths << "\" (a count) or STRATA_REFERENCE_PICTURES_LEVEL \"" << askedLevel << "\" (Low, High or Ultra, or one of them with Traced after it)");
		ReferenceScene pictures;
		pictures.Name = name;
		pictures.Directory = settings->Directory.empty() ? CreateTemporaryDirectory("ReferencePictures") : settings->Directory;
		pictures.Size = settings->Size != glm::uvec2(0) ? settings->Size : size;
		pictures.Paths = settings->Paths > 0 ? settings->Paths : paths;
		pictures.Level = settings->Level;
		return pictures;
	}

	namespace
	{

		constexpr uint32_t c_AverageRadius = 2;

		constexpr glm::u8vec3 c_SheetColor { 32, 33, 36 };
		constexpr glm::u8vec3 c_TextColor { 236, 236, 236 };
		constexpr glm::u8vec3 c_SecondaryTextColor { 176, 178, 184 };
		constexpr float c_TitleHeight = 26.0f;
		constexpr float c_CaptionHeight = 17.0f;
		constexpr float c_TextHeight = 14.0f;

		std::vector<glm::u8vec3> DrawLight(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, float white)
		{
			std::vector<glm::u8vec3> pixels(values.size());
			for (size_t pixel = 0; pixel < pixels.size(); pixel++)
			{
				pixels[pixel] = surfaces.Kinds[pixel] == PictureSurface::Diffuse ? GetLightColor(values[pixel], white)
					: GetMarkColor(surfaces.Kinds[pixel], pixel, surfaces.Size.x);
			}
			return pixels;
		}

		// The exposure of a picture in words, with the pixels it clips where they are more than the few it is meant to.
		std::string DescribeExposure(const PictureSurfaces& surfaces, const std::vector<glm::vec3>& values, float white)
		{
			constexpr float c_ManyClipped = 0.1f;
			const std::string whiteText = fmt::format("white = {:g} nits", white);
			const float clipped = GetClippedShare(surfaces, values, white);
			if (clipped < c_ManyClipped)
				return whiteText + ".";
			return fmt::format("{}: {:.0f}% of the pixels are brighter.", whiteText, 100.0f * clipped);
		}

		std::string Describe(const DifferenceStatistics& statistics)
		{
			constexpr float c_NoLight = 0.01f;
			const std::string measures = fmt::format("Median |log2| {:.2f}; within 1.25 times: {:.0f}% of the pixels.", statistics.MedianAbsLog2,
				100.0f * statistics.Within125);
			if (statistics.MedianRatio < c_NoLight)
				return measures + " Almost no light: the median pixel is under a hundredth of the reference.";
			return fmt::format("{} The median pixel is {:.2f} times the reference.", measures, statistics.MedianRatio);
		}

		// The view's values. The renderer draws what the tracer's rays meet, but for a few pixels, and only numbers.
		std::vector<glm::vec3> ReadView(const MeasuredView& view, PictureSurfaces& surfaces)
		{
			const auto diffuse = std::count(surfaces.Kinds.begin(), surfaces.Kinds.end(), PictureSurface::Diffuse);
			PictureView picture = ReadPictureView(view, surfaces);
			INFO(picture.Apart << " of " << diffuse << " pixels show another surface than the tracer's");
			CHECK(diffuse > 0);
			CHECK(static_cast<float>(picture.Apart) <= 0.01f * static_cast<float>(diffuse));
			CHECK(picture.NonFinite == 0);
			return std::move(picture.Values);
		}

		MeasuredView RenderView(Scene& scene, const ReferenceScene& pictures, SceneLightingView lightingView)
		{
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality.GlobalIllumination = pictures.Level;
			specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0; // The first frame is complete
			specification.GlobalIllumination.BounceGain = 1.0f;          // Every bounce
			SceneRenderOptions options;
			options.LightingView = lightingView;
			options.HDROutput = true;
			options.PreExposure = pictures.PreExposure;
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
			renderer->SetViewportSize(pictures.Size.x, pictures.Size.y);
			MeasuredView view = RenderMeasuredView(*renderer, scene, pictures.Camera, options, RenderData::GetGIMaxSettleFrames(RendererQuality::IsTracedGlobalIllumination(pictures.Level)) + 4);
			REQUIRE(renderer->GetStats().GlobalIllumination == (lightingView == SceneLightingView::GlobalIllumination));
			renderer.reset();
			Renderer::GetDeferredReleases().Collect();
			return view;
		}

		// The scene's light without GI on a white surface (its ambient, sky or baked probe): the diffuse view over the albedo, with the
		// directional lights off, whose direct light the reference leaves out.
		std::vector<glm::vec3> RenderWithoutGI(Scene& scene, const ReferenceScene& pictures, PictureSurfaces& surfaces)
		{
			auto lights = scene.GetRegistry().view<DirectionalLightComponent>();
			std::vector<std::pair<entt::entity, float>> intensities;
			for (const entt::entity light : lights)
				intensities.emplace_back(light, lights.get<DirectionalLightComponent>(light).Intensity);
			const auto setIntensity = [&](entt::entity light, float intensity)
			{
				scene.GetRegistry().patch<DirectionalLightComponent>(light, [&](DirectionalLightComponent& component) { component.Intensity = intensity; });
			};
			for (const auto& [light, intensity] : intensities)
				setIntensity(light, 0.0f);
			SetGlobalIllumination(scene, false);
			std::vector<glm::vec3> values = ReadView(RenderView(scene, pictures, SceneLightingView::Diffuse), surfaces);
			for (const auto& [light, intensity] : intensities)
				setIntensity(light, intensity);
			for (size_t pixel = 0; pixel < values.size(); pixel++)
				values[pixel] /= c_DiffuseShare * glm::max(surfaces.Albedos[pixel], glm::vec3(1e-3f));
			return values;
		}

		// The difference maps' colors with their stops.
		void DrawLegend(PictureCanvas& canvas, const glm::ivec2& position, uint32_t width)
		{
			constexpr uint32_t c_Height = 16;
			for (uint32_t x = 0; x < width; x++)
			{
				const float stops = ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f) * c_DifferenceStops;
				canvas.DrawRectangle(position + glm::ivec2(static_cast<int>(x), 0), { 1, c_Height }, GetDifferenceColor(std::exp2(stops)));
			}
			const char* labels[] = { "1/4 or less", "1/2", "equal", "2x", "4x or more" };
			for (int label = 0; label < 5; label++)
			{
				const int x = static_cast<int>(width) * label / 4;
				// Each label under its place, kept within the bar's ends.
				const int offsets[] = { 0, -10, -18, -8, -76 };
				canvas.WriteText(position + glm::ivec2(x + offsets[label], static_cast<int>(c_Height) + 4), c_TextHeight, labels[label], c_SecondaryTextColor);
			}
		}

	}

	ReferenceDifferences WriteReferencePictures(Scene& scene, const ReferenceScene& pictures)
	{
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		REQUIRE_MESSAGE(tracer.has_value(), error);
		PictureSurfaces surfaces = FindPictureSurfaces(*tracer, pictures.Camera, pictures.Size);
		const auto measurable = std::count(surfaces.Kinds.begin(), surfaces.Kinds.end(), PictureSurface::Diffuse);

		// The renderer first: a view that fails ends the case before the minutes the tracing takes.
		SetGlobalIllumination(scene, true);
		const std::vector<glm::vec3> field = ReadView(RenderView(scene, pictures, SceneLightingView::GlobalIllumination), surfaces);
		const std::vector<glm::vec3> withoutGI = RenderWithoutGI(scene, pictures, surfaces);
		const ReferencePicture reference = TraceReferencePicture(*tracer, surfaces, pictures.Paths, c_AverageRadius);

		const float white = ChooseWhite(surfaces, reference.Values);
		const std::vector<glm::u8vec3> referencePixels = DrawLight(surfaces, reference.Values, white);
		const std::vector<glm::u8vec3> fieldPixels = DrawLight(surfaces, field, white);
		const std::vector<glm::u8vec3> withoutPixels = DrawLight(surfaces, withoutGI, white);
		const PictureDifference fieldDifference = ComparePictures(surfaces, field, reference.Values);
		const PictureDifference withoutDifference = ComparePictures(surfaces, withoutGI, reference.Values);
		const size_t leftOut = static_cast<size_t>(measurable) - fieldDifference.Statistics.Count;

		const std::string level = RendererQuality::GlobalIlluminationLevelToString(pictures.Level);

		// The sheet: the reference, the renderer and their difference in a row; the notes and the same without GI below.
		constexpr uint32_t c_Margin = 20;
		constexpr uint32_t c_Gap = 12;
		constexpr uint32_t c_HeaderHeight = 78;
		constexpr uint32_t c_CaptionBlock = 62; // A picture's caption and its text over it
		// The texts need the room of the default size's pictures, also around smaller ones.
		const glm::uvec2 block = glm::max(pictures.Size, glm::uvec2(480, 270));
		const glm::uvec2 cell(block.x + c_Gap, block.y + c_CaptionBlock);
		PictureCanvas canvas({ 2 * c_Margin + 3 * block.x + 2 * c_Gap, c_HeaderHeight + 2 * cell.y + c_Margin }, c_SheetColor);
		canvas.WriteText({ c_Margin, 14 }, c_TitleHeight, pictures.Title, c_TextColor);
		canvas.WriteText({ c_Margin, 48 }, c_TextHeight, fmt::format("{} {} x {} pixels. Light arriving on each surface, as a white surface would show it, without "
			"the sun's direct light.", pictures.CameraText, pictures.Size.x, pictures.Size.y), c_SecondaryTextColor);
		const auto getCell = [&](uint32_t column, uint32_t row)
		{
			return glm::ivec2(static_cast<int>(c_Margin + column * cell.x), static_cast<int>(c_HeaderHeight + row * cell.y));
		};
		const auto drawPicture = [&](uint32_t column, uint32_t row, const std::string& caption, const std::string& text, const std::vector<glm::u8vec3>& pixels)
		{
			const glm::ivec2 position = getCell(column, row);
			canvas.WriteText(position, c_CaptionHeight, caption, c_TextColor);
			canvas.WriteText(position + glm::ivec2(0, 22), c_TextHeight, text, c_SecondaryTextColor, block.x);
			canvas.DrawPicture(position + glm::ivec2(0, static_cast<int>(c_CaptionBlock) - 4), pictures.Size, pixels);
		};
		drawPicture(0, 0, "Reference (path traced)", fmt::format("Every bounce, {} paths a pixel, {:.0f} s; {}", reference.Paths,
			reference.Seconds, DescribeExposure(surfaces, reference.Values, white)), referencePixels);
		drawPicture(1, 0, "Engine, GI at " + level, "The gi debug view, settled; " + DescribeExposure(surfaces, field, white), fieldPixels);
		drawPicture(2, 0, "Difference, GI at " + level, Describe(fieldDifference.Statistics), fieldDifference.Pixels);
		drawPicture(1, 1, "Engine, GI off", "Its ambient, sky or baked probe light; " + DescribeExposure(surfaces, withoutGI, white), withoutPixels);
		drawPicture(2, 1, "Difference, GI off", Describe(withoutDifference.Statistics), withoutDifference.Pixels);
		const glm::ivec2 notes = getCell(0, 1);
		canvas.WriteText(notes, c_CaptionHeight, "How to read it", c_TextColor);
		const std::string leftOutText = leftOut == 0 ? "" : fmt::format(" Purple stripes: {} pixels left out, where the engine drew another surface than "
			"the camera's ray met (at edges) or the reference found no light.", leftOut);
		const uint32_t notesHeight = canvas.WriteText(notes + glm::ivec2(0, 22), c_TextHeight, fmt::format("The difference maps show engine / reference: blue where "
			"the engine is darker, red where it is brighter, white where they are equal.\n\nGray stripes: the sky, or nothing. Amber stripes: a lamp's own "
			"face. Neither is compared.{}\n\nEach reference pixel is averaged with its neighbors on the same surface ({} x {}); its remaining noise is |log2| "
			"{:.3f} at the median.\n\n{}", leftOutText, 2 * c_AverageRadius + 1, 2 * c_AverageRadius + 1, reference.Noise, pictures.Notes), c_SecondaryTextColor, block.x);
		DrawLegend(canvas, notes + glm::ivec2(0, 22 + static_cast<int>(notesHeight) + 14), block.x);

		REQUIRE(FileSystem::CreateDirectories(pictures.Directory / pictures.Name));
		const auto save = [&](const PictureCanvas& image, const std::filesystem::path& path)
		{
			std::string saveError;
			const bool saved = image.SavePNG(path, &saveError);
			INFO(saveError);
			REQUIRE(saved);
		};
		const std::pair<std::string, const std::vector<glm::u8vec3>*> alone[] = { { "Reference.png", &referencePixels }, { "GI" + level + ".png", &fieldPixels },
			{ "GI" + level + "Difference.png", &fieldDifference.Pixels }, { "GIOff.png", &withoutPixels }, { "GIOffDifference.png", &withoutDifference.Pixels } };
		for (const auto& [name, pixels] : alone)
		{
			PictureCanvas image(pictures.Size, c_SheetColor);
			image.DrawPicture({ 0, 0 }, pictures.Size, *pixels);
			save(image, pictures.Directory / pictures.Name / name);
		}
		const std::filesystem::path sheet = pictures.Directory / (pictures.Name + ".png");
		save(canvas, sheet);
		MESSAGE(FileSystem::ToUTF8(sheet) << ": " << pictures.Size.x << " x " << pictures.Size.y << ", " << tracer->GetTriangleCount() << " triangles, "
			<< reference.Paths << " paths a pixel in " << reference.Seconds << " s, noise " << reference.Noise << ", white " << white << " nits\n  GI at " << level << ": "
			<< Describe(fieldDifference.Statistics) << " (" << fieldDifference.Statistics.Count << " pixels compared, " << leftOut << " left out, "
			<< 100.0f * GetClippedShare(surfaces, reference.Values, white) << "% of the reference clipped)\n  GI off: " << Describe(withoutDifference.Statistics));
		return { fieldDifference.Statistics, withoutDifference.Statistics };
	}

}
