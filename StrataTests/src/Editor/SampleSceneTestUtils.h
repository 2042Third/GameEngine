#pragma once

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorContext.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Scene.h>

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <vector>

// A sample's scene in the test's own process, for the tests that measure renderers on it (PerfGPU suites).
namespace Strata::Tests
{

	// A sample's meshes, loaded and in the geometry pool: those its start scene draws, or all of its files' (what an open
	// world could ever hold at once).
	class SampleMeshes
	{
	public:
		SampleMeshes(const std::string& sample, bool whole)
		{
			std::string error;
			const std::filesystem::path project = CopySampleProject(sample, &error);
			REQUIRE_MESSAGE(!project.empty(), error);
			RunCommandToCompletion(m_Context, m_Commands, "project.open", { { "path", FileSystem::ToUTF8(project) } });
			AssetManagerBase* assets = m_Context.GetActiveScene()->GetAssetManager();
			REQUIRE(assets);
			std::set<AssetHandle> handles;
			const auto collect = [&]()
			{
				if (whole)
				{
					for (const AssetMetadata& metadata : assets->GetAllMetadata(AssetType::Mesh))
						handles.insert(metadata.Handle);
					return;
				}
				for (const auto [entity, renderer] : m_Context.GetActiveScene()->GetRegistry().view<MeshRendererComponent>().each())
					handles.insert(renderer.Mesh);
			};
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
			bool complete = false;
			while (!complete)
			{
				REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "The sample's meshes did not load in time");
				m_Context.Update(Timestep(1.0f / 60.0f));
				Renderer::BeginFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				if (!m_Context.GetSceneLoadStatus().IsFinished())
					continue;
				collect();
				Meshes.clear();
				Failed = 0;
				complete = !handles.empty();
				for (const AssetHandle handle : handles)
				{
					if (assets->GetAssetState(handle) == AssetState::Failed)
					{
						Failed++;
						continue;
					}
					const Ref<Mesh> mesh = assets->GetAsset<Mesh>(handle);
					if (!mesh || !mesh->GetGeometry())
						complete = false;
					else if (!mesh->IsSkinned())
						Meshes.push_back(mesh);
				}
			}
		}

		// Another scene of the sample. Its assets load as a renderer asks for them; Meshes stays the first one's.
		void OpenScene(const std::string& path) { RunCommandToCompletion(m_Context, m_Commands, "scene.open", { { "scene", path } }); }

		Scene& GetScene() { return *m_Context.GetActiveScene(); }
		// A frame of the editor's core: what the assets' loads have ready is taken in.
		void Update() { m_Context.Update(Timestep(1.0f / 60.0f)); }

		std::vector<Ref<Mesh>> Meshes;
		size_t Failed = 0; // Meshes that did not load: missing from every measurement, which would only look better
	private:
		EditorContext m_Context { EditorContextSpecification { false } };
		EditorCommandRegistry m_Commands;
	};

	// A view of 60 degrees at 16:9 from 0.1 m on.
	inline SceneCamera GetPerspectiveCamera(const glm::vec3& eye, const glm::vec3& target, float farPlane)
	{
		SceneCamera camera;
		camera.Position = eye;
		camera.View = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
		camera.Near = 0.1f;
		camera.Far = farPlane;
		camera.VerticalFOV = glm::radians(60.0f);
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, 16.0f / 9.0f, camera.Near, camera.Far);
		return camera;
	}

}
