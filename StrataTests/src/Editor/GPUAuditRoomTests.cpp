#include "Editor/ProbeBake.h"
#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureFormat.h"

#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The rooms of wave 10's game-making audits (GIScenes' BuildRuin and BuildPuzzleRoom), each with the probe Fit to Room fits and
// baked as lighting.bakeProbes bakes it, against the triangle tracer (Docs/DeveloperGuide.md, "Global illumination": Measures
// and references): the field alone (the gi view), and the diffuse light the lit image takes with GI on and with GI off (the
// probe's), from 3.5 m and from 11.5 m. The bounds hold what 0.9.0 measures (gate line 9, research/gi-wave10.md section 6, is
// wave 10's goal: every wall within one stop of the reference and of GI off, floors at least half). Here, in the editor's tests,
// because the bake is the editor's (ProbeBake); the suite is the GI reference cases' (GPU.SceneRenderer.GlobalIlluminationReference),
// so a run of that suite links the editor's core and bakes probes.

namespace
{

	constexpr float c_AuditPreExposure = 1.0f / 8192.0f;
	constexpr glm::uvec2 c_AuditSize { 960, 540 };
	constexpr uint32_t c_AuditBakes = 3; // Bake 2 is within 0.02 EV of the result, bakes 3-4 change nothing (the plan's critique)
	constexpr uint32_t c_AuditPaths = 4096;
	// The diffuse view's share of a dielectric's light: the rest (F0 0.04) is the specular's.
	constexpr float c_DiffuseShare = 0.96f;

	float Luminance(const glm::vec3& color)
	{
		return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	}

