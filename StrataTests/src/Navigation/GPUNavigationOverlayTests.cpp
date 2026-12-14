#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Renderer/DebugDraw.h"

#include <glm/glm.hpp>

#include <cstdlib>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = c_SceneTestSize;

	// A triangle about `center` facing the camera on +Z; its centroid is center - (0, 0.1, 0).
	void AddTriangle(DebugDraw& debugDraw, const glm::vec3& center, const glm::vec4& color, DebugDrawDepth depth)
	{
		debugDraw.Triangle(center + glm::vec3(-0.5f, -0.4f, 0.0f), center + glm::vec3(0.5f, -0.4f, 0.0f), center + glm::vec3(0.0f, 0.5f, 0.0f), color, depth);
	}

	glm::vec3 Centroid(const glm::vec3& center)
	{
		return center - glm::vec3(0.0f, 0.1f, 0.0f);
	}

	bool IsNear(const glm::u8vec4& actual, const glm::ivec3& expected, int tolerance)
	{
		return std::abs(int(actual.r) - expected.r) <= tolerance && std::abs(int(actual.g) - expected.g) <= tolerance && std::abs(int(actual.b) - expected.b) <= tolerance;
	}

}

TEST_SUITE("GPU.Navigation.Overlay")
{
	TEST_CASE("Debug triangles are filled, hidden by geometry unless drawn on top, and blended by their alpha")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(UnlitColor({ 0.5f, 0.5f, 0.5f, 1.0f })), glm::vec3(0.0f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(3.0f);

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		const ReadbackImage plain = RenderToImage(renderer, scene, camera);

		const glm::vec3 hidden(-0.8f, 0.0f, -1.0f);   // Behind the wall
		const glm::vec3 onTop(0.0f, 0.0f, -1.0f);     // Behind the wall, drawn on top
		const glm::vec3 inFront(0.7f, 0.0f, 1.0f);    // In front, half transparent
		DebugDraw debugDraw;
		AddTriangle(debugDraw, hidden, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), DebugDrawDepth::Tested);
		AddTriangle(debugDraw, onTop, glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), DebugDrawDepth::OnTop);
		AddTriangle(debugDraw, inFront, glm::vec4(0.0f, 0.0f, 1.0f, 0.5f), DebugDrawDepth::Tested);
		SceneRenderOptions options;
		options.DebugShapes = &debugDraw;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(renderer.GetStats().DebugTriangles == 3);
		CHECK(renderer.GetStats().DebugLines == 0);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));

		const glm::uvec2 hiddenPixel = ProjectToPixel(camera, Centroid(hidden), c_Size);
		const glm::uvec2 onTopPixel = ProjectToPixel(camera, Centroid(onTop), c_Size);
		const glm::uvec2 inFrontPixel = ProjectToPixel(camera, Centroid(inFront), c_Size);
		const glm::u8vec4 wall = GetPixelRGBA8(plain, inFrontPixel.x, inFrontPixel.y);
		CHECK(GetPixelRGBA8(image, hiddenPixel.x, hiddenPixel.y) == GetPixelRGBA8(plain, hiddenPixel.x, hiddenPixel.y));
		CHECK(IsNear(GetPixelRGBA8(image, onTopPixel.x, onTopPixel.y), glm::ivec3(0, 255, 0), 1));
		// Half the triangle's blue over half the wall.
		const glm::ivec3 blended((int(wall.r) + 1) / 2, (int(wall.g) + 1) / 2, (int(wall.b) + 255 + 1) / 2);
		CHECK(IsNear(GetPixelRGBA8(image, inFrontPixel.x, inFrontPixel.y), blended, 3));

		// Lines of a depth mode go over its triangles: a line across the filled triangle keeps its own color.
		debugDraw.Line(onTop + glm::vec3(-0.3f, -0.1f, 0.0f), onTop + glm::vec3(0.3f, -0.1f, 0.0f), glm::vec4(1.0f, 0.0f, 1.0f, 1.0f), DebugDrawDepth::OnTop);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
		bool lineShows = false;
		for (int offset = -1; offset <= 1; offset++)
			lineShows = lineShows || IsNear(GetPixelRGBA8(image, onTopPixel.x, static_cast<uint32_t>(int(onTopPixel.y) + offset)), glm::ivec3(255, 0, 255), 2);
		CHECK(lineShows);

		// Away from them the image is unchanged, and an empty list draws nothing.
		CHECK(GetPixelRGBA8(image, 2, 2) == GetPixelRGBA8(plain, 2, 2));
		debugDraw.Clear();
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(renderer.GetStats().DebugTriangles == 0);
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
		CHECK(MaxDifference(image, plain) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
