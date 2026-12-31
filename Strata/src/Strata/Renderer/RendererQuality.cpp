#include "stpch.h"
#include "Strata/Renderer/RendererQuality.h"

#include "Strata/Core/EngineServices.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/ProjectSettings.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/PostProcessData.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace Strata
{

	namespace
	{

		// The presets, a knob per line with its four values in preset order, so that rows added by different changes are
		// separate lines. Medium is Strata 0.6.0's costs.
		template<typename T>
		using PresetRow = std::array<T, c_RendererQualityPresetCount>; // Low, Medium (0.6.0), High, Ultra

		// High and Ultra buy back with texels, and a fifth cascade near the camera, the detail the stable cascades' spheres give up
		// against squares fitted to the receivers.
		constexpr PresetRow<ShadowMapResolution> c_ShadowResolutionRow = { ShadowMapResolution::Size1024, ShadowMapResolution::Size2048, ShadowMapResolution::AutoFine, ShadowMapResolution::Size8192 };
		constexpr PresetRow<uint32_t> c_ShadowCascadesRow = { 3, 4, 5, 5 };
		constexpr PresetRow<uint32_t> c_LocalShadowAtlasSizeRow = { 2048, 4096, 4096, 8192 };
		constexpr PresetRow<uint32_t> c_LocalShadowMaxTileRow = { 512, 1024, 1024, 2048 };
		// High and Ultra shadow more point and spot lights at the same atlas sizes, and draw more of their views a frame so that
		// they settle as fast.
		constexpr PresetRow<uint32_t> c_MaxShadowedLocalLightsRow = { 4, 16, 64, 256 };
		constexpr PresetRow<uint32_t> c_LocalShadowViewsPerFrameRow = { 12, 12, 24, 48 };
		// High and Ultra soften point and spot shadows by their lights' size (the sun's contact hardening); Low and Medium keep
		// 0.6.0's fixed filter: a sized lamp's soft masks cost up to about 0.2 ms at 1920 x 1080 and 0.8 ms at 3840 x 2160 where
		// its light reaches.
		constexpr PresetRow<LocalShadowFilter> c_LocalShadowSoftnessRow = { LocalShadowFilter::Fixed, LocalShadowFilter::Fixed, LocalShadowFilter::LightSize, LocalShadowFilter::LightSize };
		constexpr PresetRow<float> c_LODErrorPixelsRow = { 2.0f, 1.0f, 1.0f, 0.5f };
		constexpr PresetRow<float> c_MinProjectedPixelsRow = { 1.0f, 0.5f, 0.5f, 0.25f };
		constexpr PresetRow<uint32_t> c_ShadowFilterQualityRow = { 8, 16, 24, 32 };
		// Off in every preset: binary hits in a thin shell under screen-locked noise shimmer in motion (DG "Sun shadows");
		// Custom turns them on.
		constexpr PresetRow<uint32_t> c_ContactShadowsRow = { 0, 0, 0, 0 };
		constexpr PresetRow<AmbientOcclusionLevel> c_AmbientOcclusionQualityRow = { AmbientOcclusionLevel::Low, AmbientOcclusionLevel::Medium, AmbientOcclusionLevel::High, AmbientOcclusionLevel::Ultra };
		constexpr PresetRow<uint32_t> c_EnvironmentResolutionRow = { 256, 256, 512, 512 };
		constexpr PresetRow<ReflectionsQuality> c_ReflectionsRow = { ReflectionsQuality::Off, ReflectionsQuality::Checkerboard, ReflectionsQuality::Spatial, ReflectionsQuality::SpatialHigh };
		constexpr PresetRow<MotionBlurSamples> c_MotionBlurQualityRow = { MotionBlurSamples::Off, MotionBlurSamples::Samples8, MotionBlurSamples::Samples12, MotionBlurSamples::Samples16 };
		constexpr PresetRow<GlobalIlluminationLevel> c_GlobalIlluminationRow = { GlobalIlluminationLevel::Off, GlobalIlluminationLevel::Off, GlobalIlluminationLevel::High, GlobalIlluminationLevel::High };
		constexpr PresetRow<uint32_t> c_ReflectionProbeResolutionRow = { 128, 128, 256, 256 };
		// A mirror is content: every preset shows one plane. Off is a Custom choice, and a player's.
		constexpr PresetRow<PlanarReflectionsLevel> c_PlanarReflectionsRow = { PlanarReflectionsLevel::One, PlanarReflectionsLevel::One, PlanarReflectionsLevel::Two, PlanarReflectionsLevel::TwoFull };
		constexpr PresetRow<float> c_EffectsDensityRow = { 0.5f, 1.0f, 1.0f, 1.0f };

		// GPU memory of the rows that allocate (RowTraits::MemoryBytes), as the renderer makes the resources.
		uint64_t CascadeBytes(const RendererQualitySettings& settings, glm::uvec2 output)
		{
			// A D32 layer per cascade, of the size the output's rows resolve Auto and AutoFine to.
			const uint64_t size = RendererQuality::ResolveShadowMapSize(settings.ShadowResolution, output.y);
			return static_cast<uint64_t>(settings.ShadowCascades) * size * size * 4;
		}

		uint64_t LocalShadowAtlasBytes(const RendererQualitySettings& settings, glm::uvec2)
		{
			// The local lights' D32 atlas (SceneRendererLocalShadows.cpp), and with a shadowed rect light (or a sized point or
			// spot light under LightSize) its depth ranges (Scene/LocalShadowRanges.comp: R32 cells of 4 texels and their
			// coarser levels, about a third more) and the rect lights' back faces (a second D32 atlas of its size,
			// SceneRenderer::EnsureLocalShadowBackAtlas).
			const uint64_t size = settings.LocalShadowAtlasSize;
			const uint64_t ranges = (size / RenderData::c_ShadowRangeCellTexels) * (size / RenderData::c_ShadowRangeCellTexels) * 4 * 4 / 3;
			return 2 * size * size * 4 + ranges;
		}

		uint64_t EnvironmentBytes(const RendererQualitySettings& settings, glm::uvec2)
		{
			// The sky's prefiltered cube (SceneRenderer::CreateEnvironmentMaps): six RGBA16F faces of the row's size with their
			// six levels (roughness 0 to 1). One set of maps; a scene under the atmosphere keeps a second while the sun moves.
			const RendererQualitySettings clamped = RendererQuality::Clamp(settings);
			uint64_t texels = 0;
			for (uint32_t level = 0; level < 6; level++)
			{
				const uint64_t size = std::max(1u, clamped.EnvironmentResolution >> level);
				texels += size * size;
			}
			return texels * 6 * 8;
		}

		uint64_t ReflectionProbeBytes(const RendererQualitySettings& settings, glm::uvec2)
		{
			// The probes' cube array (SceneRendererReflectionProbes.cpp): RenderData::c_MaxReflectionProbes slots of six RGBA16F faces
			// with RenderData::c_ReflectionProbeMipCount levels, and the scratch cube with its whole chain. A renderer with a lower
			// MaxReflectionProbes allocates less; the row counts the default.
			const uint32_t size = RendererQuality::Clamp(settings).ReflectionProbeResolution;
			const auto cubeTexels = [](uint32_t edge, uint32_t levels)
			{
				uint64_t texels = 0;
				for (uint32_t level = 0; level < levels; level++)
				{
					const uint64_t levelEdge = std::max(1u, edge >> level);
					texels += levelEdge * levelEdge;
				}
				return texels * 6;
			};
			return (RenderData::c_MaxReflectionProbes * cubeTexels(size, RenderData::c_ReflectionProbeMipCount)
				+ cubeTexels(size, RenderData::GetReflectionProbeMipChain(size))) * 8;
		}

		uint64_t AmbientOcclusionBytes(const RendererQualitySettings& settings, glm::uvec2 output)
		{
			// The levels of the depth that the samples read from Medium on, in a scene whose Post Process asks for the occlusion
			// (SceneRenderer::EnsureAmbientOcclusionDepth). The two occlusion targets are the same at every quality and not counted.
			return RendererQuality::GetAmbientOcclusionSamples(settings.AmbientOcclusionQuality).ReadsDepthLevels(output.y) ? RenderData::GetAODepthBytes(output) : 0;
		}

		uint64_t ReflectionsBytes(const RendererQualitySettings& settings, glm::uvec2 output)
		{
			// For a scene whose Post Process asks for screen-space reflections (SceneRendererScreenReflections.cpp): the RGBA16F surface
			// target, the depth the march looks at and the nearest depths it asks first (R32F, for every 8x8 pixels), and the
			// traced and resolved reflections (RGBA16F), at half resolution with Checkerboard, viewport-sized with the spatial modes. These also
			// read the blurred levels of the half-resolution color copy, which glass reads too (SceneRendererGlass.cpp; R11G11B10F where the
			// device stores it). Without TAA they have a full-resolution color copy (R11G11B10F) in place of the depth, as large.
			const uint64_t pixels = static_cast<uint64_t>(output.x) * output.y;
			const glm::uvec2 cells = RenderData::GetReflectionNearestDepthSize(output);
			const uint64_t depths = (pixels + static_cast<uint64_t>(cells.x) * cells.y) * 4;
			switch (settings.Reflections)
			{
				case ReflectionsQuality::Checkerboard:
				{
					const uint64_t halfPixels = static_cast<uint64_t>(std::max(1u, (output.x + 1) / 2)) * std::max(1u, (output.y + 1) / 2);
					return pixels * 8 + halfPixels * 8 * 2 + depths;
				}
				case ReflectionsQuality::Spatial:
				case ReflectionsQuality::SpatialHigh:
				{
					const uint32_t halfWidth = std::max(1u, (output.x + 1) / 2);
					const uint32_t halfHeight = std::max(1u, (output.y + 1) / 2);
					uint64_t copyTexels = 0;
					for (uint32_t level = 0; level < 6 && (level == 0 || std::min(halfWidth, halfHeight) >> level > 0); level++)
						copyTexels += static_cast<uint64_t>(std::max(1u, halfWidth >> level)) * std::max(1u, halfHeight >> level);
					return pixels * 8 * 3 + copyTexels * 4 + depths;
				}
				case ReflectionsQuality::Traced:
				case ReflectionsQuality::TracedHigh:
				{
					// The surface target, the rays' light (RGBA16F) and directions (R32), the light gathered and the resolved reflections, the
					// levels of the mirror's picture (16 bytes a texel, from half the size on) and its fill (for every 16x16 pixels RGBA32 for
					// each of sixteen rays and for their number, and RGBA16F).
					// The scene's structures, which grow with the scene, are not counted.
					const RendererQuality::ReflectionPictureSize picture = RendererQuality::GetReflectionPictureSize(output);
					uint64_t pictureTexels = 0;
					for (uint32_t level = 0; level < picture.Levels; level++)
						pictureTexels += static_cast<uint64_t>(std::max(1u, picture.Size.x >> level)) * std::max(1u, picture.Size.y >> level);
					return pixels * (8 * 4 + 4) + pictureTexels * 16 + static_cast<uint64_t>(picture.Tiles.x) * picture.Tiles.y * (16 * 16 + 16 + 8);
				}
				default:
					return 0;
			}
		}

		uint64_t PlanarReflectionsBytes(const RendererQualitySettings& settings, glm::uvec2 output)
		{
			// For a scene with as many planes as the row draws (SceneRendererPlanarReflections.cpp): the pictures' and their motion's
			// targets on the surfaces, viewport-sized (RGBA16F and two halves), and per plane a view of its own (GetReflectionQuality): its
			// targets, about 32 bytes a pixel, the levels rough surfaces read (two RGBA16F from half its size on: 16 bytes of a quarter of the
			// pixels, and a third more), its cascades and its local shadows' atlas.
			const uint32_t planes = RendererQuality::GetPlanarReflectionCount(settings.PlanarReflections);
			if (planes == 0)
				return 0;
			const float scale = RendererQuality::GetPlanarReflectionScale(settings.PlanarReflections);
			const auto scaled = [scale](uint32_t size) { return static_cast<uint64_t>(std::max(1.0f, std::ceil(static_cast<float>(size) * scale))); };
			const uint64_t cascade = settings.ShadowResolution == ShadowMapResolution::Size1024 ? 1024 : 2048;
			const uint64_t atlas = std::min(settings.LocalShadowAtlasSize, 2048u);
			const uint64_t pixels = scaled(output.x) * scaled(output.y);
			const uint64_t view = pixels * 32 + pixels * 16 / 3 + (settings.ShadowCascades * cascade * cascade + atlas * atlas) * 4;
			return static_cast<uint64_t>(output.x) * output.y * (8 + 4) + planes * view;
		}

		uint64_t MotionBlurBytes(const RendererQualitySettings& settings, glm::uvec2 output)
		{
			// For a scene that blurs (SceneRenderer::EnsureMotionBlurResources): the RGBA16F output and the R32_UINT pixel target,
			// viewport-sized, and the two RGBA16F tile targets. With no samples, or the players' Motion blur Off, none.
			if (settings.MotionBlurQuality == MotionBlurSamples::Off || settings.MotionBlur == SceneEffectChoice::Off)
				return 0;
			const uint64_t pixels = static_cast<uint64_t>(output.x) * output.y;
			const uint64_t tiles = static_cast<uint64_t>((output.x + RenderData::c_MotionBlurMinTileSize - 1) / RenderData::c_MotionBlurMinTileSize)
				* ((output.y + RenderData::c_MotionBlurMinTileSize - 1) / RenderData::c_MotionBlurMinTileSize);
			return pixels * (8 + 4) + 2 * tiles * 8;
		}

		uint64_t GlobalIlluminationBytes(const RendererQualitySettings& settings, glm::uvec2)
		{
			// For a scene whose Post Process asks for global illumination (SceneRenderer::EnsureGlobalIlluminationResources): the
			// layout's voxel clipmap (its sub-voxel cells included), probe cascades and field, the same at every output size. None at Off.
			// A traced level counts as traced: a card without ray queries allocates its marched twin's, which is less (the row says so).
			std::optional<GlobalIlluminationLayout> layout = GlobalIllumination::ComputeLayout(settings.GlobalIllumination);
			if (!layout)
				return 0;
			return layout->GetMemoryBytes();
		}

		// What graphics options know of each field but Preset, in field order: one line per row, beside its PresetRow line.
		constexpr RendererQuality::RowTraits c_RowTraits[] = {
			{ "ShadowResolution", true, "GPU.Shadows", &CascadeBytes },
			{ "ShadowCascades", true, "GPU.Shadows", nullptr }, // Counted with ShadowResolution
			{ "LocalShadowAtlasSize", true, "GPU.Shadows", &LocalShadowAtlasBytes },
			{ "LocalShadowMaxTile", true, "GPU.Shadows", nullptr },
			{ "MaxShadowedLocalLights", true, "GPU.Shadows", nullptr }, // The atlas's tiles, counted with LocalShadowAtlasSize; sampled in GPU.Opaque
			{ "LocalShadowViewsPerFrame", true, "GPU.Shadows", nullptr },
			// The soft lights' masks (GPU.ScreenShadows), which opaque surfaces read; transparent ones filter per pixel
			// (GPU.Transparent); the depth ranges (GPU.Shadows) are counted with LocalShadowAtlasSize.
			{ "LocalShadowSoftness", true, "GPU.ScreenShadows", nullptr },
			{ "LODErrorPixels", true, "GPU.Opaque", nullptr },
			{ "MinProjectedPixels", true, "GPU.Opaque", nullptr },
			{ "ShadowFilterQuality", true, "GPU.ScreenShadows", nullptr }, // The filter runs in the mask's pass; taps allocate nothing
			{ "ContactShadows", true, "GPU.ScreenShadows", nullptr },      // Marches through the mask's own two targets
			{ "AmbientOcclusionQuality", true, "GPU.AO", &AmbientOcclusionBytes },
			{ "EnvironmentResolution", true, "", &EnvironmentBytes },      // Filtered only when the sky changes: no stage of its own
			// A traced one also has the scene's structures kept (GPU.RayScene, GPU.RayCharacters; their memory is the scene's, not the view's).
			{ "Reflections", true, "GPU.Reflections", &ReflectionsBytes },
			{ "MotionBlurQuality", true, "GPU.MotionBlur", &MotionBlurBytes },
			{ "ReflectionProbeResolution", true, "GPU.Reflections", &ReflectionProbeBytes }, // Conversions run in the reflections' stage
			{ "PlanarReflections", true, "GPU.PlanarReflections", &PlanarReflectionsBytes }, // Every pass of the mirrored views and the surfaces'
			// The gather runs in GPU.Opaque (Ultra's near probes: a third of its cost). A traced level also has the scene's structures
			// kept (GPU.RayScene, GPU.RayCharacters; their memory is the scene's, not the view's: SceneRendererStats).
			{ "GlobalIllumination", true, "GPU.RadianceCascades", &GlobalIlluminationBytes },
			{ "EffectsDensity", true, "GPU.Effects", nullptr }, // Fewer particles in the same pools; simulated in GPU.EffectsSimulate, drawn in GPU.EffectsDraw
			// The players' rows: comfort and preference, not cost.
			{ "AntiAliasing", false, "", nullptr },                 // Its cost is the chosen method's (GPU.TAA or GPU.Post)
			{ "MotionBlur", false, "GPU.MotionBlur", nullptr },     // Counted with MotionBlurQuality
			{ "DepthOfField", false, "GPU.DepthOfField", nullptr }, // The scene's lens sizes its targets, not the quality
			{ "FilmGrain", false, "GPU.Post", nullptr },            // Added by the pass that writes the display image
			{ "ChromaticAberration", false, "GPU.Post", nullptr },  // Applied by the tone mapping
		};

		constexpr uint32_t c_MinLocalShadowAtlasSize = 512;
		constexpr uint32_t c_MaxLocalShadowAtlasSize = 8192;
		constexpr uint32_t c_MinLocalShadowTile = 128;
		constexpr uint32_t c_MaxLocalShadowViewsPerFrame = 1024;
		constexpr float c_MaxPixels = 8.0f;
		constexpr float c_MinEffectsDensity = 0.25f; // Below it effects lose their shape (a quarter of a fire is sparse already)
		// Contact shadows march no steps (off) or 4 to 32 (RendererQualitySettings::ContactShadows): fewer reach too little.
		constexpr uint32_t c_MinContactShadowSteps = 4;
		constexpr uint32_t c_MaxContactShadowSteps = 32;

		// The sizes the section offers for the local shadows' atlas and its largest tile, stored as their names.
		constexpr uint32_t c_AtlasSizeOptions[] = { 1024, 2048, 4096, 8192 };
		constexpr uint32_t c_MaxTileOptions[] = { 256, 512, 1024, 2048 };
		// The taps the sun's wide penumbrae may take (RendererQualitySettings::ShadowFilterQuality), stored as their names.
		constexpr uint32_t c_ShadowFilterTapOptions[] = { 8, 16, 24, 32 };

		struct PresetName
		{
			RendererQualityPreset Preset;
			const char* Name;
		};
		constexpr PresetName c_PresetNames[] = { { RendererQualityPreset::Low, "Low" }, { RendererQualityPreset::Medium, "Medium" },
			{ RendererQualityPreset::High, "High" }, { RendererQualityPreset::Ultra, "Ultra" }, { RendererQualityPreset::Custom, "Custom" } };

		struct ResolutionName
		{
			ShadowMapResolution Resolution;
			const char* Name;
		};
		struct AmbientOcclusionName
		{
			AmbientOcclusionLevel Level;
			const char* Name;
			AmbientOcclusionSamples Samples;
		};
		constexpr AmbientOcclusionName c_AmbientOcclusionNames[] = { { AmbientOcclusionLevel::Low, "Low", { 1, 4 } },
			{ AmbientOcclusionLevel::Medium, "Medium", { 2, 6, true, 2160, 1.0f / 48.0f, false } }, { AmbientOcclusionLevel::High, "High", { 3, 8, true } },
			{ AmbientOcclusionLevel::Ultra, "Ultra", { 4, 12, true } } };

		// Whether a view of so many rows has samples far enough from their pixel to read a coarser level: the farthest lies at the
		// largest radius, and at most the 1.3 pixels that GTAO.comp keeps from the pixel itself beyond it.
		constexpr bool ReachesAODepthLevels(const AmbientOcclusionSamples& samples, uint32_t rows)
		{
			return (RenderData::c_AOMaxRadiusFraction * static_cast<float>(rows) + 1.3f) * samples.DepthTexelFraction >= 2.0f;
		}
		// AmbientOcclusionSamples::DepthLevelRows: levels are never made that no sample reads, and High and Ultra leave none out.
		static_assert(std::ranges::all_of(c_AmbientOcclusionNames, [](const AmbientOcclusionName& entry)
		{
			return !entry.Samples.DepthLevels || ReachesAODepthLevels(entry.Samples, entry.Samples.DepthLevelRows);
		}));
		static_assert(!ReachesAODepthLevels(c_AmbientOcclusionNames[2].Samples, c_AmbientOcclusionNames[2].Samples.DepthLevelRows - 1)
			&& !ReachesAODepthLevels(c_AmbientOcclusionNames[3].Samples, c_AmbientOcclusionNames[3].Samples.DepthLevelRows - 1));

		struct ReflectionsName
		{
			ReflectionsQuality Quality;
			const char* Name;
			ScreenReflectionSteps Steps;
		};
		constexpr ReflectionsName c_ReflectionsNames[] = { { ReflectionsQuality::Off, "Off", { 24, 6, 1 } },
			{ ReflectionsQuality::Checkerboard, "Checkerboard", { 24, 6, 2 } }, { ReflectionsQuality::Spatial, "Spatial", { 32, 6, 2 } },
			{ ReflectionsQuality::SpatialHigh, "SpatialHigh", { 48, 8, 3 } }, { ReflectionsQuality::Traced, "Traced", { 32, 6, 2 } },
			{ ReflectionsQuality::TracedHigh, "TracedHigh", { 48, 8, 3 } } };

		constexpr ResolutionName c_ResolutionNames[] = { { ShadowMapResolution::Auto, "Auto" }, { ShadowMapResolution::AutoFine, "AutoFine" },
			{ ShadowMapResolution::Size1024, "1024" }, { ShadowMapResolution::Size2048, "2048" }, { ShadowMapResolution::Size4096, "4096" },
			{ ShadowMapResolution::Size8192, "8192" } };

		// The names of an enum row's values, in value order (the files and scripts store the names).
		constexpr const char* c_MotionBlurSamplesNames[] = { "Off", "Samples8", "Samples12", "Samples16" };
		constexpr uint32_t c_MotionBlurSampleCounts[] = { 0, 8, 12, 16 };
		constexpr const char* c_AntiAliasingChoiceNames[] = { "Scene", "Off", "FXAA", "TAA", "Morphological" };
		constexpr const char* c_SceneEffectChoiceNames[] = { "Scene", "Off" };
		constexpr const char* c_GlobalIlluminationNames[] = { "Off", "Low", "High", "Ultra", "LowTraced", "HighTraced", "UltraTraced" };
		constexpr const char* c_PlanarReflectionsNames[] = { "Off", "One", "Two", "TwoFull", "Three", "Four" };
		constexpr const char* c_LocalShadowFilterNames[] = { "Fixed", "LightSize" };

		template<typename T, size_t N>
		const char* EnumToString(T value, const char* const (&names)[N])
		{
			const size_t index = static_cast<size_t>(value);
			return index < N ? names[index] : names[0];
		}

		template<typename T, size_t N>
		std::optional<T> EnumFromString(std::string_view name, const char* const (&names)[N])
		{
			for (size_t index = 0; index < N; index++)
			{
				if (name == names[index])
					return static_cast<T>(index);
			}
			return std::nullopt;
		}

		template<size_t N>
		std::vector<std::string> EnumOptions(const char* const (&names)[N])
		{
			return std::vector<std::string>(std::begin(names), std::end(names));
		}

		uint32_t FloorPowerOfTwo(uint32_t value)
		{
			uint32_t power = 1;
			while (power <= value / 2)
				power *= 2;
			return power;
		}

		float ClampPixels(float value, float fallback)
		{
			return std::isfinite(value) && value >= 0.0f ? std::min(value, c_MaxPixels) : fallback;
		}

		bool EqualsIgnoringCase(std::string_view a, std::string_view b)
		{
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
			{
				return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
			});
		}

		// A member of a validated value into a knob; a missing or unreadable member keeps the knob's value.
		void ReadField(const nlohmann::json& value, std::string_view name, ShadowMapResolution& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (member && member->is_string())
			{
				if (std::optional<ShadowMapResolution> resolution = RendererQuality::ShadowResolutionFromString(member->get_ref<const std::string&>()))
					knob = *resolution;
			}
		}

		void ReadField(const nlohmann::json& value, std::string_view name, AmbientOcclusionLevel& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (member && member->is_string())
			{
				if (std::optional<AmbientOcclusionLevel> level = RendererQuality::AmbientOcclusionLevelFromString(member->get_ref<const std::string&>()))
					knob = *level;
			}
		}

		void ReadField(const nlohmann::json& value, std::string_view name, ReflectionsQuality& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (member && member->is_string())
			{
				if (std::optional<ReflectionsQuality> quality = RendererQuality::ReflectionsQualityFromString(member->get_ref<const std::string&>()))
					knob = *quality;
			}
		}

		void ReadField(const nlohmann::json& value, std::string_view name, uint32_t& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (!member)
				return;
			// The atlas and tile sizes are stored as the names of their options ("4096"), the counts as numbers.
			if (member->is_string())
			{
				const std::string& text = member->get_ref<const std::string&>();
				uint32_t parsed = 0;
				const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
				if (error == std::errc() && end == text.data() + text.size())
					knob = parsed;
			}
			else if (member->is_number_integer() && member->get<int64_t>() >= 0)
			{
				knob = static_cast<uint32_t>(std::min<int64_t>(member->get<int64_t>(), UINT32_MAX));
			}
		}

		void ReadField(const nlohmann::json& value, std::string_view name, float& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (member && member->is_number())
				knob = member->get<float>();
		}

		// An enum row stored as its value's name.
		template<typename T, size_t N>
		void ReadEnumField(const nlohmann::json& value, std::string_view name, const char* const (&names)[N], T& knob)
		{
			const nlohmann::json* member = JsonUtils::Find(value, name);
			if (member && member->is_string())
			{
				if (std::optional<T> parsed = EnumFromString<T>(member->get_ref<const std::string&>(), names))
					knob = *parsed;
			}
		}

		// The members are read with JsonUtils::Find; a missing or unreadable one keeps the settings' value (callers pass validated
		// values, which have every field).
		RendererQualityPreset ReadPreset(const nlohmann::json& value)
		{
			const nlohmann::json* member = JsonUtils::Find(value, "Preset");
			if (!member || !member->is_string())
				return RendererQualityPreset::High;
			return RendererQuality::PresetFromString(member->get_ref<const std::string&>()).value_or(RendererQualityPreset::High);
		}

		void ReadPresetRows(const nlohmann::json& value, RendererQualitySettings& settings)
		{
			// One line per knob that follows the preset, in the rows' order.
			ReadField(value, "ShadowResolution", settings.ShadowResolution);
			ReadField(value, "ShadowCascades", settings.ShadowCascades);
			ReadField(value, "LocalShadowAtlasSize", settings.LocalShadowAtlasSize);
			ReadField(value, "LocalShadowMaxTile", settings.LocalShadowMaxTile);
			ReadField(value, "MaxShadowedLocalLights", settings.MaxShadowedLocalLights);
			ReadField(value, "LocalShadowViewsPerFrame", settings.LocalShadowViewsPerFrame);
			ReadEnumField(value, "LocalShadowSoftness", c_LocalShadowFilterNames, settings.LocalShadowSoftness);
			ReadField(value, "LODErrorPixels", settings.LODErrorPixels);
			ReadField(value, "MinProjectedPixels", settings.MinProjectedPixels);
			ReadField(value, "ShadowFilterQuality", settings.ShadowFilterQuality);
			ReadField(value, "ContactShadows", settings.ContactShadows);
			ReadField(value, "AmbientOcclusionQuality", settings.AmbientOcclusionQuality);
			ReadField(value, "EnvironmentResolution", settings.EnvironmentResolution);
			ReadField(value, "Reflections", settings.Reflections);
			ReadEnumField(value, "MotionBlurQuality", c_MotionBlurSamplesNames, settings.MotionBlurQuality);
			ReadField(value, "ReflectionProbeResolution", settings.ReflectionProbeResolution);
			ReadEnumField(value, "PlanarReflections", c_PlanarReflectionsNames, settings.PlanarReflections);
			ReadEnumField(value, "GlobalIllumination", c_GlobalIlluminationNames, settings.GlobalIllumination);
			ReadField(value, "EffectsDensity", settings.EffectsDensity);
		}

		// Knobs read under every preset (players' comfort rows), one line each.
		void ReadPlayersRows(const nlohmann::json& value, RendererQualitySettings& settings)
		{
			ReadEnumField(value, "AntiAliasing", c_AntiAliasingChoiceNames, settings.AntiAliasing);
			ReadEnumField(value, "MotionBlur", c_SceneEffectChoiceNames, settings.MotionBlur);
			ReadEnumField(value, "DepthOfField", c_SceneEffectChoiceNames, settings.DepthOfField);
			ReadEnumField(value, "FilmGrain", c_SceneEffectChoiceNames, settings.FilmGrain);
			ReadEnumField(value, "ChromaticAberration", c_SceneEffectChoiceNames, settings.ChromaticAberration);
		}

		SettingsField EnumField(const char* name, const char* title, std::string description, std::vector<std::string> options, std::string defaultValue)
		{
			SettingsField field;
			field.Name = name;
			field.Title = title;
			field.Description = std::move(description);
			field.Type = SettingsFieldType::Enum;
			field.Options = std::move(options);
			field.Default = std::move(defaultValue);
			return field;
		}

		SettingsField NumberField(const char* name, const char* title, std::string description, SettingsFieldType type, double min, double max, double defaultValue)
		{
			SettingsField field;
			field.Name = name;
			field.Title = title;
			field.Description = std::move(description);
			field.Type = type;
			field.Min = min;
			field.Max = max;
			field.Default = type == SettingsFieldType::Int ? nlohmann::json(static_cast<int64_t>(defaultValue)) : nlohmann::json(defaultValue);
			return field;
		}

		std::vector<std::string> SizeOptions(std::span<const uint32_t> sizes)
		{
			std::vector<std::string> options;
			for (const uint32_t size : sizes)
				options.push_back(std::to_string(size));
			return options;
		}

		// The value with a member for every field of the model's section (absent ones at their defaults).
		nlohmann::json WithEveryField(const nlohmann::json& value, const RendererQuality::OptionModel& model)
		{
			nlohmann::json result = value.is_object() ? value : nlohmann::json::object();
			if (!model.Section)
				return result;
			for (const SettingsField& field : model.Section->Fields)
			{
				if (!result.contains(field.Name))
					result[field.Name] = field.Default;
			}
			return result;
		}

		// The named preset a value is under (nullopt under Custom, or without a readable Preset), and its values in the model
		// (null when the model has none for it).
		const nlohmann::json* FindNamedPresetValue(const nlohmann::json& value, const RendererQuality::OptionModel& model)
		{
			const nlohmann::json* member = JsonUtils::Find(value, "Preset");
			if (!member || !member->is_string())
				return nullptr;
			const std::optional<RendererQualityPreset> preset = RendererQuality::PresetFromString(member->get_ref<const std::string&>());
			if (!preset || *preset == RendererQualityPreset::Custom)
				return nullptr;
			const size_t index = static_cast<size_t>(*preset);
			return model.PresetValues && index < c_RendererQualityPresetCount ? &model.PresetValues[index] : nullptr;
		}

		// Whether every row that follows the preset has the same value in `a` and `b` (a member missing from either differs).
		bool HaveSameFollowingRows(const nlohmann::json& a, const nlohmann::json& b, const RendererQuality::OptionModel& model)
		{
			for (const RendererQuality::RowTraits& row : model.Rows)
			{
				if (!row.FollowsPreset)
					continue;
				const nlohmann::json* left = JsonUtils::Find(a, row.Field);
				const nlohmann::json* right = JsonUtils::Find(b, row.Field);
				if (!left || !right || *left != *right)
					return false;
			}
			return true;
		}

	}

	bool RendererQualitySettings::HasSameKnobs(const RendererQualitySettings& other) const
	{
		RendererQualitySettings a = *this;
		RendererQualitySettings b = other;
		a.Preset = RendererQualityPreset::Custom;
		b.Preset = RendererQualityPreset::Custom;
		return a == b;
	}

	namespace RendererQuality
	{

		RendererQualitySettings GetPreset(RendererQualityPreset preset)
		{
			static const std::array<RendererQualitySettings, c_RendererQualityPresetCount> s_Presets = []()
			{
				std::array<RendererQualitySettings, c_RendererQualityPresetCount> presets = {};
				for (size_t index = 0; index < c_RendererQualityPresetCount; index++)
				{
					RendererQualitySettings& settings = presets[index];
					settings.Preset = static_cast<RendererQualityPreset>(index);
					settings.ShadowResolution = c_ShadowResolutionRow[index];
					settings.ShadowCascades = c_ShadowCascadesRow[index];
					settings.LocalShadowAtlasSize = c_LocalShadowAtlasSizeRow[index];
					settings.LocalShadowMaxTile = c_LocalShadowMaxTileRow[index];
					settings.MaxShadowedLocalLights = c_MaxShadowedLocalLightsRow[index];
					settings.LocalShadowViewsPerFrame = c_LocalShadowViewsPerFrameRow[index];
					settings.LocalShadowSoftness = c_LocalShadowSoftnessRow[index];
					settings.LODErrorPixels = c_LODErrorPixelsRow[index];
					settings.MinProjectedPixels = c_MinProjectedPixelsRow[index];
					settings.ShadowFilterQuality = c_ShadowFilterQualityRow[index];
					settings.ContactShadows = c_ContactShadowsRow[index];
					settings.AmbientOcclusionQuality = c_AmbientOcclusionQualityRow[index];
					settings.EnvironmentResolution = c_EnvironmentResolutionRow[index];
					settings.Reflections = c_ReflectionsRow[index];
					settings.MotionBlurQuality = c_MotionBlurQualityRow[index];
					settings.ReflectionProbeResolution = c_ReflectionProbeResolutionRow[index];
					settings.PlanarReflections = c_PlanarReflectionsRow[index];
					settings.GlobalIllumination = c_GlobalIlluminationRow[index];
					settings.EffectsDensity = c_EffectsDensityRow[index];
				}
				return presets;
			}();
			if (preset == RendererQualityPreset::Custom)
			{
				RendererQualitySettings custom = s_Presets[static_cast<size_t>(RendererQualityPreset::High)];
				custom.Preset = RendererQualityPreset::Custom;
				return custom;
			}
			const size_t index = static_cast<size_t>(preset);
			return index < s_Presets.size() ? s_Presets[index] : s_Presets[static_cast<size_t>(RendererQualityPreset::Medium)];
		}

		RendererQualitySettings Clamp(const RendererQualitySettings& settings)
		{
			const RendererQualitySettings medium = GetPreset(RendererQualityPreset::Medium);
			RendererQualitySettings clamped = settings;
			if (static_cast<uint8_t>(clamped.ShadowResolution) > static_cast<uint8_t>(ShadowMapResolution::Size8192))
				clamped.ShadowResolution = medium.ShadowResolution;
			clamped.ShadowCascades = std::clamp<uint32_t>(clamped.ShadowCascades, 1, RenderData::c_MaxCascades);
			clamped.LocalShadowAtlasSize = FloorPowerOfTwo(std::clamp(clamped.LocalShadowAtlasSize, c_MinLocalShadowAtlasSize, c_MaxLocalShadowAtlasSize));
			clamped.LocalShadowMaxTile = FloorPowerOfTwo(std::clamp(clamped.LocalShadowMaxTile, c_MinLocalShadowTile, clamped.LocalShadowAtlasSize));
			clamped.MaxShadowedLocalLights = std::min(clamped.MaxShadowedLocalLights, RenderData::c_MaxShadowedLocalLights);
			clamped.LocalShadowViewsPerFrame = std::clamp(clamped.LocalShadowViewsPerFrame, 1u, c_MaxLocalShadowViewsPerFrame);
			if (static_cast<size_t>(clamped.LocalShadowSoftness) >= std::size(c_LocalShadowFilterNames))
				clamped.LocalShadowSoftness = medium.LocalShadowSoftness;
			clamped.LODErrorPixels = ClampPixels(clamped.LODErrorPixels, medium.LODErrorPixels);
			clamped.MinProjectedPixels = ClampPixels(clamped.MinProjectedPixels, medium.MinProjectedPixels);
			// The next option at or above the value, at most the largest.
			const auto taps = std::find_if(std::begin(c_ShadowFilterTapOptions), std::end(c_ShadowFilterTapOptions),
				[&](uint32_t option) { return option >= clamped.ShadowFilterQuality; });
			clamped.ShadowFilterQuality = taps != std::end(c_ShadowFilterTapOptions) ? *taps : c_ShadowFilterTapOptions[std::size(c_ShadowFilterTapOptions) - 1];
			clamped.ContactShadows = clamped.ContactShadows == 0 ? 0u
				: std::clamp(clamped.ContactShadows, c_MinContactShadowSteps, c_MaxContactShadowSteps);
			if (static_cast<uint8_t>(clamped.AmbientOcclusionQuality) > static_cast<uint8_t>(AmbientOcclusionLevel::Ultra))
				clamped.AmbientOcclusionQuality = medium.AmbientOcclusionQuality;
			clamped.EnvironmentResolution = clamped.EnvironmentResolution == 512 ? 512 : 256;
			if (static_cast<uint8_t>(clamped.Reflections) > static_cast<uint8_t>(ReflectionsQuality::TracedHigh))
				clamped.Reflections = medium.Reflections;
			if (static_cast<size_t>(clamped.MotionBlurQuality) >= std::size(c_MotionBlurSamplesNames))
				clamped.MotionBlurQuality = medium.MotionBlurQuality;
			if (static_cast<size_t>(clamped.GlobalIllumination) >= std::size(c_GlobalIlluminationNames))
				clamped.GlobalIllumination = medium.GlobalIllumination;
			if (static_cast<size_t>(clamped.PlanarReflections) >= std::size(c_PlanarReflectionsNames))
				clamped.PlanarReflections = medium.PlanarReflections;
			clamped.ReflectionProbeResolution = clamped.ReflectionProbeResolution == 256 ? 256 : 128;
			clamped.EffectsDensity = std::isfinite(clamped.EffectsDensity) ? std::clamp(clamped.EffectsDensity, c_MinEffectsDensity, 1.0f)
				: medium.EffectsDensity;
			if (static_cast<size_t>(clamped.AntiAliasing) >= std::size(c_AntiAliasingChoiceNames))
				clamped.AntiAliasing = AntiAliasingChoice::Scene;
			if (static_cast<size_t>(clamped.MotionBlur) >= std::size(c_SceneEffectChoiceNames))
				clamped.MotionBlur = SceneEffectChoice::Scene;
			if (static_cast<size_t>(clamped.DepthOfField) >= std::size(c_SceneEffectChoiceNames))
				clamped.DepthOfField = SceneEffectChoice::Scene;
			if (static_cast<size_t>(clamped.FilmGrain) >= std::size(c_SceneEffectChoiceNames))
				clamped.FilmGrain = SceneEffectChoice::Scene;
			if (static_cast<size_t>(clamped.ChromaticAberration) >= std::size(c_SceneEffectChoiceNames))
				clamped.ChromaticAberration = SceneEffectChoice::Scene;
			if (static_cast<uint8_t>(clamped.Preset) > static_cast<uint8_t>(RendererQualityPreset::Custom))
				clamped.Preset = RendererQualityPreset::Custom;
			return clamped;
		}

		uint32_t ResolveShadowMapSize(ShadowMapResolution resolution, uint32_t outputRows)
		{
			const bool high = outputRows >= c_HighResolutionRows;
			switch (resolution)
			{
				case ShadowMapResolution::Auto: return high ? 4096 : 2048;
				case ShadowMapResolution::AutoFine: return high ? 8192 : 4096;
				case ShadowMapResolution::Size1024: return 1024;
				case ShadowMapResolution::Size2048: return 2048;
				case ShadowMapResolution::Size4096: return 4096;
				case ShadowMapResolution::Size8192: return 8192;
			}
			return 2048;
		}

		const char* PresetToString(RendererQualityPreset preset)
		{
			for (const PresetName& entry : c_PresetNames)
			{
				if (entry.Preset == preset)
					return entry.Name;
			}
			return "Custom";
		}

		std::optional<RendererQualityPreset> PresetFromString(std::string_view name, bool ignoreCase)
		{
			for (const PresetName& entry : c_PresetNames)
			{
				if (ignoreCase ? EqualsIgnoringCase(name, entry.Name) : name == entry.Name)
					return entry.Preset;
			}
			return std::nullopt;
		}

		const char* ShadowResolutionToString(ShadowMapResolution resolution)
		{
			for (const ResolutionName& entry : c_ResolutionNames)
			{
				if (entry.Resolution == resolution)
					return entry.Name;
			}
			return "2048";
		}

		std::optional<ShadowMapResolution> ShadowResolutionFromString(std::string_view name)
		{
			for (const ResolutionName& entry : c_ResolutionNames)
			{
				if (name == entry.Name)
					return entry.Resolution;
			}
			return std::nullopt;
		}

		const char* MotionBlurSamplesToString(MotionBlurSamples samples)
		{
			return EnumToString(samples, c_MotionBlurSamplesNames);
		}

		std::optional<MotionBlurSamples> MotionBlurSamplesFromString(std::string_view name)
		{
			return EnumFromString<MotionBlurSamples>(name, c_MotionBlurSamplesNames);
		}

		const char* GlobalIlluminationLevelToString(GlobalIlluminationLevel level)
		{
			return EnumToString(level, c_GlobalIlluminationNames);
		}

		std::optional<GlobalIlluminationLevel> GlobalIlluminationLevelFromString(std::string_view name)
		{
			return EnumFromString<GlobalIlluminationLevel>(name, c_GlobalIlluminationNames);
		}

		const char* PlanarReflectionsLevelToString(PlanarReflectionsLevel level)
		{
			return EnumToString(level, c_PlanarReflectionsNames);
		}

		std::optional<PlanarReflectionsLevel> PlanarReflectionsLevelFromString(std::string_view name)
		{
			return EnumFromString<PlanarReflectionsLevel>(name, c_PlanarReflectionsNames);
		}

		uint32_t GetPlanarReflectionCount(PlanarReflectionsLevel level)
		{
			switch (level)
			{
				case PlanarReflectionsLevel::Off: return 0;
				case PlanarReflectionsLevel::One: return 1;
				case PlanarReflectionsLevel::Two: return 2;
				case PlanarReflectionsLevel::TwoFull: return 2;
				case PlanarReflectionsLevel::Three: return 3;
				case PlanarReflectionsLevel::Four: return 4;
			}
			return 0;
		}

		float GetPlanarReflectionScale(PlanarReflectionsLevel level)
		{
			return level == PlanarReflectionsLevel::TwoFull ? 1.0f : 0.5f;
		}

		bool IsTracedGlobalIllumination(GlobalIlluminationLevel level)
		{
			return GetMarchedGlobalIllumination(level) != level;
		}

		GlobalIlluminationLevel GetMarchedGlobalIllumination(GlobalIlluminationLevel level)
		{
			switch (level)
			{
				case GlobalIlluminationLevel::LowTraced:   return GlobalIlluminationLevel::Low;
				case GlobalIlluminationLevel::HighTraced:  return GlobalIlluminationLevel::High;
				case GlobalIlluminationLevel::UltraTraced: return GlobalIlluminationLevel::Ultra;
				default:                                   return level;
			}
		}

		GlobalIlluminationLevel GetTracedGlobalIllumination(GlobalIlluminationLevel level)
		{
			switch (level)
			{
				case GlobalIlluminationLevel::Low:   return GlobalIlluminationLevel::LowTraced;
				case GlobalIlluminationLevel::High:  return GlobalIlluminationLevel::HighTraced;
				case GlobalIlluminationLevel::Ultra: return GlobalIlluminationLevel::UltraTraced;
				default:                             return level;
			}
		}

		const char* LocalShadowFilterToString(LocalShadowFilter filter)
		{
			return EnumToString(filter, c_LocalShadowFilterNames);
		}

		std::optional<LocalShadowFilter> LocalShadowFilterFromString(std::string_view name)
		{
			return EnumFromString<LocalShadowFilter>(name, c_LocalShadowFilterNames);
		}

		uint32_t GetMotionBlurSampleCount(MotionBlurSamples samples)
		{
			const size_t index = static_cast<size_t>(samples);
			return index < std::size(c_MotionBlurSampleCounts) ? c_MotionBlurSampleCounts[index] : 0;
		}

		const char* AntiAliasingChoiceToString(AntiAliasingChoice choice)
		{
			return EnumToString(choice, c_AntiAliasingChoiceNames);
		}

		std::optional<AntiAliasingChoice> AntiAliasingChoiceFromString(std::string_view name)
		{
			return EnumFromString<AntiAliasingChoice>(name, c_AntiAliasingChoiceNames);
		}

		const char* SceneEffectChoiceToString(SceneEffectChoice choice)
		{
			return EnumToString(choice, c_SceneEffectChoiceNames);
		}

		std::optional<SceneEffectChoice> SceneEffectChoiceFromString(std::string_view name)
		{
			return EnumFromString<SceneEffectChoice>(name, c_SceneEffectChoiceNames);
		}

		const char* AmbientOcclusionLevelToString(AmbientOcclusionLevel level)
		{
			for (const AmbientOcclusionName& entry : c_AmbientOcclusionNames)
			{
				if (entry.Level == level)
					return entry.Name;
			}
			return "Medium";
		}

		std::optional<AmbientOcclusionLevel> AmbientOcclusionLevelFromString(std::string_view name)
		{
			for (const AmbientOcclusionName& entry : c_AmbientOcclusionNames)
			{
				if (name == entry.Name)
					return entry.Level;
			}
			return std::nullopt;
		}

		AmbientOcclusionSamples GetAmbientOcclusionSamples(AmbientOcclusionLevel level)
		{
			for (const AmbientOcclusionName& entry : c_AmbientOcclusionNames)
			{
				if (entry.Level == level)
					return entry.Samples;
			}
			return AmbientOcclusionSamples {};
		}

		const char* ReflectionsQualityToString(ReflectionsQuality quality)
		{
			for (const ReflectionsName& entry : c_ReflectionsNames)
			{
				if (entry.Quality == quality)
					return entry.Name;
			}
			return "Checkerboard";
		}

		std::optional<ReflectionsQuality> ReflectionsQualityFromString(std::string_view name)
		{
			for (const ReflectionsName& entry : c_ReflectionsNames)
			{
				if (name == entry.Name)
					return entry.Quality;
			}
			return std::nullopt;
		}

		ScreenReflectionSteps GetScreenReflectionSteps(ReflectionsQuality quality)
		{
			for (const ReflectionsName& entry : c_ReflectionsNames)
			{
				if (entry.Quality == quality)
					return entry.Steps;
			}
			return ScreenReflectionSteps {};
		}

		bool IsSpatialReflections(ReflectionsQuality quality)
		{
			return quality == ReflectionsQuality::Spatial || quality == ReflectionsQuality::SpatialHigh;
		}

		bool IsTracedReflections(ReflectionsQuality quality)
		{
			return quality == ReflectionsQuality::Traced || quality == ReflectionsQuality::TracedHigh;
		}

		ReflectionsQuality GetReflectionsWithoutRays(ReflectionsQuality quality)
		{
			if (quality == ReflectionsQuality::Traced)
				return ReflectionsQuality::Spatial;
			return quality == ReflectionsQuality::TracedHigh ? ReflectionsQuality::SpatialHigh : quality;
		}

		ReflectionPictureSize GetReflectionPictureSize(glm::uvec2 view)
		{
			constexpr uint32_t c_LeastSize = 8;   // Include/ReflectionPicture.slang's c_LeastPictureSize: four levels fit
			constexpr uint32_t c_LeastLevels = 4; // The tiles are the texels of the fourth
			ReflectionPictureSize picture;
			picture.Size = glm::max((view + 1u) / 2u, glm::uvec2(c_LeastSize));
			picture.Tiles = glm::max((view + 15u) / 16u, glm::uvec2(1));
			picture.Levels = c_LeastLevels;
			while ((2u << picture.Levels) <= view.y / 2 && std::min(picture.Size.x, picture.Size.y) >> picture.Levels > 0)
				picture.Levels++;
			return picture;
		}

		bool UsesRays(const RendererQualitySettings& settings)
		{
			return IsTracedReflections(settings.Reflections) || IsTracedGlobalIllumination(settings.GlobalIllumination);
		}

		uint32_t GetPrefilterSamples(uint32_t size, uint32_t mip)
		{
			// At 512 the narrow lobes of levels 1 and 2 (roughness 0.2 and 0.4) need fewer samples: the filtered importance
			// sampling reads source levels as fine as their lobes, and 128 keeps level 1 at 0.6.0's level 1 cost (256^2 x 6 x
			// 128 = 128^2 x 6 x 512), so a refresh step of the atmosphere never takes longer than before.
			constexpr uint32_t c_Samples = 512;
			constexpr uint32_t c_NarrowLobeSamples = 128;
			return size > 256 && (mip == 1 || mip == 2) ? c_NarrowLobeSamples : c_Samples;
		}

		uint32_t GetProbePrefilterSamples(uint32_t size, uint32_t mip)
		{
			// Half the sky's samples: a probe's cube is smaller than the sky's, and filtered importance sampling reads its levels.
			constexpr uint32_t c_Samples = 256;
			constexpr uint32_t c_NarrowLobeSamples = 128;
			return size > 128 && (mip == 1 || mip == 2) ? c_NarrowLobeSamples : c_Samples;
		}

		SettingsSection MakeSection()
		{
			const RendererQualitySettings high = GetPreset(RendererQualityPreset::High);
			SettingsSection section;
			section.Id = std::string(c_SectionId);
			section.Title = "Graphics Quality";
			section.Category = "Rendering";
			// The cascades' sizes come from what High resolves to, so that the text follows the row.
			section.Description = fmt::format("The rendering quality of the project's games and of the editor's views and captures: the costly knobs every "
				"renderer draws with, as a preset or as Custom values. Medium keeps Strata 0.6.0's costs (its sample counts and resolutions); "
				"High, the default, adds more sun shadow filter taps, finer ambient occlusion, sharper sky reflections, "
				"full-resolution screen-space reflections and {}-texel sun shadow cascades below {} output rows, {}-texel ones from {} rows. "
				"Scenes keep their look on lights, Post Process and the sky; no setting renders below the output's resolution. Set it with "
				"project.setSettings; players may change it in games that offer graphics options, and StrataRuntime --quality for one run. "
				"While the preset is High, the default, exported games start with the preset that suits the player's graphics card (Low, "
				"Medium or High), and only cards with 15 GiB of memory or more start with global illumination; any other choice, also Custom with High's values, is what every player starts with.",
				ResolveShadowMapSize(high.ShadowResolution, c_HighResolutionRows - 1), c_HighResolutionRows,
				ResolveShadowMapSize(high.ShadowResolution, c_HighResolutionRows), c_HighResolutionRows);
			section.Scope = SettingsScope::Project;
			section.Version = c_SectionVersion;

			std::vector<std::string> presets;
			for (const PresetName& entry : c_PresetNames)
				presets.emplace_back(entry.Name);
			// The fields' titles and descriptions reach players too (a game's options menu lists them, Graphics::Options): they say
			// what an option changes and what it costs, never engine versions or where the editor shows them.
			section.Fields.push_back(EnumField("Preset", "Preset", "The quality preset: Low, Medium, High or Ultra sets every other option to its "
				"value; Custom uses the values chosen for them.", std::move(presets), "High"));
			std::vector<std::string> resolutions;
			for (const ResolutionName& entry : c_ResolutionNames)
				resolutions.emplace_back(entry.Name);
			// One field per knob, in the rows' order, each defaulting to High's value: choosing Custom from High changes nothing.
			section.Fields.push_back(EnumField("ShadowResolution", "Shadow resolution", "Texels each way of every sun shadow cascade: sharper sun "
				"shadows for more GPU memory and time. Auto: 2048 below 1440 output rows, 4096 from 1440 (about one texel per screen pixel at each "
				"cascade's far end); AutoFine: 4096 and 8192. Memory per view: cascades x size x size x 4 bytes (4 x 4096: 256 MiB).",
				std::move(resolutions), ShadowResolutionToString(high.ShadowResolution)));
			section.Fields.push_back(NumberField("ShadowCascades", "Shadow cascades", "Sun shadow cascades: fewer cost less GPU time and memory but "
				"spread the same texels over the shadow distance; a fifth one sharpens the shadows within about 1.5 m of the camera.",
				SettingsFieldType::Int, 1, RenderData::c_MaxCascades, high.ShadowCascades));
			section.Fields.push_back(EnumField("LocalShadowAtlasSize", "Point and spot shadow atlas", "Texels each way of the shadow atlas point and "
				"spot lights share: sharper shadows of those lights for more GPU memory (4096: 64 MiB per view).", SizeOptions(c_AtlasSizeOptions),
				std::to_string(high.LocalShadowAtlasSize)));
			section.Fields.push_back(EnumField("LocalShadowMaxTile", "Largest point and spot shadow tile", "The largest tile of the atlas a point or "
				"spot light's shadow gets (at most the atlas): tiles follow how large the light looks on screen, and larger ones are sharper.",
				SizeOptions(c_MaxTileOptions), std::to_string(high.LocalShadowMaxTile)));
			section.Fields.push_back(NumberField("MaxShadowedLocalLights", "Shadowed point and spot lights", "Point and spot lights that cast "
				"shadows in a view, those that matter most first (nearer, larger on screen, brighter); the others light without shadows. "
				"More cost more GPU time; the atlas holds at most about 37, 149 and 597 point lights at 2048, 4096 and 8192 texels.",
				SettingsFieldType::Int, 0, RenderData::c_MaxShadowedLocalLights, high.MaxShadowedLocalLights));
			section.Fields.push_back(NumberField("LocalShadowViewsPerFrame", "Point and spot shadow updates per frame", "Shadow views of point "
				"and spot lights drawn again per frame when lights or what they shine on move (a point light has six, a spot light one): more "
				"keep many moving lights' shadows current and fill a new view's shadows sooner, for more GPU time in such frames.",
				SettingsFieldType::Int, 1, c_MaxLocalShadowViewsPerFrame, high.LocalShadowViewsPerFrame));
			section.Fields.push_back(EnumField("LocalShadowSoftness", "Point and spot shadow softness", "How the edges of point and spot "
				"lights' shadows are softened: LightSize follows each light's bulb or flame size, sharp where a shadow touches what casts it and "
				"softer the farther it falls, as sunlight's are, for more GPU time where shadows are soft; Fixed blurs every edge alike by the "
				"light's own filter radius.", EnumOptions(c_LocalShadowFilterNames), LocalShadowFilterToString(high.LocalShadowSoftness)));
			section.Fields.push_back(NumberField("LODErrorPixels", "Level of detail error (pixels)", "Levels of detail are chosen so that their "
				"error spans at most this many pixels on screen: lower draws more triangles (0: full detail).", SettingsFieldType::Float, 0.0,
				c_MaxPixels, high.LODErrorPixels));
			section.Fields.push_back(NumberField("MinProjectedPixels", "Smallest drawn size (pixels)", "Meshes smaller on screen than this many "
				"pixels are not drawn: higher draws fewer (0: all).", SettingsFieldType::Float, 0.0, c_MaxPixels, high.MinProjectedPixels));
			section.Fields.push_back(EnumField("ShadowFilterQuality", "Shadow filter quality", "Taps of the sun's shadow edges where they are wider "
				"than a shadow texel and of soft point and spot lights' shadows, and half the taps of rect lights' soft shadows: more taps leave "
				"less grain in soft shadows for more GPU time (8, 16, 24 or 32).",
				SizeOptions(c_ShadowFilterTapOptions), std::to_string(high.ShadowFilterQuality)));
			section.Fields.push_back(NumberField("ContactShadows", "Contact shadows", "Steps of the sun's contact shadows, which ground small objects "
				"below the shadow map's detail: more steps find thinner contacts for more GPU time, but they can shimmer in motion, so no "
				"preset turns them on (0: off; 1 to 3 count as 4).",
				SettingsFieldType::Int, 0, c_MaxContactShadowSteps, high.ContactShadows));
			std::vector<std::string> occlusionLevels;
			for (const AmbientOcclusionName& entry : c_AmbientOcclusionNames)
				occlusionLevels.emplace_back(entry.Name);
			section.Fields.push_back(EnumField("AmbientOcclusionQuality", "Ambient occlusion quality", "Samples of the ambient occlusion that "
				"darkens creases and contacts, in scenes that use it: Low 1x4, Medium 2x6, High 3x8, Ultra 4x12 (slices x steps each side); more "
				"samples give smoother, truer occlusion for GPU time that grows about with their product.", std::move(occlusionLevels),
				AmbientOcclusionLevelToString(high.AmbientOcclusionQuality)));
			section.Fields.push_back(EnumField("EnvironmentResolution", "Sky reflection resolution", "Texels each way of each face of the sky's "
				"reflection map: 512 keeps mirror-like reflections of the sky sharp at high resolutions, for 12 MiB more GPU memory per view than "
				"256 (24 MiB under the physical atmosphere).", { "256", "512" }, std::to_string(high.EnvironmentResolution)));
			std::vector<std::string> reflectionModes;
			for (const ReflectionsName& entry : c_ReflectionsNames)
				reflectionModes.emplace_back(entry.Name);
			section.Fields.push_back(EnumField("Reflections", "Reflections", "How the reflections of scenes whose Post Process has Screen Space "
				"Reflections on are traced: Off draws none; Checkerboard reflects the screen at half resolution and needs TAA; Spatial and SpatialHigh "
				"reflect the screen at every pixel with or without TAA (32 and 48 steps), for more GPU time and about 105 MiB more GPU memory per view "
				"at 3840x2160; Traced and TracedHigh send rays through the scene, so that floors, water and metal also reflect what is not on the "
				"screen: Traced from surfaces up to roughness 0.5, TracedHigh from all, for about 100 MiB more than Spatial at 3840x2160 and the "
				"scene's ray tracing structures. With Global illumination at High instead of HighTraced, floors in rooms can come out darker with "
				"them. They need a graphics card that traces rays (others show Spatial and SpatialHigh); a game that started without ray "
				"tracing shows them from its next start.", std::move(reflectionModes), ReflectionsQualityToString(high.Reflections)));
			section.Fields.push_back(EnumField("MotionBlurQuality", "Motion blur samples", "Samples per pixel of the motion blur, in scenes that "
				"use it: more samples show less streak noise where things move fast, for more GPU time (Off: no motion blur).",
				EnumOptions(c_MotionBlurSamplesNames), MotionBlurSamplesToString(high.MotionBlurQuality)));
			section.Fields.push_back(EnumField("ReflectionProbeResolution", "Reflection probe resolution", "Texels each way of each face of the "
				"reflection probes' pictures: 256 keeps polished metal's reflections of nearby things sharp, for about 51 MiB more GPU memory per "
				"view that shows a probe (17 MiB at 128, 68 MiB at 256 for 16 probes) and more GPU time when a probe's picture is prepared.",
				{ "128", "256" }, std::to_string(high.ReflectionProbeResolution)));
			section.Fields.push_back(EnumField("PlanarReflections", "Planar reflections", "How many flat mirrors, still waters and polished "
				"floors show their whole reflection at once, in scenes that have them (Planar Reflection): one to four, the most important in "
				"view, drawn at half the view's size each way, or two at its full size (TwoFull), the sharpest. Each draws the scene once more: at 3840x2160 and half "
				"size the first takes about 300 MB of GPU memory and 1 ms on a large graphics card, every further one about 200 MB and 0.5 ms more. Off shows "
				"those surfaces with the other reflections they have. In the editor the active view shows them.",
				EnumOptions(c_PlanarReflectionsNames), PlanarReflectionsLevelToString(high.PlanarReflections)));
			section.Fields.push_back(EnumField("GlobalIllumination", "Global illumination", "Experimental. Bounce light and sky occlusion "
				"traced in the world around the camera, for scenes that turn it on: sunlit floors light the walls and colored surfaces tint "
				"their neighbors. Low traces a coarser, shorter field for about 39 MiB of GPU memory per view (rooms are much darker than at High), High a finer one for about 233 "
				"MiB and several milliseconds of GPU time at 3840x2160, Ultra (no preset's) adds probes twice as fine within about 5 m of the "
				"camera, from 3 m below it to 1.6 m above (slightly fewer blotches on near floors and walls, deeper contact shadows) for "
				"about 67 MiB and 2.9 ms more; Off draws none. LowTraced, HighTraced and UltraTraced are the same three with their rays "
				"traced against the scene itself, on graphics cards with ray tracing (on others they draw as Low, High and Ultra): brighter, "
				"truer rooms, bounce light from lamps and characters and less GPU time, for about 45 MiB more at HighTraced (only where the "
				"card traces) and the scene's ray tracing structures; light from the sun that turns or objects that move settles a little "
				"less smoothly. A game that started without ray tracing traces from its next start.", EnumOptions(c_GlobalIlluminationNames),
				GlobalIlluminationLevelToString(high.GlobalIllumination)));
			section.Fields.push_back(NumberField("EffectsDensity", "Effects density", "How many particles fire, smoke, sparks and dust make: 1 "
				"makes all of them, 0.5 (Low) half, which saves GPU time where effects fill the screen; thin smoke and fire look sparser. "
				"Bursts, such as an explosion's, keep their counts.",
				SettingsFieldType::Float, c_MinEffectsDensity, 1.0, high.EffectsDensity));
			// The players' rows: read under every preset.
			section.Fields.push_back(EnumField("AntiAliasing", "Anti-aliasing", "How jagged edges are smoothed: Scene uses the game's own method; "
				"Off is the sharpest and costs nothing; FXAA and Morphological smooth each frame on its own (Morphological keeps more texture "
				"detail); TAA also calms shimmer by blending earlier frames. Each costs a little GPU time.", EnumOptions(c_AntiAliasingChoiceNames),
				AntiAliasingChoiceToString(high.AntiAliasing)));
			section.Fields.push_back(EnumField("MotionBlur", "Motion blur", "Scene shows the game's motion blur where it uses it; Off never blurs "
				"what moves and saves its GPU time.", EnumOptions(c_SceneEffectChoiceNames), SceneEffectChoiceToString(high.MotionBlur)));
			section.Fields.push_back(EnumField("DepthOfField", "Depth of field", "Scene shows the depth of field of the game's cameras that use it; "
				"Off keeps every distance in focus and saves its GPU time.", EnumOptions(c_SceneEffectChoiceNames),
				SceneEffectChoiceToString(high.DepthOfField)));
			section.Fields.push_back(EnumField("FilmGrain", "Film grain", "Scene shows the game's film grain where it uses it; Off never adds "
				"grain.", EnumOptions(c_SceneEffectChoiceNames), SceneEffectChoiceToString(high.FilmGrain)));
			section.Fields.push_back(EnumField("ChromaticAberration", "Chromatic aberration", "Scene shows the color fringes toward the image's "
				"corners where the game uses them; Off never.", EnumOptions(c_SceneEffectChoiceNames), SceneEffectChoiceToString(high.ChromaticAberration)));
			return section;
		}

		RendererQualitySettings FromSectionValue(const nlohmann::json* value)
		{
			// The value's preset, else the section's default (High).
			if (!value)
				return Clamp(GetPreset(RendererQualityPreset::High));
			const RendererQualityPreset preset = ReadPreset(*value);
			RendererQualitySettings settings = GetPreset(preset);
			if (preset == RendererQualityPreset::Custom)
				ReadPresetRows(*value, settings);
			ReadPlayersRows(*value, settings);
			return Clamp(settings);
		}

		RendererQualitySettings FromEffectiveValue(const nlohmann::json& value)
		{
			RendererQualitySettings settings = GetPreset(ReadPreset(value));
			ReadPresetRows(value, settings);
			ReadPlayersRows(value, settings);
			return Clamp(settings);
		}

		nlohmann::json ToSectionValue(const RendererQualitySettings& settings)
		{
			return nlohmann::json {
				{ "Preset", PresetToString(settings.Preset) },
				{ "ShadowResolution", ShadowResolutionToString(settings.ShadowResolution) },
				{ "ShadowCascades", settings.ShadowCascades },
				{ "LocalShadowAtlasSize", std::to_string(settings.LocalShadowAtlasSize) },
				{ "LocalShadowMaxTile", std::to_string(settings.LocalShadowMaxTile) },
				{ "MaxShadowedLocalLights", settings.MaxShadowedLocalLights },
				{ "LocalShadowViewsPerFrame", settings.LocalShadowViewsPerFrame },
				{ "LocalShadowSoftness", LocalShadowFilterToString(settings.LocalShadowSoftness) },
				{ "LODErrorPixels", settings.LODErrorPixels },
				{ "MinProjectedPixels", settings.MinProjectedPixels },
				{ "ShadowFilterQuality", std::to_string(settings.ShadowFilterQuality) },
				{ "ContactShadows", settings.ContactShadows },
				{ "AmbientOcclusionQuality", AmbientOcclusionLevelToString(settings.AmbientOcclusionQuality) },
				{ "EnvironmentResolution", std::to_string(settings.EnvironmentResolution) },
				{ "Reflections", ReflectionsQualityToString(settings.Reflections) },
				{ "MotionBlurQuality", MotionBlurSamplesToString(settings.MotionBlurQuality) },
				{ "ReflectionProbeResolution", std::to_string(settings.ReflectionProbeResolution) },
				{ "PlanarReflections", PlanarReflectionsLevelToString(settings.PlanarReflections) },
				{ "GlobalIllumination", GlobalIlluminationLevelToString(settings.GlobalIllumination) },
				{ "EffectsDensity", settings.EffectsDensity },
				{ "AntiAliasing", AntiAliasingChoiceToString(settings.AntiAliasing) },
				{ "MotionBlur", SceneEffectChoiceToString(settings.MotionBlur) },
				{ "DepthOfField", SceneEffectChoiceToString(settings.DepthOfField) },
				{ "FilmGrain", SceneEffectChoiceToString(settings.FilmGrain) },
				{ "ChromaticAberration", SceneEffectChoiceToString(settings.ChromaticAberration) }
			};
		}

		const RendererQualitySettings& GetProjectQuality()
		{
			static const RendererQualitySettings s_WithoutProvider = GetPreset(RendererQualityPreset::Medium);
			struct Cache
			{
				bool Valid = false;
				uint64_t SettingsVersion = 0;
				RendererQualitySettings Quality;
			};
			static Cache s_Cache;
			const IProjectSettings* settings = EngineServices::Get<IProjectSettings>();
			if (!settings)
				return s_WithoutProvider;
			const uint64_t version = settings->GetVersion();
			if (s_Cache.Valid && s_Cache.SettingsVersion == version)
				return s_Cache.Quality;
			// The provider holds validated values only (a value its section refuses is not provided: the default applies).
			s_Cache.Quality = FromSectionValue(settings->FindSection(c_SectionId));
			s_Cache.Valid = true;
			s_Cache.SettingsVersion = version;
			return s_Cache.Quality;
		}

		std::span<const RowTraits> GetRowTraits()
		{
			return c_RowTraits;
		}

		const std::array<nlohmann::json, c_RendererQualityPresetCount>& GetPresetValues()
		{
			static const std::array<nlohmann::json, c_RendererQualityPresetCount> s_Values = []()
			{
				std::array<nlohmann::json, c_RendererQualityPresetCount> values;
				for (size_t index = 0; index < c_RendererQualityPresetCount; index++)
					values[index] = ToSectionValue(GetPreset(static_cast<RendererQualityPreset>(index)));
				return values;
			}();
			return s_Values;
		}

		OptionModel GetOptionModel(const SettingsSection& section)
		{
			OptionModel model;
			model.Section = &section;
			model.Rows = GetRowTraits();
			model.PresetValues = GetPresetValues().data();
			return model;
		}

		const RowTraits* FindRow(std::string_view field, const OptionModel& model)
		{
			for (const RowTraits& row : model.Rows)
			{
				if (EqualsIgnoringCase(row.Field, field))
					return &row;
			}
			return nullptr;
		}

		nlohmann::json Normalize(const nlohmann::json& value, const OptionModel& model)
		{
			nlohmann::json result = WithEveryField(value, model);
			const nlohmann::json* presetValue = FindNamedPresetValue(result, model);
			if (!presetValue)
				return result;
			// Under a named preset the rows that follow it are the preset's, whatever is stored for them.
			for (const RowTraits& row : model.Rows)
			{
				if (!row.FollowsPreset)
					continue;
				if (const nlohmann::json* member = JsonUtils::Find(*presetValue, row.Field))
					result[std::string(row.Field)] = *member;
			}
			return result;
		}

		nlohmann::json MakeCustomStart(const nlohmann::json& value, const OptionModel& model)
		{
			const nlohmann::json stored = WithEveryField(value, model);
			// Rows that hold the defaults or a preset's values were not tuned (nobody chose them, or a preset's look was the
			// start): Custom starts from the look in effect. Anything else is someone's tuning, kept.
			bool tuned = model.Section && !HaveSameFollowingRows(stored, model.Section->GetDefault(), model);
			if (model.PresetValues)
			{
				for (size_t index = 0; index < c_RendererQualityPresetCount; index++)
					tuned = tuned && !HaveSameFollowingRows(stored, model.PresetValues[index], model);
			}
			nlohmann::json result = tuned ? stored : Normalize(stored, model);
			result["Preset"] = PresetToString(RendererQualityPreset::Custom);
			return result;
		}

		nlohmann::json WithRays(const nlohmann::json& value, const OptionModel& model)
		{
			nlohmann::json result = Normalize(value, model);
			if (!model.Section || model.Section->Id != c_SectionId)
				return result;
			const RendererQualitySettings settings = FromEffectiveValue(result);
			if (!IsTracedReflections(settings.Reflections))
				result["Reflections"] = ReflectionsQualityToString(ReflectionsQuality::Traced);
			result["GlobalIllumination"] = GlobalIlluminationLevelToString(GetTracedGlobalIllumination(settings.GlobalIllumination));
			result["Preset"] = PresetToString(RendererQualityPreset::Custom);
			return result;
		}

		nlohmann::json WithoutRays(const nlohmann::json& value, const OptionModel& model)
		{
			nlohmann::json result = Normalize(value, model);
			if (!model.Section || model.Section->Id != c_SectionId)
				return result;
			if (!UsesRays(FromEffectiveValue(result)))
				return result;
			for (size_t index = 0; model.PresetValues && index < c_RendererQualityPresetCount; index++)
			{
				// The rows the presets leave alone stay as they are now.
				nlohmann::json preset = result;
				preset["Preset"] = PresetToString(static_cast<RendererQualityPreset>(index));
				if (HaveSameFollowingRows(result, WithRays(preset, model), model))
					return Normalize(preset, model);
			}
			const RendererQualitySettings settings = FromEffectiveValue(result);
			result["Reflections"] = ReflectionsQualityToString(GetReflectionsWithoutRays(settings.Reflections));
			result["GlobalIllumination"] = GlobalIlluminationLevelToString(GetMarchedGlobalIllumination(settings.GlobalIllumination));
			return result;
		}

	}

}