	SceneRendererSpecification AuditSpecification()
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.GlobalIllumination = GlobalIlluminationLevel::High;
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0;
		specification.GlobalIllumination.BounceGain = 1.0f;
		return specification;
	}

	// An equirectangular capture (RGBA16F with its levels, as the reflection probe tests make them) of linear RGB floats.
	Ref<Texture> CreateCapture(const std::vector<float>& rgb, uint32_t width, uint32_t height)
	{
		REQUIRE(rgb.size() == static_cast<size_t>(width) * height * 3);
		TextureMip level0;
		level0.Width = width;
		level0.Height = height;
		level0.Data.resize(static_cast<size_t>(width) * height * 8);
		for (size_t texel = 0; texel < static_cast<size_t>(width) * height; texel++)
		{
			const uint16_t value[4] = { glm::packHalf1x16(rgb[texel * 3]), glm::packHalf1x16(rgb[texel * 3 + 1]), glm::packHalf1x16(rgb[texel * 3 + 2]),
				glm::packHalf1x16(1.0f) };
			std::memcpy(level0.Data.data() + texel * sizeof(value), value, sizeof(value));
		}
		std::vector<TextureMip> mips = { level0 };
		REQUIRE(TextureUtils::GenerateMips(mips, TextureFormat::RGBA16F, false));
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Wrap = TextureWrap::Clamp;
		specification.DebugName = "AuditProbeCapture";
		Ref<Texture> texture = Texture::Create(specification, std::move(mips));
		REQUIRE(texture);
		return texture;
	}

	// What lighting.bakeProbes does for one probe (EditorLightingCommands.cpp): six views from its place, rendered by a renderer
	// of SceneRendererSpecification::ForBake at ProbeBake::ChoosePreExposure until nothing is pending, put together into its
	// equirectangular capture (ProbeBake::AssembleEquirect); `bakes` times, each seeing the capture before it.
	void BakeProbe(Scene& scene, SceneTestAssets& assets, Entity probe, uint32_t bakes)
	{
		const glm::vec3 position = glm::vec3(scene.GetWorldTransform(probe)[3]);
		const float preExposure = ProbeBake::ChoosePreExposure(scene);
		for (uint32_t bake = 0; bake < bakes; bake++)
		{
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(SceneRendererSpecification::ForBake());
			renderer->SetViewportSize(ProbeBake::c_FaceSize, ProbeBake::c_FaceSize);
			SceneRenderOptions options;
			options.HDROutput = true;
			options.PreExposure = preExposure;
			options.ProbeCapture = true;
			std::array<std::vector<float>, 6> faces;
			for (uint32_t face = 0; face < 6; face++)
			{
				const SceneCamera camera = ProbeBake::GetFaceCamera(position, face);
				bool complete = false;
				for (uint32_t frame = 0; frame < 8 && !complete; frame++)
				{
					REQUIRE(renderer->Render(scene, camera, nullptr, options));
					const SceneRendererStats& stats = renderer->GetStats();
					complete = stats.PendingAssets == 0 && stats.DeferredProxies == 0 && stats.LocalShadowViewsPending == 0 && stats.ReflectionProbesPending == 0;
				}
				REQUIRE(complete);
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
				REQUIRE(image.Width == ProbeBake::c_FaceSize);
				REQUIRE(image.Height == ProbeBake::c_FaceSize);
				faces[face].resize(static_cast<size_t>(image.Width) * image.Height * 3);
				for (uint32_t y = 0; y < image.Height; y++)
				{
					for (uint32_t x = 0; x < image.Width; x++)
					{
						const glm::vec4 texel = ReadHalfTexel(image, x, y);
						const size_t index = (static_cast<size_t>(y) * image.Width + x) * 3;
						faces[face][index] = texel.r;
						faces[face][index + 1] = texel.g;
						faces[face][index + 2] = texel.b;
					}
				}
			}
			renderer.reset();
			Renderer::GetDeferredReleases().Collect();
			const std::vector<float> equirect = ProbeBake::AssembleEquirect(faces, 1.0f / preExposure);
			const AssetHandle capture = assets.Add(CreateCapture(equirect, ProbeBake::c_CaptureWidth, ProbeBake::c_CaptureHeight), "Capture");
			probe.GetComponent<ReflectionProbeComponent>().Capture = capture;
			scene.GetRegistry().patch<ReflectionProbeComponent>(probe);
		}
	}

	void SetGlobalIllumination(Scene& scene, bool asked)
	{
		GetPostProcess(scene).GlobalIllumination = asked;
		auto view = scene.GetRegistry().view<PostProcessComponent>();
		scene.GetRegistry().patch<PostProcessComponent>(view.front());
	}

	// The points of the room's inside faces, 0.5 m apart and 0.25 m in from their edges, where the tracer finds the face (not in
	// the window or the doorway).
	struct AuditPoint
	{
		const char* Face = "";
		TracePoint Point;
		glm::vec3 Albedo { 0.0f };
		bool Sunlit = false;
	};

	std::vector<AuditPoint> GetAuditPoints(const TriangleTracer& tracer, const AuditRoom& room)
	{
		struct Face
		{
			const char* Name;
			int Axis;
			bool AtMaximum;
		};
		const Face faces[] = { { "north wall", 2, false }, { "south wall", 2, true }, { "west wall", 0, false }, { "east wall", 0, true },
			{ "floor", 1, false }, { "ceiling", 1, true } };
		constexpr float c_Spacing = 0.5f;
		constexpr float c_Inset = 0.25f;
		std::vector<AuditPoint> points;
		for (const Face& face : faces)
		{
			const int first = face.Axis == 0 ? 1 : 0;
			const int second = face.Axis == 2 ? 1 : 2;
			glm::vec3 normal(0.0f);
			normal[face.Axis] = face.AtMaximum ? -1.0f : 1.0f;
			const int firstCount = static_cast<int>((room.Maximum[first] - room.Minimum[first] - 2.0f * c_Inset) / c_Spacing + 1e-3f);
			const int secondCount = static_cast<int>((room.Maximum[second] - room.Minimum[second] - 2.0f * c_Inset) / c_Spacing + 1e-3f);
			for (int i = 0; i <= firstCount; i++)
			{
				for (int j = 0; j <= secondCount; j++)
				{
					glm::vec3 point(0.0f);
					point[face.Axis] = face.AtMaximum ? room.Maximum[face.Axis] : room.Minimum[face.Axis];
					point[first] = room.Minimum[first] + c_Inset + c_Spacing * static_cast<float>(i);
					point[second] = room.Minimum[second] + c_Inset + c_Spacing * static_cast<float>(j);
					const TracePoint traced { point, normal };
					const std::optional<TraceHit> surface = tracer.FindSurface(traced);
					if (surface)
						points.push_back({ face.Name, traced, surface->Albedo, tracer.IsSunlit(traced) });
				}
			}
		}
		return points;
	}

	enum class AuditLight : uint8_t
	{
		Field = 0, // The gi view: the field alone (today's light beyond its reach)
		GIOn,      // The diffuse view over the albedo, the scene asking for GI: what the lit image takes
		GIOff      // The same without GI: the fitted probe's light
	};
	constexpr const char* c_AuditLightNames[] = { "field", "GI on", "GI off" };

	struct AuditMeasure
	{
		std::string Text;
		// Per light, per camera (near, far): every face's ratios together, and the walls' and the floor's.
		std::vector<float> All[3][2];
		std::vector<float> Walls[3][2];
		std::vector<float> Floor[3][2];
	};

	AuditMeasure MeasureAuditRoom(Scene& scene, SceneTestAssets& assets, const AuditRoom& room, const std::string& roomName)
	{
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		const std::vector<AuditPoint> points = GetAuditPoints(*tracer, room);
		REQUIRE(points.size() >= 100);
		REQUIRE(room.Probe);
		BakeProbe(scene, assets, room.Probe, c_AuditBakes);

		const SceneCamera cameras[2] = { MeasureCamera(room.NearCamera, room.CameraTarget, 70.0f, c_AuditSize),
			MeasureCamera(room.FarCamera, room.CameraTarget, 70.0f, c_AuditSize) };
		// values[light][camera][point]: the reading, when the view shows the point.
		std::vector<std::optional<glm::vec3>> values[3][2];
		for (uint32_t light = 0; light < 3; light++)
		{
			SetGlobalIllumination(scene, light != static_cast<uint32_t>(AuditLight::GIOff));
			SceneRenderOptions options;
			options.LightingView = light == static_cast<uint32_t>(AuditLight::Field) ? SceneLightingView::GlobalIllumination : SceneLightingView::Diffuse;
			options.HDROutput = true;
			options.PreExposure = c_AuditPreExposure;
			for (uint32_t camera = 0; camera < 2; camera++)
			{
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(AuditSpecification());
				renderer->SetViewportSize(c_AuditSize.x, c_AuditSize.y);
				const MeasuredView view = RenderMeasuredView(*renderer, scene, cameras[camera], options, RenderData::c_GIMaxSettleFrames + 4);
				REQUIRE(renderer->GetStats().GlobalIllumination == (light != static_cast<uint32_t>(AuditLight::GIOff)));
				renderer.reset();
				Renderer::GetDeferredReleases().Collect();
				for (const AuditPoint& point : points)
					values[light][camera].push_back(view.Read(point.Point.Point, point.Point.Normal));
			}
		}
		SetGlobalIllumination(scene, false);

		// The reference where some view shows the point.
		std::vector<size_t> shown;
		for (size_t index = 0; index < points.size(); index++)
		{
			bool any = false;
			for (uint32_t light = 0; light < 3; light++)
				any = any || values[light][0][index].has_value() || values[light][1][index].has_value();
			if (any)
				shown.push_back(index);
		}
		std::vector<TracePoint> traced;
		for (const size_t index : shown)
			traced.push_back(points[index].Point);
		const std::vector<glm::vec3> references = tracer->TraceAll(traced, TriangleTracer::c_EveryBounce, c_AuditPaths, 1);

		AuditMeasure measure;
		measure.Text = fmt::format("{}: {} points of {} triangles, {} shown, the probe baked {} times", roomName, points.size(), tracer->GetTriangleCount(),
			shown.size(), c_AuditBakes);
		const char* faceNames[] = { "north wall", "south wall", "west wall", "east wall", "floor", "ceiling" };
		for (uint32_t light = 0; light < 3; light++)
		{
			for (uint32_t camera = 0; camera < 2; camera++)
			{
				std::vector<float> byFace[6];
				for (size_t entry = 0; entry < shown.size(); entry++)
				{
					const size_t index = shown[entry];
					const AuditPoint& point = points[index];
					const std::optional<glm::vec3>& value = values[light][camera][index];
					const float reference = Luminance(references[entry]);
					// The diffuse view holds the sun's direct light where it falls, and the albedo: the light is the view over the albedo.
					if (!value || !(reference > 0.0f) || (light != static_cast<uint32_t>(AuditLight::Field) && point.Sunlit))
						continue;
					const glm::vec3 light3 = light == static_cast<uint32_t>(AuditLight::Field)
						? *value
						: *value / (c_DiffuseShare * glm::max(point.Albedo, glm::vec3(1e-3f)));
					const float ratio = Luminance(light3) / reference;
					for (size_t face = 0; face < 6; face++)
					{
						if (std::string(point.Face) == faceNames[face])
							byFace[face].push_back(ratio);
					}
					measure.All[light][camera].push_back(ratio);
					if (std::string(point.Face).ends_with("wall"))
						measure.Walls[light][camera].push_back(ratio);
					else if (std::string(point.Face) == "floor")
						measure.Floor[light][camera].push_back(ratio);
				}
				measure.Text += fmt::format("\n{}, from {} m:", c_AuditLightNames[light], camera == 0 ? "3.5" : "11.5");
				for (size_t face = 0; face < 6; face++)
				{
					if (!byFace[face].empty())
						measure.Text += "\n  " + FormatRatioStatistics(faceNames[face], GetRatioStatistics(byFace[face]));
				}
				measure.Text += "\n  " + FormatRatioStatistics("walls", GetRatioStatistics(measure.Walls[light][camera]));
			}
		}
		// The reference itself, per face: its median over the points some view shows, sunlit ones left out.
		measure.Text += "\nthe reference's median E / pi:";
		for (const char* face : faceNames)
		{
			std::vector<float> nits;
			for (size_t entry = 0; entry < shown.size(); entry++)
			{
				if (std::string(points[shown[entry]].Face) == face && !points[shown[entry]].Sunlit)
					nits.push_back(Luminance(references[entry]));
			}
			if (!nits.empty())
			{
				std::nth_element(nits.begin(), nits.begin() + static_cast<std::ptrdiff_t>(nits.size() / 2), nits.end());
				measure.Text += fmt::format(" {} {:.1f} nits,", face, nits[nits.size() / 2]);
			}
		}
		return measure;
	}

	// The reference's light at points of space (E / pi on each axis' side, every bounce), for the characters' measures.
	std::string DescribeReferenceAt(const TriangleTracer& tracer, const std::string& name, const glm::vec3& position)
	{
		const glm::vec3 normals[] = { { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } };
		std::vector<TracePoint> points;
		for (const glm::vec3& normal : normals)
			points.push_back({ position, normal });
		const std::vector<glm::vec3> values = tracer.TraceAll(points, TriangleTracer::c_EveryBounce, 16384, 101);
		return fmt::format("\n{} at ({:.2f}, {:.2f}, {:.2f}): E / pi toward +x {:.1f}, -x {:.1f}, +z {:.1f}, -z {:.1f}, up {:.1f} nits", name, position.x,
			position.y, position.z, Luminance(values[0]), Luminance(values[1]), Luminance(values[2]), Luminance(values[3]), Luminance(values[4]));
	}

	// A character's stand-in in an audit room: a gray dielectric sphere (the knight's and the skeletons' armor) whose sides the
	// camera sees, measured as MeasureAuditRoom measures the room's faces, and its specular light, GI on and off. A static sphere,
	// voxelized from its triangles: the audit's characters are skinned and move, which the moving measure (MeasureMovingCharacter)
	// stands in for with the sphere kept in the dynamic layer (a box); skinned meshes themselves are not measured.
	struct CharacterMeasure
	{
		std::vector<float> Ratios[3]; // Per AuditLight: the shaded points' E / pi over the reference's
		float Specular[2] {};         // The specular view's mean luminance over the sphere's pixels, GI off and on
		size_t SpecularPixels[2] {};  // And over how many pixels, GI off and on
		std::string Text;
	};

	constexpr float c_CharacterRadius = 0.4f;
	constexpr glm::vec3 c_CharacterAlbedo { 0.5f };

	Entity AddCharacter(Scene& scene, SceneTestAssets& assets, const glm::vec3& center)
	{
		MaterialProperties armor;
		armor.BaseColor = glm::vec4(c_CharacterAlbedo, 1.0f);
		armor.Roughness = 0.35f;
		armor.Metallic = 0.0f;
		// The built-in sphere's radius is 0.5.
		Entity sphere = AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(armor), center, "Character");
		sphere.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f * c_CharacterRadius);
		scene.MarkTransformChanged(sphere);
		return sphere;
	}

	// The sphere's points within 70 degrees of the camera's side, every 20 degrees, that the sun does not reach.
	std::vector<TracePoint> GetCharacterPoints(const TriangleTracer& tracer, const glm::vec3& center, const glm::vec3& cameraPosition)
	{
		const glm::vec3 toCamera = glm::normalize(cameraPosition - center);
		std::vector<TracePoint> points;
		for (int pitch = -20; pitch <= 60; pitch += 20)
		{
			for (int yaw = -180; yaw < 180; yaw += 20)
			{
				const float p = glm::radians(static_cast<float>(pitch));
				const float y = glm::radians(static_cast<float>(yaw));
				const glm::vec3 normal(std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y));
				if (glm::dot(normal, toCamera) < std::cos(glm::radians(70.0f)))
					continue;
				const TracePoint point { center + c_CharacterRadius * normal, normal };
				if (!tracer.IsSunlit(point))
					points.push_back(point);
			}
		}
		REQUIRE(points.size() >= 8);
		return points;
	}

	// The sphere at `center` from `cameraPosition` (GetCharacterPoints) against the tracer with every bounce, in the three
	// lights; and its specular. The room's probe is baked.
	CharacterMeasure MeasureCharacter(Scene& scene, const TriangleTracer& tracer, const std::string& name, const glm::vec3& center,
		const glm::vec3& cameraPosition)
	{
		const std::vector<TracePoint> points = GetCharacterPoints(tracer, center, cameraPosition);
		const std::vector<glm::vec3> references = tracer.TraceAll(points, TriangleTracer::c_EveryBounce, c_AuditPaths, 7);
		const SceneCamera camera = MeasureCamera(cameraPosition, center, 40.0f, c_AuditSize);
		CharacterMeasure measure;
		measure.Text = fmt::format("\n{} ({:.1f}, {:.1f}, {:.1f}), {} points:", name, center.x, center.y, center.z, points.size());
		for (uint32_t light = 0; light < 3; light++)
		{
			SetGlobalIllumination(scene, light != static_cast<uint32_t>(AuditLight::GIOff));
			SceneRenderOptions options;
			options.LightingView = light == static_cast<uint32_t>(AuditLight::Field) ? SceneLightingView::GlobalIllumination : SceneLightingView::Diffuse;
			options.HDROutput = true;
			options.PreExposure = c_AuditPreExposure;
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(AuditSpecification());
			renderer->SetViewportSize(c_AuditSize.x, c_AuditSize.y);
			const MeasuredView view = RenderMeasuredView(*renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames + 4);
			for (size_t index = 0; index < points.size(); index++)
			{
				const std::optional<glm::vec3> value = view.Read(points[index].Point, points[index].Normal);
				const float reference = Luminance(references[index]);
				if (!value || !(reference > 0.0f))
					continue;
				const glm::vec3 light3 = light == static_cast<uint32_t>(AuditLight::Field) ? *value : *value / (c_DiffuseShare * c_CharacterAlbedo);
				measure.Ratios[light].push_back(Luminance(light3) / reference);
			}
			measure.Text += "\n  " + FormatRatioStatistics(c_AuditLightNames[light], GetRatioStatistics(measure.Ratios[light]));
			if (light != static_cast<uint32_t>(AuditLight::Field))
			{
				// The specular view of the same frames, over the pixels that show the sphere.
				options.LightingView = SceneLightingView::Specular;
				const MeasuredView specular = RenderMeasuredView(*renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames + 4);
				float sum = 0.0f;
				size_t pixels = 0;
				for (uint32_t y = 0; y < specular.Image.Height; y++)
				{
					for (uint32_t x = 0; x < specular.Image.Width; x++)
					{
						const std::optional<glm::vec3>& position = specular.Positions[static_cast<size_t>(y) * specular.Image.Width + x];
						if (!position || glm::distance(*position, center) > c_CharacterRadius + 0.02f)
							continue;
						sum += Luminance(glm::vec3(ReadHalfTexel(specular.Image, x, y))) / specular.PreExposure;
						pixels++;
					}
				}
				const size_t on = light == static_cast<uint32_t>(AuditLight::GIOn) ? 1 : 0;
				measure.Specular[on] = pixels > 0 ? sum / static_cast<float>(pixels) : 0.0f;
				measure.SpecularPixels[on] = pixels;
			}
			renderer.reset();
			Renderer::GetDeferredReleases().Collect();
		}
		SetGlobalIllumination(scene, false);
		measure.Text += fmt::format("\n  specular: GI on {:.1f} nits over {} pixels, off {:.1f} over {}", measure.Specular[1], measure.SpecularPixels[1],
			measure.Specular[0], measure.SpecularPixels[0]);
		return measure;
	}

	// The diffuse light with GI on (as MeasureCharacter's GIOn) of `character`, a sphere at `center`, while it moves: settled at rest,
	// then stepped c_CharacterStep along x and back every frame of c_CharacterFrameSeconds for c_CharacterMovingFrames frames, so
	// it stays in the dynamic layer (as an oriented box, its static voxels faded out) with its probes' histories short; read in the
	// last frame, where it stands at `center` again. The ratios against the tracer's light at rest.
	constexpr float c_CharacterStep = 0.01f;
	constexpr float c_CharacterFrameSeconds = 1.0f / 60.0f;
	constexpr uint32_t c_CharacterMovingFrames = 40; // Two thirds of a second: past c_GIMoverFadeSeconds and the histories' turn

	std::vector<float> MeasureMovingCharacter(Scene& scene, const TriangleTracer& tracer, Entity character, const glm::vec3& center,
		const glm::vec3& cameraPosition, std::string& text)
	{
		const std::vector<TracePoint> points = GetCharacterPoints(tracer, center, cameraPosition);
		const std::vector<glm::vec3> references = tracer.TraceAll(points, TriangleTracer::c_EveryBounce, c_AuditPaths, 7);
		const SceneCamera camera = MeasureCamera(cameraPosition, center, 40.0f, c_AuditSize);
		SetGlobalIllumination(scene, true);
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Diffuse;
		options.HDROutput = true;
		options.PreExposure = c_AuditPreExposure;
		options.AdaptationSeconds = c_CharacterFrameSeconds;
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(AuditSpecification());
		renderer->SetViewportSize(c_AuditSize.x, c_AuditSize.y);
		RenderMeasuredView(*renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames + 4);
		static_assert(c_CharacterMovingFrames % 2 == 0, "the last frame puts the sphere back at its center");
		for (uint32_t frame = 1; frame <= c_CharacterMovingFrames; frame++)
		{
			character.GetComponent<TransformComponent>().Translation = center + glm::vec3(frame % 2 == 1 ? c_CharacterStep : 0.0f, 0.0f, 0.0f);
			character.MarkModified<TransformComponent>();
			REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
		}
		CHECK(renderer->GetStats().GIMovingProxies >= 1);
		MeasuredView view;
		view.Camera = camera;
		view.PreExposure = c_AuditPreExposure;
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), view.Image));
		REQUIRE(view.Image.Format == nvrhi::Format::RGBA16_FLOAT);
		view.Positions = ReadRelativePositions(*renderer, camera);
		for (std::optional<glm::vec3>& position : view.Positions)
		{
			if (position)
				*position += camera.Position;
		}
		std::vector<float> ratios;
		for (size_t index = 0; index < points.size(); index++)
		{
			const std::optional<glm::vec3> value = view.Read(points[index].Point, points[index].Normal);
			const float reference = Luminance(references[index]);
			if (value && reference > 0.0f)
				ratios.push_back(Luminance(*value / (c_DiffuseShare * c_CharacterAlbedo)) / reference);
		}
		renderer.reset();
		Renderer::GetDeferredReleases().Collect();
		SetGlobalIllumination(scene, false);
		text += "\n  " + FormatRatioStatistics("GI on, moving", GetRatioStatistics(ratios));
		return ratios;
	}

}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationReference")
{
	TEST_CASE("The audit rooms with their fitted probes against the triangle tracer")
	{
		// Each room's walls (the far one from 3.5 m; it, and the side walls beyond, from 11.5 m) and floor, in the three lights.
		// With the bent merge (GI-2) GI on reads the walls at 0.51 (the ruin) and 0.57 (Room 1) of the reference from 3.5 m and the
		// floors at 0.55 and 0.57 (0.35, 0.34, 0.23 and 0.24 with 0.9.0's straight merge), and the probe baked without GI at twice
		// and four times the reference, so GI on and off are still 2 and 2.8 stops apart (gate line 9 asks within one stop of the
		// reference and of GI off); from 11.5 m the far wall lies beyond High's field (7.5 m at full weight and a 2 m fade around
		// the camera), so GI on there is the probe's light. The floor in the field alone (the gi view) from 3.5 m reads 0.54 in the
		// ruin and 0.56 in Room 1 (0.33 and 0.24 before). The minimums are about 0.9 of the measures.
		struct Bounds
		{
			float MinNearWalls;    // GI on from 3.5 m: the walls' median ratio at least
			float MinNearFloor;    // and the floor's
			float MinFieldFloor;   // The field from 3.5 m (the gi view): the floor's median at least
			float MaxFarWalls;     // GI on from 11.5 m: the walls' median at most
			float ProbeWalls[2];   // GI off from 3.5 m: the walls' median within
		};
		const auto check = [](const AuditMeasure& measure, const Bounds& bounds)
		{
			constexpr uint32_t on = static_cast<uint32_t>(AuditLight::GIOn);
			constexpr uint32_t off = static_cast<uint32_t>(AuditLight::GIOff);
			const RatioStatistics nearWalls = GetRatioStatistics(measure.Walls[on][0]);
			const RatioStatistics nearFloor = GetRatioStatistics(measure.Floor[on][0]);
			const RatioStatistics fieldFloor = GetRatioStatistics(measure.Floor[static_cast<uint32_t>(AuditLight::Field)][0]);
			const RatioStatistics farWalls = GetRatioStatistics(measure.Walls[on][1]);
			const RatioStatistics probeWalls = GetRatioStatistics(measure.Walls[off][0]);
			CHECK(nearWalls.Count >= 100);
			CHECK(nearFloor.Count >= 20);
			CHECK(farWalls.Count >= 100);
			CHECK(nearWalls.Median >= bounds.MinNearWalls);
			CHECK(nearFloor.Median >= bounds.MinNearFloor);
			CHECK(fieldFloor.Count >= 20);
			CHECK(fieldFloor.Median >= bounds.MinFieldFloor);
			CHECK(farWalls.Median <= bounds.MaxFarWalls);
			CHECK(probeWalls.Median >= bounds.ProbeWalls[0]);
			CHECK(probeWalls.Median <= bounds.ProbeWalls[1]);
		};
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string text;
		{
			SceneTestAssets assets;
			Scene scene;
			const AuditRoom room = BuildRuin(scene, assets);
			const AuditMeasure measure = MeasureAuditRoom(scene, assets, room, "the ruin");
			text += measure.Text;
			std::string error;
			const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
			REQUIRE(tracer.has_value());
			// GI-1's measures of the characters (the plan): the reference where they stand, for the field's irradiance there.
			text += DescribeReferenceAt(*tracer, "a skeleton inside the ruin (Skeleton (2))", { -3.0f, 1.0f, -22.0f });
			text += DescribeReferenceAt(*tracer, "the knight at its start, outside", { 0.0f, 1.0f, 8.0f });
			check(measure, { 0.46f, 0.49f, 0.48f, 2.3f, { 1.75f, 2.15f } });
		}
		{
			SceneTestAssets assets;
			Scene scene;
			const AuditRoom room = BuildPuzzleRoom(scene, assets);
			const AuditMeasure measure = MeasureAuditRoom(scene, assets, room, "\nthe puzzle's Room 1");
			text += measure.Text;
			check(measure, { 0.51f, 0.51f, 0.50f, 5.0f, { 3.65f, 4.45f } });
		}
		MESSAGE(text);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The ruin's characters' places against the triangle tracer, at rest and moving, and their specular with GI on and off")
	{
		// The plan's measures of the action audit's characters (shots 08, 11 and 12): a character where the knight stood in shot
		// 11 and where Skeleton (2) stands, each a gray sphere 1 m up (a chest), from a camera inside the ruin. The goal is the
		// characters at least half the reference with GI on, and their specular with GI on within a stop of GI off's. (The
		// floor slab's measure is the audit rooms' case's.) The field's light comes from the merge, which reads the ruin's sky
		// through its doorway and window; the never-black floor leaves it as it was.
		// Measured (medians against the tracer): the knight's place 0.76 in the field, 0.75 with GI on and 0.88 with GI off; the
		// skeleton's 0.55, 0.54 and 1.75 (with 0.9.0's straight merge 0.36, 0.35 and 0.28, 0.27: GI-2's bent merge). Each is
		// bounded at about 0.9 of its own measure.
		// Moving (MeasureMovingCharacter: the sphere in the dynamic layer, an oriented box, as a walking character is; the
		// audit's are skinned, which this does not measure): the knight's place 0.69 and the skeleton's 0.53 with GI on (0.32 and
		// 0.27 before), so the movers' boxes take 0.06 of the reference from "characters dark" at the knight's place and 0.01 at
		// the skeleton's (GI-3's movers' shapes); bounded at about 0.9 of the measure.
		// The specular: GI changes none today (the forward join keeps the specular light, Scene/Forward.frag.slang), so GI on
		// over GI off is 1.00 at both places (30.3 and 19.1 nits) by design: c_MaxSpecularChange guards later joins (a stop is
		// the plan's line; a few percent shows a change long before it).
		constexpr float c_MinKnight = 0.67f;
		constexpr float c_MinSkeleton = 0.49f;
		constexpr float c_MinKnightMoving = 0.62f;
		constexpr float c_MinSkeletonMoving = 0.48f;
		constexpr float c_MaxSpecularChange = 0.03f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		const AuditRoom room = BuildRuin(scene, assets);
		const glm::vec3 knight(1.0f, 1.0f, -19.5f);
		const glm::vec3 skeleton(-3.0f, 1.0f, -22.0f);
		const glm::vec3 knightCamera(2.6f, 1.6f, -17.2f);
		const glm::vec3 skeletonCamera(-1.4f, 1.6f, -19.7f);
		const Entity knightEntity = AddCharacter(scene, assets, knight);
		const Entity skeletonEntity = AddCharacter(scene, assets, skeleton);
		REQUIRE(room.Probe);
		BakeProbe(scene, assets, room.Probe, c_AuditBakes);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		std::string text = "the ruin's characters' places:";
		const CharacterMeasure measures[] = { MeasureCharacter(scene, *tracer, "the knight's place in shot 11", knight, knightCamera),
			MeasureCharacter(scene, *tracer, "Skeleton (2)'s place", skeleton, skeletonCamera) };
		for (const CharacterMeasure& measure : measures)
			text += measure.Text;
		text += "\nthe knight's place, moving:";
		const RatioStatistics knightMoving = GetRatioStatistics(MeasureMovingCharacter(scene, *tracer, knightEntity, knight, knightCamera, text));
		text += "\nSkeleton (2)'s place, moving:";
		const RatioStatistics skeletonMoving = GetRatioStatistics(MeasureMovingCharacter(scene, *tracer, skeletonEntity, skeleton, skeletonCamera, text));
		MESSAGE(text);
		const float minimums[] = { c_MinKnight, c_MinSkeleton };
		for (size_t index = 0; index < 2; index++)
		{
			const CharacterMeasure& measure = measures[index];
			const RatioStatistics on = GetRatioStatistics(measure.Ratios[static_cast<uint32_t>(AuditLight::GIOn)]);
			CHECK(on.Count >= 8);
			CHECK(on.Median >= minimums[index]);
			CHECK(measure.SpecularPixels[0] >= 1000);
			CHECK(measure.SpecularPixels[1] >= 1000);
			REQUIRE(measure.Specular[0] > 0.0f);
			REQUIRE(measure.Specular[1] > 0.0f);
			CHECK(std::abs(measure.Specular[1] / measure.Specular[0] - 1.0f) <= c_MaxSpecularChange);
		}
		CHECK(knightMoving.Count >= 8);
		CHECK(skeletonMoving.Count >= 8);
		CHECK(knightMoving.Median >= c_MinKnightMoving);
		CHECK(skeletonMoving.Median >= c_MinSkeletonMoving);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
