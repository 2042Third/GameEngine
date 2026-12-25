#include <doctest/doctest.h>

#include "Strata/Core/FileSystem.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace Strata;

// Renderers get their pipelines and binding layouts from the device's PipelineCache, so that a second renderer of a scene compiles
// nothing the first one did. What asks the device itself is found here by its text.
namespace
{

	// What makes such objects by itself: the cache, and what one object of a program makes once.
	constexpr std::array<std::string_view, 5> c_Creators = {
		"Strata/ImGui/ImGuiRenderer.cpp",
		"Strata/Renderer/PipelineCache.cpp",
		"Strata/Renderer/RayTracingScene.cpp",
		"Strata/Renderer/VertexSkinning.cpp", // One of RayTracingPrograms
		"Strata/VFX/ParticleSimulation.cpp",
	};
	constexpr std::array<std::string_view, 4> c_Creations = { "createGraphicsPipeline(", "createComputePipeline(", "createMeshletPipeline(", "createBindingLayout(" };

	bool IsCreator(const std::string& file)
	{
		for (const std::string_view creator : c_Creators)
		{
			if (file == creator)
				return true;
		}
		return false;
	}

}

TEST_SUITE("Architecture.Pipelines")
{
	TEST_CASE("Only the pipeline cache and what a program has one of ask the device for pipelines and binding layouts")
	{
		const std::filesystem::path root = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Strata" / "src";
		std::vector<std::string> creators;
		std::error_code error;
		for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error))
		{
			const std::filesystem::path extension = it->path().extension();
			if (!it->is_regular_file() || (extension != ".cpp" && extension != ".h" && extension != ".mm"))
				continue;
			const std::optional<std::string> source = FileSystem::ReadText(it->path());
			REQUIRE(source);
			const std::string file = FileSystem::ToUTF8(it->path().lexically_relative(root));
			bool creates = false;
			for (const std::string_view creation : c_Creations)
				creates = creates || source->find(creation) != std::string::npos;
			if (creates && !IsCreator(file))
				FAIL_CHECK(file, " creates a pipeline or a binding layout: ask Renderer::GetPipelines() (PipelineCache.h)");
			if (creates && IsCreator(file))
				creators.push_back(file);
		}
		CHECK_FALSE(error);
		CHECK(creators.size() == c_Creators.size()); // One that no longer does leaves the list
	}
}
