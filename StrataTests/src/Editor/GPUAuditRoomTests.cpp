#include "Editor/AuditProbeBake.h"
#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>
#include <spdlog/fmt/ranges.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The rooms of wave 10's game-making audits (GIScenes' BuildRuin and BuildPuzzleRoom), each with the probe Fit to Room fits and
// baked as lighting.bakeProbes bakes it, against the triangle tracer (Docs/DeveloperGuide.md, "Global illumination": Measures
// and references): the field alone (the gi view), and the diffuse light the lit image takes with GI on and with GI off (the
// probe's), from 3.5 m and from 11.5 m. The bounds with GI on hold what 0.9.0 measures (gate line 9, research/gi-wave10.md
// section 6, is wave 10's goal: every wall within one stop of the reference and of GI off, floors at least half), those with GI
// off what 0.11's light by place does. Here, in the editor's tests,
// because the bake is the editor's (ProbeBake); the suite is the GI reference cases' (GPU.SceneRenderer.GlobalIlluminationReference),
// so a run of that suite links the editor's core and bakes probes.

namespace
{

	constexpr float c_AuditPreExposure = 1.0f / 8192.0f;
	constexpr glm::uvec2 c_AuditSize { 960, 540 };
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
		specification.Quality.GlobalIllumination = GetTracerLevel(GlobalIlluminationLevel::High);
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0;
		specification.GlobalIllumination.BounceGain = 1.0f;
		return specification;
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
		std::vector<std::string> ProbeFaces; // The faces shown with GI off, from either place, and their medians
		std::vector<float> ProbeFaceMedians;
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
		const AuditBake bake = BakeProbe(scene, assets, room.Probe);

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
				const MeasuredView view = RenderMeasuredView(*renderer, scene, cameras[camera], options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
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
		measure.Text = fmt::format("{}: {} points of {} triangles, {} shown, the probe baked {} times (changes {:.4f})", roomName, points.size(), tracer->GetTriangleCount(),
			shown.size(), bake.Bakes, fmt::join(bake.Changes, ", "));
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
					if (byFace[face].empty())
						continue;
					const RatioStatistics statistics = GetRatioStatistics(byFace[face]);
					measure.Text += "\n  " + FormatRatioStatistics(faceNames[face], statistics);
					if (light == static_cast<uint32_t>(AuditLight::GIOff))
					{
						measure.ProbeFaces.push_back(fmt::format("{} from {} m", faceNames[face], camera == 0 ? "3.5" : "11.5"));
						measure.ProbeFaceMedians.push_back(statistics.Median);
					}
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
			const MeasuredView view = RenderMeasuredView(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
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
				const MeasuredView specular = RenderMeasuredView(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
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

	// The probe's diffuse light (GI off) on every side of a gray sphere at `center` that shows from `cameraPosition`, against the
	// tracer with every bounce: a round thing shows every normal, not only the six a room's light by place is baked for.
	struct SphereMeasure
	{
		size_t Count = 0;
		float P5 = 0.0f; // Of the points' luminance over the reference's
		float Median = 0.0f;
		float P95 = 0.0f;
		float MinChannel = 0.0f; // The least of any channel over the reference's
		std::string Text;
	};

	SphereMeasure MeasureSphere(Scene& scene, const TriangleTracer& tracer, const std::string& name, const glm::vec3& center, const glm::vec3& cameraPosition)
	{
		// Points spread evenly over the sphere (a Fibonacci spiral), those within 75 degrees of the camera's side that the sun does
		// not reach.
		constexpr int c_Points = 160;
		constexpr uint32_t c_Paths = 1024; // A quarter of the walls': each of a dozen views is judged by its points together
		const glm::vec3 toCamera = glm::normalize(cameraPosition - center);
		std::vector<TracePoint> points;
		for (int index = 0; index < c_Points; index++)
		{
			const float y = 1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(c_Points);
			const float angle = glm::pi<float>() * (3.0f - std::sqrt(5.0f)) * static_cast<float>(index);
			const float across = std::sqrt(1.0f - y * y);
			const glm::vec3 normal(across * std::cos(angle), y, across * std::sin(angle));
			const TracePoint point { center + c_CharacterRadius * normal, normal };
			if (glm::dot(normal, toCamera) >= std::cos(glm::radians(75.0f)) && !tracer.IsSunlit(point))
				points.push_back(point);
		}
		const std::vector<glm::vec3> references = tracer.TraceAll(points, TriangleTracer::c_EveryBounce, c_Paths, 11);
		SetGlobalIllumination(scene, false);
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Diffuse;
		options.HDROutput = true;
		options.PreExposure = c_AuditPreExposure;
		const SceneCamera camera = MeasureCamera(cameraPosition, center, 50.0f, c_AuditSize);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(AuditSpecification());
		renderer->SetViewportSize(c_AuditSize.x, c_AuditSize.y);
		const MeasuredView view = RenderMeasuredView(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		CHECK(renderer->GetStats().RoomLights == 1);
		renderer.reset();
		Renderer::GetDeferredReleases().Collect();
		std::vector<float> ratios;
		SphereMeasure measure;
		measure.MinChannel = std::numeric_limits<float>::max();
		for (size_t index = 0; index < points.size(); index++)
		{
			const std::optional<glm::vec3> value = view.Read(points[index].Point, points[index].Normal);
			if (!value || !(glm::min(glm::min(references[index].r, references[index].g), references[index].b) > 0.0f))
				continue;
			const glm::vec3 light = *value / (c_DiffuseShare * c_CharacterAlbedo);
			const glm::vec3 channels = light / references[index];
			measure.MinChannel = std::min({ measure.MinChannel, channels.r, channels.g, channels.b });
			ratios.push_back(Luminance(light) / Luminance(references[index]));
		}
		measure.Count = ratios.size();
		REQUIRE(measure.Count >= 30);
		std::sort(ratios.begin(), ratios.end());
		measure.P5 = ratios[ratios.size() / 20];
		measure.Median = ratios[ratios.size() / 2];
		measure.P95 = ratios[ratios.size() * 19 / 20];
		measure.Text = fmt::format("\n{} ({:.1f}, {:.1f}, {:.1f}), {} points: p5 {:.3f}, median {:.3f}, p95 {:.3f}, the least channel {:.3f}", name, center.x, center.y,
			center.z, measure.Count, measure.P5, measure.Median, measure.P95, measure.MinChannel);
		return measure;
	}

	struct SpherePlace
	{
		const char* Name = "";
		glm::vec3 Center;
		float MaxP95 = 2.3f;
	};

	// Round things take the light of where they stand on every side. A room's walls face along its box's axes, the only directions
	// its light by place is baked for; everything round faces between them. What the probe's capture knows about those, exact at
	// the room's middle, was once added whole: in corners much darker than the middle it took more light than there was, and spheres
	// and characters had black sides with colored edges (a channel at 0 on up to half a sphere, while its median was right). So
	// every point the camera sees of a sphere at each place is held, from the room's side and from the corner's. The room's probe is
	// baked, without the spheres. The bounds are at about 1.1 times the measures; beside a window, on the sphere's side toward the
	// dark corner, the six directions tell too little (the window grazes the wall's direction, and a normal turned away from it gets
	// part of that): the bounds there say so.
	std::string CheckSpheres(Scene& scene, SceneTestAssets& assets, const AuditRoom& room, const std::vector<SpherePlace>& places)
	{
		constexpr float c_MinChannel = 0.36f;
		constexpr float c_MinP5 = 0.54f;
		for (const SpherePlace& place : places)
			AddCharacter(scene, assets, place.Center);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		std::string text = "\nspheres, the probe's light over the tracer's:";
		const glm::vec3 middle = 0.5f * (room.Minimum + room.Maximum);
		for (const SpherePlace& place : places)
		{
			for (const float side : { 1.0f, -1.0f })
			{
				// 1.1 m from the sphere's center, a little above it: toward the room's middle, then toward the corner.
				const glm::vec3 inward = glm::normalize(glm::vec3(middle.x - place.Center.x, 0.0f, middle.z - place.Center.z));
				const SphereMeasure measure = MeasureSphere(scene, *tracer, fmt::format("{}, from the {}", place.Name, side > 0.0f ? "room" : "corner"),
					place.Center, place.Center + 1.05f * side * inward + glm::vec3(0.0f, 0.3f, 0.0f));
				text += measure.Text;
				CAPTURE(measure.Text);
				CHECK(measure.MinChannel >= c_MinChannel);
				CHECK(measure.P5 >= c_MinP5);
				CHECK(measure.P95 <= place.MaxP95);
			}
		}
		return text;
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
		RenderMeasuredView(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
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
		// 0.9.0 measures the field at a third (the ruin) and a fifth (Room 1) of the reference from 3.5 m; from 11.5 m the far
		// wall lies beyond High's field (7.5 m at full weight and a 2 m fade around the camera), so GI on there is the probe's
		// light. The bounds hold those values. The floor in the field alone (the gi view) from 3.5 m reads 0.33 in the ruin and
		// 0.24 in Room 1, as the walls do; bounded at about 0.9 of it. With rays the walls read 0.93 and 0.95, the floor 1.00 and
		// 0.96 and the floor in the field 0.98 and 0.95: at least 0.9 of the reference each (a second interval that ended 1 m sooner,
		// c_RayIntervalEnds, left the ruin's walls 0.85) and at most 1.1 times it.
		// The probe alone (GI off) lights the walls and the floor within 1.4 times the reference (0.11's goal; measured 1.06 to
		// 1.22). Each face by itself (0.95 to 1.16 in the ruin, 1.10 to 1.44 in Room 1, the window's own wall last) and the
		// walls' p90 (1.23 and 1.69) are bounded at about 1.1 times the measure. Until 0.11 the whole room took the light of its middle, from bakes that had not settled: the far walls read 2.02
		// and 4.21; settled, the wall across from Room 1's window read 3.3 and its ceiling 0.5 (DeveloperGuide "Reflections", A
		// room's light by place).
		struct Bounds
		{
			float MinNearWalls;    // GI on from 3.5 m: the walls' median ratio at least
			float MinNearFloor;    // and the floor's
			float MinFieldFloor;   // The field from 3.5 m (the gi view): the floor's median at least
			float MaxProbeFace;    // GI off: every face's median within this many times the reference
			float MaxProbeWallP90; // and 90% of the walls' points under
		};
		const auto check = [](const AuditMeasure& measure, const Bounds& bounds)
		{
			constexpr uint32_t on = static_cast<uint32_t>(AuditLight::GIOn);
			constexpr uint32_t off = static_cast<uint32_t>(AuditLight::GIOff);
			const RatioStatistics nearWalls = GetRatioStatistics(measure.Walls[on][0]);
			const RatioStatistics nearFloor = GetRatioStatistics(measure.Floor[on][0]);
			const RatioStatistics fieldFloor = GetRatioStatistics(measure.Floor[static_cast<uint32_t>(AuditLight::Field)][0]);
			const RatioStatistics farWalls = GetRatioStatistics(measure.Walls[on][1]);
			CHECK(nearWalls.Count >= 100);
			CHECK(nearFloor.Count >= 20);
			CHECK(farWalls.Count >= 100);
			CHECK(nearWalls.Median >= bounds.MinNearWalls);
			CHECK(nearFloor.Median >= bounds.MinNearFloor);
			if (IsGIRaysRun())
			{
				CHECK(nearWalls.Median <= 1.1f);
				CHECK(nearFloor.Median <= 1.1f);
			}
			CHECK(fieldFloor.Count >= 20);
			CHECK(fieldFloor.Median >= bounds.MinFieldFloor);
			constexpr float c_MaxProbeRatio = 1.4f;
			CHECK(farWalls.Median <= c_MaxProbeRatio);
			for (uint32_t camera = 0; camera < 2; camera++)
			{
				CAPTURE(camera);
				for (const std::vector<float>* surfaces : { &measure.Walls[off][camera], &measure.Floor[off][camera] })
				{
					const RatioStatistics probe = GetRatioStatistics(*surfaces);
					CHECK(probe.Count >= 20);
					CHECK(probe.Median <= c_MaxProbeRatio);
					CHECK(probe.Median >= 1.0f / c_MaxProbeRatio);
				}
				CHECK(GetRatioStatistics(measure.Walls[off][camera]).P90 <= bounds.MaxProbeWallP90);
			}
			CHECK(measure.ProbeFaces.size() >= 7); // From 11.5 m every face but the wall behind the camera
			for (size_t face = 0; face < measure.ProbeFaces.size(); face++)
			{
				CAPTURE(measure.ProbeFaces[face]);
				CHECK(measure.ProbeFaceMedians[face] <= bounds.MaxProbeFace);
				CHECK(measure.ProbeFaceMedians[face] >= 1.0f / bounds.MaxProbeFace);
			}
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
			check(measure, { PerTracer(0.30f, 0.9f), PerTracer(0.30f, 0.9f), PerTracer(0.29f, 0.9f), 1.28f, 1.35f });
			text += CheckSpheres(scene, assets, room, { { "the ruin's north-west corner", { -4.5f, 1.2f, -24.5f } },
				{ "its north-east corner, beside the window", { 4.5f, 1.2f, -24.5f }, 3.4f }, { "near its middle", { 1.0f, 1.2f, -21.5f } } });
		}
		{
			SceneTestAssets assets;
			Scene scene;
			const AuditRoom room = BuildPuzzleRoom(scene, assets);
			const AuditMeasure measure = MeasureAuditRoom(scene, assets, room, "\nthe puzzle's Room 1");
			text += measure.Text;
			check(measure, { PerTracer(0.20f, 0.9f), PerTracer(0.21f, 0.9f), PerTracer(0.21f, 0.9f), 1.58f, 1.86f });
			text += CheckSpheres(scene, assets, room, { { "Room 1's south-west corner", { -4.9f, 1.2f, 4.9f } },
				{ "its north-east corner, beside the window", { 4.9f, 1.2f, -4.9f }, 5.9f }, { "under its ceiling in the north-west", { -4.9f, 3.4f, -4.9f } } });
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
		// through its doorway and window at a fifth of the tracer's (research/gi-wave10.md, P2: the merge's parallax; wave 10's
		// bent merge took the characters to 0.75 and 0.54 and was not kept: Docs/DeveloperGuide.md, "Global illumination", The
		// bent merge, tried and not kept); the never-black floor leaves it as it was.
		// Measured (medians against the tracer): the knight's place 0.36 in the field, 0.35 with GI on and 0.95 with GI off; the
		// skeleton's 0.28, 0.27 and 0.90. The field's are bounded at about 0.9 of its own measure.
		// Moving (MeasureMovingCharacter: the sphere in the dynamic layer, an oriented box, as a walking character is; the
		// audit's are skinned, which this does not measure): the knight's place 0.32 and the skeleton's 0.27 with GI on, so the
		// movers' boxes add 0.03 of the reference to "characters dark" at the knight's place and none at the skeleton's (GI-3's
		// movers' shapes); bounded at about 0.9 of the measure.
		// The specular: GI changes none today (the forward join keeps the specular light, Scene/Forward.frag.slang), so GI on
		// over GI off is 1.00 at both places (25.2 and 9.8 nits) by design: c_MaxSpecularChange guards later joins (a stop is
		// the plan's line; a few percent shows a change long before it).
		// With rays 0.90, 0.85, 0.88 and 0.86.
		const float c_MinKnight = PerTracer(0.31f, 0.81f);
		const float c_MinSkeleton = PerTracer(0.24f, 0.76f);
		const float c_MinKnightMoving = PerTracer(0.28f, 0.79f);
		const float c_MinSkeletonMoving = PerTracer(0.24f, 0.77f);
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
		BakeProbe(scene, assets, room.Probe);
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
