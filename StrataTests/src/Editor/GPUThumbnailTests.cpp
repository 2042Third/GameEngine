#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/ProjectThumbnail.h"
#include "Editor/ThumbnailCache.h"
#include "Editor/ViewportRenderer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Panels/WelcomePanel.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/MeshTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ImageReader.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;

namespace
{

	struct ThumbnailHarness
	{
		Tests::GPUContext& GPU;
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Project;

		ThumbnailHarness(Tests::GPUContext& gpu, const std::filesystem::path& project)
			: GPU(gpu), Project(project)
		{
			Run("project.open", { { "path", FileSystem::ToUTF8(Project) } });
			REQUIRE(Context.GetThumbnails());
		}

		// Runs a command; one that answers in a later frame (project.open opens its start scene in the background) is completed
		// over editor frames, as the runner completes it.
		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		AssetHandle Find(const std::string& path)
		{
			const AssetHandle handle = Context.GetAssetManager()->FindAssetByPath(path);
			REQUIRE_MESSAGE(handle.IsValid(), path);
			return handle;
		}

		ThumbnailCache& Thumbnails() { return *Context.GetThumbnails(); }

		// One editor frame on the device, as the application runs it.
		void Frame()
		{
			REQUIRE(GPU.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			Context.Update(Timestep(1.0f / 60.0f));
			GPU.GetDevice().EndFrame();
		}

		// Asks for the thumbnails every frame (as the Content Browser does while they are on screen) until their work ended.
		void RequestUntilIdle(const std::vector<AssetHandle>& handles)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			do
			{
				for (AssetHandle handle : handles)
					Thumbnails().Request(handle);
				Frame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			while (Thumbnails().IsBusy() && std::chrono::steady_clock::now() < deadline);
			REQUIRE_FALSE(Thumbnails().IsBusy());
			for (AssetHandle handle : handles)
				Thumbnails().Request(handle);
		}

		// Frames until the index of the thumbnail files is written.
		void WaitForIndex()
		{
			const std::filesystem::path index = Project / ".strata" / "Thumbnails" / "Index.json";
			for (int frame = 0; frame < 2000; frame++)
			{
				Frame();
				if (const std::optional<std::string> text = FileSystem::ReadText(index); text && text->find("Keys") != std::string::npos)
					return;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			FAIL("The thumbnail index was not written");
		}
	};

	// The center and a corner pixel of a thumbnail's texture.
	std::pair<glm::u8vec4, glm::u8vec4> ReadCenterAndCorner(nvrhi::ITexture* texture)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(texture, image));
		return { Tests::GetPixelRGBA8(image, image.Width / 2, image.Height / 2), Tests::GetPixelRGBA8(image, 1, 1) };
	}

}

TEST_SUITE("GPU.Editor.Thumbnails")
{
	TEST_CASE("Thumbnails render from mip tails and small scenes, are kept on disk, and the next session reads them back")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnails") / "Project").parent_path();
		// A texture whose mip chain is far larger than the levels a thumbnail reads.
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Large.png", Tests::CreateSolidPNG(1024, 1024, 40, 90, 200)));
		// And one without mips.
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Wide.png", Tests::CreateSolidPNG(512, 256, 200, 90, 40)));
		REQUIRE(FileSystem::WriteText(project / "Assets" / "Textures" / "Wide.png.meta", "{ \"Handle\": \"57AD57AD57AD57AD\", \"ImportSettings\": { \"GenerateMips\": false } }"));
		std::vector<AssetHandle> all;
		{
			ThumbnailHarness harness(gpu, project);
			EditorAssetManager& assets = *harness.Context.GetAssetManager();
			const AssetHandle checker = harness.Find("Textures/Checker.png");
			const AssetHandle sky = harness.Find("Textures/Sky.hdr");
			const AssetHandle large = harness.Find("Textures/Large.png");
			const AssetHandle material = harness.Find("Materials/Feature.stmat");
			const AssetHandle model = harness.Find("Models/Platform.gltf");
			const AssetHandle prefab = harness.Find("Prefabs/Crate.stprefab");
			AssetHandle mesh = UUID::Null();
			for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
			{
				if (!mesh.IsValid() && assets.GetAssetType(subAsset) == AssetType::Mesh)
					mesh = subAsset;
			}
			REQUIRE(mesh.IsValid());

			// Textures: from the mip tail, never loading the texture. The start scene's load brought in the textures it uses
			// (Checker, Sky); the thumbnails change no load state, and the one no scene uses stays unloaded.
			const AssetState checkerState = assets.GetAssetState(checker);
			const AssetState skyState = assets.GetAssetState(sky);
			harness.RequestUntilIdle({ checker, sky, large });
			for (AssetHandle texture : { checker, sky, large })
			{
				CHECK(harness.Thumbnails().GetState(texture) == ThumbnailState::Ready);
				nvrhi::ITexture* thumbnail = harness.Thumbnails().Request(texture);
				REQUIRE(thumbnail);
				CHECK(thumbnail->getDesc().width <= ThumbnailCache::c_Size);
				CHECK(thumbnail->getDesc().height <= ThumbnailCache::c_Size);
			}
			CHECK(assets.GetAssetState(checker) == checkerState);
			CHECK(assets.GetAssetState(sky) == skyState);
			CHECK(assets.GetAssetState(large) == AssetState::Unloaded);
			const ThumbnailCacheStats textures = harness.Thumbnails().GetStats();
			CHECK(textures.TexturesDecoded == 3);
			// The large texture's header and levels up to 128x128 (a sixteenth of the chain and less), the small ones whole.
			CHECK(textures.StoredBytesRead < assets.GetMetadata(large)->StoredSize / 10);

			// A texture without mips has no level that small: its one level is read (after the header) and made smaller.
			const AssetHandle wide = harness.Find("Textures/Wide.png");
			harness.RequestUntilIdle({ wide });
			CHECK(harness.Thumbnails().GetState(wide) == ThumbnailState::Ready);
			REQUIRE(harness.Thumbnails().Request(wide));
			CHECK(harness.Thumbnails().Request(wide)->getDesc().width == ThumbnailCache::c_Size);
			CHECK(harness.Thumbnails().Request(wide)->getDesc().height == ThumbnailCache::c_Size / 2);
			CHECK(assets.GetAssetState(wide) == AssetState::Unloaded);
			CHECK(harness.Thumbnails().GetStats().StoredBytesRead - textures.StoredBytesRead <= assets.GetMetadata(wide)->StoredSize + 4096);

			// Rendered: a material on a sphere, a mesh, a model and a prefab.
			harness.RequestUntilIdle({ material, mesh, model, prefab });
			for (AssetHandle rendered : { material, mesh, model, prefab })
			{
				CAPTURE(rendered.ToString());
				CHECK(harness.Thumbnails().GetState(rendered) == ThumbnailState::Ready);
				nvrhi::ITexture* thumbnail = harness.Thumbnails().Request(rendered);
				REQUIRE(thumbnail);
				CHECK(thumbnail->getDesc().width == ThumbnailCache::c_Size);
				// Something stands in front of the sky.
				const auto [center, corner] = ReadCenterAndCorner(thumbnail);
				CHECK(center.a == 255);
				CHECK(center != corner);
			}
			CHECK(harness.Thumbnails().GetStats().ScenesRendered == 4);
			CHECK(harness.Thumbnails().GetStats().Failed == 0);

			// Kept on disk with their keys.
			harness.WaitForIndex();
			all = { checker, sky, large, wide, material, mesh, model, prefab };
			for (AssetHandle handle : all)
				CHECK(FileSystem::IsRegularFile(project / ".strata" / "Thumbnails" / (UUIDToJson(handle).get<std::string>() + ".png")));
			CHECK(harness.Thumbnails().GetStats().FilesWritten == all.size());
		}
		{
			// The next session reads them instead of making them again.
			ThumbnailHarness harness(gpu, project);
			harness.RequestUntilIdle(all);
			const ThumbnailCacheStats stats = harness.Thumbnails().GetStats();
			CHECK(stats.LoadedFromDisk == all.size());
			CHECK(stats.ScenesRendered == 0);
			CHECK(stats.TexturesDecoded == 0);
			for (AssetHandle handle : all)
				CHECK(harness.Thumbnails().Request(handle) != nullptr);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A rendered thumbnail waits for the mip levels its textures stream in, not only for their tails")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailMips") / "Project").parent_path();
		// Black and white stripes 16 texels wide: each texel of the 32x32 mip tail covers one black and one white stripe and is
		// gray, while the levels a 128-pixel sphere needs keep them apart.
		constexpr uint32_t size = 1024;
		std::vector<uint8_t> pixels(size * size * 4, 255);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const uint8_t value = (x / 16) % 2 == 0 ? 0 : 255;
				for (uint32_t channel = 0; channel < 3; channel++)
					pixels[(static_cast<size_t>(y) * size + x) * 4 + channel] = value;
			}
		}
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Stripes.png", Tests::EncodePNG(size, size, pixels)));
		ThumbnailHarness harness(gpu, project);
		const AssetHandle stripes = harness.Find("Textures/Stripes.png");
		const nlohmann::json created = harness.Run("material.create", { { "path", "Materials/Stripes.stmat" },
			{ "properties", { { "BaseColorMap", UUIDToJson(stripes) }, { "Unlit", true } } } });
		const std::optional<UUID> material = UUIDFromJson(created["asset"]);
		REQUIRE(material);

		harness.RequestUntilIdle({ *material });
		REQUIRE(harness.Thumbnails().GetState(*material) == ThumbnailState::Ready);
		// The texture loaded as its tail; the image waited for the finer levels the view drew it at.
		CHECK(harness.Thumbnails().GetStats().MipWaitFrames > 0);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(harness.Thumbnails().Request(*material), image));
		// Across the middle of the sphere the stripes show: black and white, not the tail's gray.
		int darkest = 255;
		int brightest = 0;
		for (uint32_t x = image.Width * 3 / 8; x < image.Width * 5 / 8; x++)
		{
			const glm::u8vec4 pixel = Tests::GetPixelRGBA8(image, x, image.Height / 2);
			darkest = std::min(darkest, static_cast<int>(pixel.r));
			brightest = std::max(brightest, static_cast<int>(pixel.r));
		}
		CAPTURE(darkest);
		CAPTURE(brightest);
		CHECK(brightest - darkest > 100);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A skinned model shows in its rest pose, and its skinned mesh in its bind pose")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailSkin") / "Project").parent_path();
		ThumbnailHarness harness(gpu, project);
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		// The feature project's arm: a tube 2 units tall along +Y, skinned to three joints, with clips that bend it.
		const AssetHandle model = harness.Find("Models/Arm.gltf");
		AssetHandle mesh = UUID::Null();
		for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
		{
			if (!mesh.IsValid() && assets.GetAssetType(subAsset) == AssetType::Mesh)
				mesh = subAsset;
		}
		REQUIRE(mesh.IsValid());

		harness.RequestUntilIdle({ model, mesh });
		for (AssetHandle rendered : { model, mesh })
		{
			CAPTURE(rendered.ToString());
			REQUIRE(harness.Thumbnails().GetState(rendered) == ThumbnailState::Ready);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(harness.Thumbnails().Request(rendered), image));
			// Upright and unbent, as no animator poses it: the tube covers the middle column from a quarter to three quarters
			// of the height, while the sky shows a quarter of the width to its side on the same rows (where a bent arm would
			// reach).
			const auto differs = [](const glm::u8vec4& a, const glm::u8vec4& b)
			{
				int difference = 0;
				for (int channel = 0; channel < 3; channel++)
					difference += std::abs(static_cast<int>(a[channel]) - static_cast<int>(b[channel]));
				return difference > 24;
			};
			for (uint32_t row : { image.Height / 4, image.Height / 2, image.Height * 3 / 4 })
			{
				CAPTURE(row);
				const glm::u8vec4 sky = Tests::GetPixelRGBA8(image, 1, row);
				CHECK(differs(Tests::GetPixelRGBA8(image, image.Width / 2, row), sky));
				CHECK_FALSE(differs(Tests::GetPixelRGBA8(image, image.Width / 4, row), sky));
				CHECK_FALSE(differs(Tests::GetPixelRGBA8(image, image.Width * 3 / 4, row), sky));
			}
		}
		CHECK(harness.Thumbnails().GetStats().Failed == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A saved change of a material renders its thumbnail again; a failed import shows the icon")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailChanges") / "Project").parent_path();
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Broken.png", std::vector<uint8_t> { 1, 2, 3, 4, 5 }));
		ThumbnailHarness harness(gpu, project);
		const AssetHandle material = harness.Find("Materials/Feature.stmat");
		const AssetHandle broken = harness.Find("Textures/Broken.png");

		harness.RequestUntilIdle({ material, broken });
		CHECK(harness.Thumbnails().GetState(broken) == ThumbnailState::Unavailable);
		CHECK(harness.Thumbnails().Request(broken) == nullptr);
		REQUIRE(harness.Thumbnails().Request(material));
		const glm::u8vec4 before = ReadCenterAndCorner(harness.Thumbnails().Request(material)).first;
		const uint64_t rendered = harness.Thumbnails().GetStats().ScenesRendered;

		// Loads of what a thumbnail shows change nothing; a saved edit makes it again, once it settled.
		harness.Run("material.set", { { "material", UUIDToJson(material) }, { "properties", { { "BaseColor", { 0.0, 1.0, 0.0, 1.0 } } } } });
		for (int frame = 0; frame < 200 && harness.Thumbnails().GetStats().ScenesRendered == rendered; frame++)
		{
			harness.Thumbnails().Request(material);
			harness.Frame();
		}
		harness.RequestUntilIdle({ material });
		CHECK(harness.Thumbnails().GetStats().ScenesRendered == rendered + 1);
		const glm::u8vec4 after = ReadCenterAndCorner(harness.Thumbnails().Request(material)).first;
		CHECK(after != before);
		CHECK(after.g > after.r);
		// Nothing changed since: no further render.
		harness.RequestUntilIdle({ material });
		for (int frame = 0; frame < 60; frame++)
		{
			harness.Thumbnails().Request(material);
			harness.Frame();
		}
		CHECK(harness.Thumbnails().GetStats().ScenesRendered == rendered + 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A file of clips alone shows its type's icon instead of an empty picture, until it has a mesh")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailClips") / "Project").parent_path();
		const nlohmann::json whole = Tests::CreateSkinnedArmDocument();
		nlohmann::json clips = whole;
		clips.erase("meshes");
		clips.erase("skins");
		clips["nodes"][0] = { { "name", "Arm" } };
		const std::filesystem::path file = project / "Assets" / "Models" / "Moves.gltf";
		REQUIRE(FileSystem::WriteText(file, JsonUtils::Dump(clips)));
		ThumbnailHarness harness(gpu, project);
		const AssetHandle model = harness.Find("Models/Moves.gltf");

		harness.RequestUntilIdle({ model });
		CHECK(harness.Thumbnails().GetState(model) == ThumbnailState::Unavailable);
		CHECK(harness.Thumbnails().Request(model) == nullptr);
		CHECK(harness.Thumbnails().GetStats().ScenesRendered == 0);
		CHECK(harness.Thumbnails().GetStats().Failed == 0);

		// Exported again with its mesh it gets a picture, and without it the picture goes.
		auto exportAgain = [&](const nlohmann::json& document, ThumbnailState expected)
		{
			REQUIRE(FileSystem::WriteText(file, JsonUtils::Dump(document)));
			harness.Run("asset.reimport", { { "asset", UUIDToJson(model) } });
			CHECK(Tests::WaitUntil([&]()
			{
				harness.Thumbnails().Request(model);
				harness.Frame();
				return harness.Thumbnails().GetState(model) == expected;
			}, std::chrono::seconds(30)));
			harness.RequestUntilIdle({ model });
			CHECK(harness.Thumbnails().GetState(model) == expected);
			CHECK((harness.Thumbnails().Request(model) != nullptr) == (expected == ThumbnailState::Ready));
		};
		exportAgain(whole, ThumbnailState::Ready);
		exportAgain(clips, ThumbnailState::Unavailable);
		CHECK(harness.Thumbnails().GetStats().Failed == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prefab with nothing to see shows its entity's icon, a picture once it has a mesh, and the icon again without")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailPlayer") / "Project").parent_path();
		ThumbnailHarness harness(gpu, project);
		ThumbnailCache& thumbnails = harness.Thumbnails();
		static constexpr const char* c_CameraIcon = "camera";
		static constexpr const char* c_OtherIcon = "other";
		ThumbnailCache::SetEntityIconSource([](const entt::registry& registry, entt::entity entity) { return registry.all_of<CameraComponent>(entity) ? c_CameraIcon : c_OtherIcon; });
		const nlohmann::json player = harness.Run("entity.create", { { "name", "Player" }, { "components", { { "Camera", nlohmann::json::object() } } } })["id"];
		const AssetHandle prefab = *UUIDFromJson(harness.Run("prefab.create", { { "entities", { player } }, { "path", "Prefabs/Player.stprefab" } })["asset"]);
		const auto settlePreview = [&]()
		{
			const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			do
			{
				thumbnails.RequestPreview(prefab, 256);
				harness.Frame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			while (thumbnails.IsBusy() && std::chrono::steady_clock::now() < limit);
			REQUIRE_FALSE(thumbnails.IsBusy());
			return thumbnails.RequestPreview(prefab, 256);
		};
		const auto check = [&](bool picture)
		{
			CAPTURE(picture);
			const ThumbnailState expected = picture ? ThumbnailState::Ready : ThumbnailState::Unavailable;
			CHECK(Tests::WaitUntil([&]()
			{
				thumbnails.Request(prefab);
				harness.Frame();
				return thumbnails.GetState(prefab) == expected;
			}, std::chrono::seconds(30)));
			harness.RequestUntilIdle({ prefab });
			CHECK(thumbnails.GetState(prefab) == expected);
			CHECK((thumbnails.Request(prefab) != nullptr) == picture);
			CHECK(thumbnails.IsWithoutPicture(prefab) == !picture);
			if (!picture)
				CHECK(thumbnails.GetIcon(prefab) == c_CameraIcon);
			CHECK((settlePreview() != nullptr) == picture);
		};
		check(false);
		// The instance's changes go into the same prefab: a body, and the body taken out again.
		harness.Run("component.add", { { "entity", player }, { "component", "MeshRenderer" }, { "values", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } });
		harness.Run("prefab.apply", { { "entity", player } });
		check(true);
		harness.Run("component.remove", { { "entity", player }, { "component", "MeshRenderer" } });
		harness.Run("prefab.apply", { { "entity", player } });
		check(false);
		CHECK(thumbnails.GetStats().Failed == 0);
		ThumbnailCache::SetEntityIconSource(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Asset tab's preview renders at the size it covers, before the thumbnails that wait, and again after a change")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailPreview") / "Project").parent_path();
		ThumbnailHarness harness(gpu, project);
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		const AssetHandle material = harness.Find("Materials/Feature.stmat");
		const AssetHandle model = harness.Find("Models/Platform.gltf");
		const AssetHandle prefab = harness.Find("Prefabs/Crate.stprefab");
		const AssetHandle checker = harness.Find("Textures/Checker.png");
		AssetHandle mesh = UUID::Null();
		for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
		{
			if (!mesh.IsValid() && assets.GetAssetType(subAsset) == AssetType::Mesh)
				mesh = subAsset;
		}
		REQUIRE(mesh.IsValid());
		ThumbnailCache& thumbnails = harness.Thumbnails();

		// Asked for with thumbnails that all need rendering, the preview is rendered first; the thumbnail stands in meanwhile.
		auto requestAll = [&](AssetHandle previewed, uint32_t size)
		{
			for (AssetHandle handle : { model, prefab, mesh })
				thumbnails.Request(handle);
			return thumbnails.RequestPreview(previewed, size);
		};
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (thumbnails.GetStats().PreviewsRendered == 0 && std::chrono::steady_clock::now() < deadline)
		{
			requestAll(material, 300);
			harness.Frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(thumbnails.GetStats().PreviewsRendered == 1);
		CHECK(thumbnails.GetStats().ScenesRendered == 0);
		auto settle = [&](AssetHandle previewed, uint32_t size)
		{
			const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			do
			{
				requestAll(previewed, size);
				harness.Frame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			while (thumbnails.IsBusy() && std::chrono::steady_clock::now() < limit);
			REQUIRE_FALSE(thumbnails.IsBusy());
			return requestAll(previewed, size);
		};

		// The preview is drawn at the size asked for (rounded up to the step), the thumbnail stays small.
		nvrhi::ITexture* preview = settle(material, 300);
		REQUIRE(preview);
		CHECK(preview->getDesc().width == 320);
		CHECK(preview->getDesc().height == 320);
		CHECK(thumbnails.Request(material)->getDesc().width == ThumbnailCache::c_Size);
		const auto [center, corner] = ReadCenterAndCorner(preview);
		CHECK(center.a == 255);
		CHECK(center != corner);
		CHECK(thumbnails.GetStats().ScenesRendered == 4); // Thumbnails of the material, the model, the prefab and the mesh
		CHECK(thumbnails.GetStats().PreviewsRendered == 1);

		// A size within the same step keeps it; another one renders it again. Sizes are limited.
		CHECK(settle(material, 310) == preview);
		CHECK(thumbnails.GetStats().PreviewsRendered == 1);
		CHECK(settle(material, 2000)->getDesc().width == ThumbnailCache::c_MaxPreviewSize);
		CHECK(settle(material, 10)->getDesc().width == ThumbnailCache::c_Size);
		CHECK(thumbnails.GetStats().PreviewsRendered == 3);

		// A saved change of the material renders it again once it settled.
		const glm::u8vec4 before = ReadCenterAndCorner(settle(material, 224)).first;
		harness.Run("material.set", { { "material", UUIDToJson(material) }, { "properties", { { "BaseColor", { 0.0, 1.0, 0.0, 1.0 } } } } });
		const uint64_t rendered = thumbnails.GetStats().PreviewsRendered;
		for (int frame = 0; frame < 200 && thumbnails.GetStats().PreviewsRendered == rendered; frame++)
		{
			requestAll(material, 224);
			harness.Frame();
		}
		const glm::u8vec4 after = ReadCenterAndCorner(settle(material, 224)).first;
		CHECK(thumbnails.GetStats().PreviewsRendered == rendered + 1);
		CHECK(after != before);
		CHECK(after.g > after.r);

		// Another asset gets its own; textures show their thumbnail (the Asset tab draws the texture itself).
		nvrhi::ITexture* modelPreview = settle(model, 224);
		REQUIRE(modelPreview);
		CHECK(modelPreview->getDesc().width == 224);
		nvrhi::ITexture* checkerPreview = settle(checker, 224); // Before the request it is compared with: == orders neither operand
		REQUIRE(checkerPreview);
		CHECK(checkerPreview == thumbnails.Request(checker));
		CHECK(thumbnails.GetStats().Failed == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A scene save writes the project's picture for the launcher, which its card shows")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUProjectThumbnail") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const EditorCommandResult created = commands.Execute(context, "project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" },
			{ "template", "basic3d" } });
		INFO(created.Error);
		REQUIRE(created.Success);
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 2000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		// The new project's start scene was saved: its picture follows.
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		const uint64_t written = context.GetProjectThumbnail().GetWrittenCount();
		CHECK(written >= 1);
		const EditorCommandResult saved = Tests::CompleteCommand(context, commands.Execute(context, "scene.save", nlohmann::json::object()));
		REQUIRE(saved.Success);
		CHECK(context.GetProjectThumbnail().IsPending());
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		CHECK(context.GetProjectThumbnail().GetWrittenCount() == written + 1);

		const std::filesystem::path file = ProjectThumbnail::GetFile(directory);
		const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(file);
		REQUIRE(png);
		const std::optional<ReadbackImage> image = ImageReader::DecodeRGBA8(*png);
		REQUIRE(image);
		CHECK(image->Width == ProjectThumbnail::c_Width);
		CHECK(image->Height == ProjectThumbnail::c_Height);
		// The scene from its camera: sky above, ground below, not a black frame.
		const glm::u8vec4 top = Tests::GetPixelRGBA8(*image, image->Width / 2, 4);
		const glm::u8vec4 bottom = Tests::GetPixelRGBA8(*image, image->Width / 2, image->Height - 4);
		CHECK(top != bottom);
		CHECK(static_cast<int>(top.r) + top.g + top.b > 30);

		// The launcher's card reads it back as a texture of its size.
		context.CloseProject();
		WelcomePanel welcome;
		nvrhi::ITexture* picture = nullptr;
		for (int attempt = 0; attempt < 2000 && !picture; attempt++)
		{
			picture = welcome.GetCardImage(directory / "Game.stproj");
			if (!picture)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(picture);
		CHECK(picture->getDesc().width == ProjectThumbnail::c_Width);
		// A project without a picture has none.
		CHECK(welcome.GetCardImage(directory.parent_path() / "Missing" / "Missing.stproj") == nullptr);
		// A sample's card reads its picture the same way.
		nvrhi::ITexture* sample = nullptr;
		for (int attempt = 0; attempt < 2000 && !sample; attempt++)
		{
			sample = welcome.GetSampleImage(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Samples" / "Tetris" / "Picture.png");
			if (!sample)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(sample);
		CHECK(sample->getDesc().width == ProjectThumbnail::c_Width);
		CHECK(sample->getDesc().height == ProjectThumbnail::c_Height);
		CHECK(welcome.GetSampleImage({}) == nullptr);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture waits for every glyph of the game UI's text")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailUIText") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		// One centered line of red text with more distinct glyphs than a frame rasterizes, seen by the scene's camera (the
		// game's screen-space UI shows in the scene camera's view): drawn before they are all in the atlas, the line would have
		// gaps where glyphs are missing.
		run("entity.create", { { "name", "Camera" }, { "components", { { "Transform", { { "Translation", { 0.0, 1.0, 5.0 } } } },
			{ "Camera", { { "Primary", true } } } } } });
		const nlohmann::json text = run("ui.create", { { "type", "text" }, { "text", "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789" },
			{ "anchor", "middleCenter" }, { "size", { 1800, 120 } } });
		run("component.set", { { "entity", text["entity"] }, { "component", "UIText" }, { "values", { { "Color", { 1.0, 0.0, 0.0, 1.0 } },
			{ "FontSize", 40.0 }, { "Alignment", "Center" } } } });
		run("scene.saveAs", { { "path", "Scenes/Text.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(ProjectThumbnail::GetFile(directory));
		REQUIRE(png);
		const std::optional<ReadbackImage> image = ImageReader::DecodeRGBA8(*png);
		REQUIRE(image);
		std::vector<bool> redColumns(image->Width, false);
		for (uint32_t y = 0; y < image->Height; y++)
		{
			for (uint32_t x = 0; x < image->Width; x++)
			{
				const glm::u8vec4 pixel = Tests::GetPixelRGBA8(*image, x, y);
				if (pixel.r > 150 && pixel.g < 90 && pixel.b < 90)
					redColumns[x] = true;
			}
		}
		const auto first = std::find(redColumns.begin(), redColumns.end(), true);
		REQUIRE(first != redColumns.end());
		const uint32_t left = static_cast<uint32_t>(first - redColumns.begin());
		const uint32_t right = static_cast<uint32_t>(redColumns.rend() - std::find(redColumns.rbegin(), redColumns.rend(), true)) - 1;
		CAPTURE(left);
		CAPTURE(right);
		// The whole line, centered (its middle within 2% of the picture's), without gaps: each of 16 spans across it, about
		// four characters wide, holds red.
		const float middle = (static_cast<float>(left) + static_cast<float>(right)) * 0.5f;
		CHECK(std::abs(middle - static_cast<float>(image->Width) * 0.5f) < static_cast<float>(image->Width) * 0.02f);
		constexpr uint32_t c_Spans = 16;
		for (uint32_t span = 0; span < c_Spans; span++)
		{
			const uint32_t begin = left + (right - left) * span / c_Spans;
			const uint32_t end = left + (right - left) * (span + 1) / c_Spans;
			CAPTURE(span);
			CHECK(std::find(redColumns.begin() + begin, redColumns.begin() + end + 1, true) != redColumns.begin() + end + 1);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture and prefab thumbnails wait until their mesh renderers reached the GPU")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailBacklog") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		// A group of an unlit red cube in the middle, a cube on the right and, on the left, more mesh renderers than a scene's
		// GPU copy takes in two frames, which it takes first (the newest entities are the first the render scene meets); too
		// small to be drawn, they keep the GPU's work small.
		constexpr uint32_t c_Parts = 4096;
		AssetMetadata metadata;
		metadata.Type = AssetType::Mesh;
		metadata.Name = "Parts";
		const AssetHandle parts = context.GetAssetManager()->AddMemoryAsset(Tests::CreateCubeOfParts(1.0f, c_Parts, BuiltinAssets::DefaultMaterial), metadata);
		const std::optional<UUID> red = UUIDFromJson(run("material.create", { { "path", "Materials/Red.stmat" },
			{ "properties", { { "BaseColor", { 1.0, 0.0, 0.0, 1.0 } }, { "Unlit", true } } } })["asset"]);
		REQUIRE(red);
		Scene& scene = *context.GetActiveScene();
		Tests::AddNeutralPostProcess(scene);
		Tests::AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 3.0f, false);
		Entity group = scene.CreateEntity("Group");
		// The group carries the neutral Post Process, so the prefab's thumbnail shows the unlit cube's red as it is: without
		// one, the thumbnail's automatic exposure brightens the unlit cube under the preview's dim sky until Filmic's shoulder
		// takes its red toward white.
		Entity look = scene.FindEntityByName("PostProcess");
		REQUIRE(look);
		std::vector<Entity> members = { look, Tests::AddMesh(scene, BuiltinAssets::CubeMesh, *red, glm::vec3(0.0f), "Red"),
			Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(2.0f, 0.0f, 0.0f), "Right") };
		const std::vector<Entity> backlog = Tests::AddUploadBacklog(scene, parts, c_Parts, glm::vec3(-2.0f, 0.0f, 0.0f), 1.0e-3f);
		members.insert(members.end(), backlog.begin(), backlog.end());
		for (Entity member : members)
			REQUIRE(scene.SetParent(member, group));
		const auto isRed = [](const glm::u8vec4& pixel) { return pixel.r > 150 && pixel.g < 80 && pixel.b < 80; };

		// The project's picture, from the editor camera (the scene has none) looking at the red cube.
		run("camera.set", { { "position", { 0.0, 0.0, 8.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Group.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(ProjectThumbnail::GetFile(directory));
		REQUIRE(png);
		const std::optional<ReadbackImage> picture = ImageReader::DecodeRGBA8(*png);
		REQUIRE(picture);
		CHECK(isRed(Tests::GetPixelRGBA8(*picture, picture->Width / 2, picture->Height / 2)));

		// The group as a prefab: its thumbnail frames all of it, the red cube in the middle.
		const std::optional<UUID> prefabHandle = UUIDFromJson(run("prefab.create", { { "entities", { UUIDToJson(group.GetUUID()) } }, { "path", "Prefabs/Group.stprefab" } })["asset"]);
		REQUIRE(prefabHandle);
		const AssetHandle prefab = *prefabHandle;
		ThumbnailCache& thumbnails = *context.GetThumbnails();
		REQUIRE(frameUntil([&]()
		{
			thumbnails.Request(prefab);
			return thumbnails.GetState(prefab) == ThumbnailState::Ready || thumbnails.GetState(prefab) == ThumbnailState::Unavailable;
		}));
		CHECK(thumbnails.GetState(prefab) == ThumbnailState::Ready);
		nvrhi::ITexture* thumbnail = thumbnails.Request(prefab);
		REQUIRE(thumbnail);
		CHECK(isRed(ReadCenterAndCorner(thumbnail).first));
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture of a TAA scene settles its history, and thumbnails draw TAA with FXAA")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailTAA") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		Entity cube = Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");

		// The project's picture: the capture renderer's last frame is the eighth of its history, the mean of the jitter's phases.
		run("camera.set", { { "position", { 0.0, 1.0, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		CHECK(captureRenderer->GetStats().TemporalAntiAliasing);
		CHECK(captureRenderer->GetStats().TemporalFrames == c_TemporalSettleFrames);

		// A prefab of the cube with the post-processing: its thumbnail is a single frame, drawn with FXAA.
		const std::optional<UUID> prefabHandle = UUIDFromJson(run("prefab.create", { { "entities", { UUIDToJson(cube.GetUUID()), UUIDToJson(postProcessEntity.GetUUID()) } },
			{ "path", "Prefabs/Cube.stprefab" } })["asset"]);
		REQUIRE(prefabHandle);
		ThumbnailCache& thumbnails = *context.GetThumbnails();
		REQUIRE(frameUntil([&]()
		{
			thumbnails.Request(*prefabHandle);
			return thumbnails.GetState(*prefabHandle) == ThumbnailState::Ready || thumbnails.GetState(*prefabHandle) == ThumbnailState::Unavailable;
		}));
		CHECK(thumbnails.GetState(*prefabHandle) == ThumbnailState::Ready);
		REQUIRE(thumbnails.GetRenderer());
		CHECK_FALSE(thumbnails.GetRenderer()->GetStats().TemporalAntiAliasing);
		CHECK(thumbnails.GetRenderer()->GetTemporalHistoryTexture() == nullptr);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture of a 100,000 lux scene waits for its pre-exposure to settle")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailPreExposure") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		// Without temporal anti-aliasing the picture would be its first complete frame, drawn at a pre-exposure of 1.
		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = false;
		postProcess.AutoExposure = true;
		postProcess.AutoExposureMaxEV = 16.0f;
		uint32_t suns = 0;
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
		{
			light.Intensity = 100000.0f;
			scene.GetRegistry().patch<DirectionalLightComponent>(entity);
			suns++;
		}
		if (suns == 0)
			Tests::AddSun(scene, glm::vec3(0.3f, -1.0f, 0.2f), 100000.0f);
		Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		Tests::AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.5f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(200.0f);
		run("camera.set", { { "position", { 0.0, 1.0, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		CHECK_FALSE(captureRenderer->GetStats().TemporalAntiAliasing);
		CHECK(captureRenderer->GetStats().PreExposureSettled);
		CHECK(captureRenderer->GetStats().PreExposure <= 1.0f / 64.0f); // Far from the 1 it started at
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture takes its first complete frame with the sun's shadows")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailShadows") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		// Nothing to wait for (a fixed exposure, no temporal anti-aliasing, built-in meshes, stable cascades): the picture is its
		// first frame's.
		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = false;
		postProcess.AutoExposure = false;
		uint32_t suns = 0;
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
		{
			light.CastShadows = true;
			scene.GetRegistry().patch<DirectionalLightComponent>(entity);
			suns++;
		}
		if (suns == 0)
			Tests::AddSun(scene, glm::vec3(0.3f, -1.0f, 0.2f), 3.0f);
		Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		Tests::AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.5f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(200.0f);
		run("camera.set", { { "position", { 0.0, 1.0, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		CHECK_FALSE(captureRenderer->GetStats().TemporalAntiAliasing);
		CHECK(captureRenderer->GetStats().CascadeCount > 0);
		CHECK(captureRenderer->GetStats().ScreenShadows);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A project picture waits for GI to settle")
	{
		// A scene whose Post Process asks for global illumination, in a new project (High: its row runs it): the picture's frame
		// has the field settled and joined. The capture renderer voxelizes the whole scene in its first frame, so the picture waits
		// only for scenes past the voxelizer's per-frame limits (ProjectThumbnail::c_MaxGIFrames): this one, with nothing else to
		// wait for (no sun shadows, whose fit takes frames; no automatic exposure; nothing loading), so a picture that did not
		// wait would show the field pending.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailGlobalIllumination") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = false;
		postProcess.AutoExposure = false;
		postProcess.GlobalIllumination = true;
		scene.GetRegistry().patch<PostProcessComponent>(postProcessEntity);
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
		{
			light.CastShadows = false;
			scene.GetRegistry().patch<DirectionalLightComponent>(entity);
		}
		Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		Tests::AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.5f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		constexpr uint32_t c_Parts = RenderData::c_VoxelItemMaxSubmesh + 1;
		AssetMetadata metadata;
		metadata.Type = AssetType::Mesh;
		metadata.Name = "Parts";
		const AssetHandle parts = context.GetAssetManager()->AddMemoryAsset(Tests::CreateCubeOfParts(1.0f, c_Parts, BuiltinAssets::DefaultMaterial), metadata);
		Tests::AddVoxelizerBacklog(scene, parts, c_Parts, glm::vec3(0.0f, 1.0f, 3.0f));
		run("camera.set", { { "position", { 2.0, 1.5, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		// The picture's frame is the capture renderer's last: settled, after the frames the voxelizer's limits took.
		CHECK(captureRenderer->GetStats().GlobalIllumination);
		CHECK_FALSE(captureRenderer->GetStats().GlobalIlluminationPending);
		CHECK(captureRenderer->GetStats().GlobalIlluminationSettled);
		CHECK(captureRenderer->GetStats().GIQueuedRegions == 0);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture of a scene with FXAA shows its reflections, spatial and traced")
	{
		// At the project's High quality the reflections are Spatial: they read the previous frame's color, which the picture's
		// first frame and the frame after each wait (which starts the history again) lack. Without TAA nothing else renders the
		// view again: the picture must wait for them, as captures do.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailReflections") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
		postProcess.ScreenSpaceReflections = true;
		postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
		Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		Tests::AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.5f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		run("camera.set", { { "position", { 0.0, 1.0, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		const SceneRendererStats& stats = captureRenderer->GetStats();
		REQUIRE(stats.Quality.Reflections == ReflectionsQuality::Spatial);
		CHECK_FALSE(stats.TemporalAntiAliasing);
		CHECK(stats.ScreenSpaceReflections);
		CHECK_FALSE(stats.ScreenSpaceReflectionsPending);

		// With traced ones it waits for what rays go through, never keeping the screen-space ones that stand in for them; a graphics
		// card without ray tracing has nothing to wait for.
		run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Custom" }, { "Reflections", "Traced" } } } });
		scene.CreateEntity("Change");
		run("scene.save", nlohmann::json::object());
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));
		REQUIRE(captureRenderer == context.GetViewport().GetCaptureRenderer());
		const SceneRendererStats& traced = captureRenderer->GetStats();
		REQUIRE(traced.Quality.Reflections == ReflectionsQuality::Traced);
		CHECK_FALSE(traced.TracedReflectionsPending);
		CHECK(traced.TracedReflections == gpu.GetDevice().GetInfo().SupportsRayQuery);
		CHECK(traced.ScreenSpaceReflections == !gpu.GetDevice().GetInfo().SupportsRayQuery);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prefab's thumbnail draws every shadow view of its point and spot lights in the frame")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUThumbnailLocalShadows") / "Game";
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		const auto run = [&](std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::RunCommandToCompletion(context, commands, name, parameters);
		};
		const auto frameUntil = [&](const std::function<bool()>& condition)
		{
			for (int frame = 0; frame < 3000 && !condition(); frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				context.Update(Timestep(1.0f / 60.0f));
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return condition();
		};
		run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		REQUIRE(frameUntil([&]() { return !context.GetProjectThumbnail().IsPending(); }));

		// Thumbnails draw at their own quality whatever the project's: Ultra here.
		run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Ultra" } } } });
		// A cube under three shadowed point lights: 18 views, more than a frame draws where lighting updates are spread.
		nlohmann::json entities = nlohmann::json::array();
		entities.push_back(run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"]);
		for (int lamp = 0; lamp < 3; lamp++)
		{
			entities.push_back(run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "CastShadows", true }, { "Range", 6.0 } } },
				{ "Transform", { { "Translation", { static_cast<double>(lamp) - 1.0, 2.0, 0.5 } } } } } } })["id"]);
		}
		const std::optional<UUID> prefabHandle = UUIDFromJson(run("prefab.create", { { "entities", entities }, { "path", "Prefabs/Lamps.stprefab" } })["asset"]);
		REQUIRE(prefabHandle);
		ThumbnailCache& thumbnails = *context.GetThumbnails();
		REQUIRE(frameUntil([&]()
		{
			thumbnails.Request(*prefabHandle);
			return thumbnails.GetState(*prefabHandle) == ThumbnailState::Ready || thumbnails.GetState(*prefabHandle) == ThumbnailState::Unavailable;
		}));
		CHECK(thumbnails.GetState(*prefabHandle) == ThumbnailState::Ready);
		const SceneRenderer* renderer = thumbnails.GetRenderer();
		REQUIRE(renderer);
		CHECK_FALSE(renderer->GetSpecification().SpreadLightingUpdates);
		CHECK(renderer->GetQuality() == SceneRendererSpecification::ForThumbnails().Quality);
		CHECK(renderer->GetStats().ShadowMapSize == 1024);
		CHECK_FALSE(renderer->GetStats().GPUDriven);
		// Its frames draw every view that is not up to date (the last one may have had none left to draw).
		CHECK(renderer->GetStats().LocalShadowLights == 3);
		CHECK(renderer->GetStats().LocalShadowViewsPending == 0);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture of a TAA scene settles its history also after waiting its frames for what stays incomplete")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUProjectPictureTAA") / "Project").parent_path();
		// Fine stripes, whose finer levels a view close to them wants.
		constexpr uint32_t size = 1024;
		std::vector<uint8_t> pixels(size * size * 4, 255);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const uint8_t value = (x / 4) % 2 == 0 ? 40 : 220;
				for (uint32_t channel = 0; channel < 3; channel++)
					pixels[(static_cast<size_t>(y) * size + x) * 4 + channel] = value;
			}
		}
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Stripes.png", Tests::EncodePNG(size, size, pixels)));
		ThumbnailHarness harness(gpu, project);
		const AssetHandle stripes = harness.Find("Textures/Stripes.png");
		const nlohmann::json material = harness.Run("material.create", { { "path", "Materials/Stripes.stmat" },
			{ "properties", { { "BaseColorMap", UUIDToJson(stripes) }, { "Unlit", true } } } })["asset"];

		// A wall of the stripes filling the camera's view, drawn with TAA.
		harness.Run("scene.new", { { "name", "Picture" }, { "force", true } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Transform", { { "Translation", { 0.0, 0.0, 2.0 } } } },
			{ "Camera", { { "Primary", true } } } } } });
		harness.Run("entity.create", { { "name", "Wall" }, { "components", { { "Transform", { { "Scale", { 8.0, 8.0, 1.0 } } } },
			{ "MeshRenderer", { { "Mesh", "Builtin/Quad" }, { "Material", material } } } } } });
		harness.Run("entity.create", { { "name", "Post Process" }, { "components", { { "PostProcess", { { "AntiAliasingMethod", "TAA" } } } } } });

		// Within 10 KB of textures the stripes never get the levels the view wants: the picture waits its frames for them and is
		// then taken as it is, but only once the history holds the jitter's phases of those frames.
		harness.Run("asset.setBudget", { { "gpuTexturesMB", 0.01 } });
		harness.Run("scene.saveAs", { { "path", "Scenes/Picture.stscene" } });
		for (int frame = 0; frame < 3000 && harness.Context.GetProjectThumbnail().IsPending(); frame++)
		{
			harness.Frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE_FALSE(harness.Context.GetProjectThumbnail().IsPending());
		REQUIRE(FileSystem::Exists(ProjectThumbnail::GetFile(project)));
		ViewportRenderer* captureRenderer = harness.Context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		CHECK(captureRenderer->CountTexturesBelowWanted() > 0);
		CHECK(captureRenderer->GetStats().TemporalAntiAliasing);
		CHECK(captureRenderer->GetStats().TemporalFrames == c_TemporalSettleFrames);
		harness.Run("asset.setBudget", { { "reset", true } });
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The project's picture shows the levels its textures stream in, and the game's text as a game window shows it")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUProjectPicture") / "Project").parent_path();
		// Black and white stripes 16 texels wide, which the 32x32 mip tail averages to gray (see the thumbnail test above).
		constexpr uint32_t size = 1024;
		std::vector<uint8_t> pixels(size * size * 4, 255);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const uint8_t value = (x / 16) % 2 == 0 ? 0 : 255;
				for (uint32_t channel = 0; channel < 3; channel++)
					pixels[(static_cast<size_t>(y) * size + x) * 4 + channel] = value;
			}
		}
		REQUIRE(FileSystem::WriteBytes(project / "Assets" / "Textures" / "Stripes.png", Tests::EncodePNG(size, size, pixels)));
		ThumbnailHarness harness(gpu, project);
		const AssetHandle stripes = harness.Find("Textures/Stripes.png");
		const nlohmann::json material = harness.Run("material.create", { { "path", "Materials/Stripes.stmat" },
			{ "properties", { { "BaseColorMap", UUIDToJson(stripes) }, { "Unlit", true } } } })["asset"];

		// A wall of the stripes filling the camera's view and the game's score over it, in red: a HUD sized in pixels.
		harness.Run("scene.new", { { "name", "Picture" }, { "force", true } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Transform", { { "Translation", { 0.0, 0.0, 2.0 } } } },
			{ "Camera", { { "Primary", true } } } } } });
		harness.Run("entity.create", { { "name", "Wall" }, { "components", { { "Transform", { { "Scale", { 8.0, 8.0, 1.0 } } } },
			{ "MeshRenderer", { { "Mesh", "Builtin/Quad" }, { "Material", material } } } } } });
		harness.Run("entity.create", { { "name", "Score" }, { "components", { { "Text", { { "Text", "SCORE" }, { "Color", { 1.0, 0.0, 0.0, 1.0 } },
			{ "FontSize", 48.0 }, { "ScreenSpace", true }, { "ScreenAnchor", { 0.5, 0.25 } } } } } } });
		harness.Run("scene.saveAs", { { "path", "Scenes/Picture.stscene" } });
		for (int frame = 0; frame < 3000 && harness.Context.GetProjectThumbnail().IsPending(); frame++)
		{
			harness.Frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE_FALSE(harness.Context.GetProjectThumbnail().IsPending());
		const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(ProjectThumbnail::GetFile(project));
		REQUIRE(png);
		const std::optional<ReadbackImage> image = ImageReader::DecodeRGBA8(*png);
		REQUIRE(image);
		REQUIRE(image->Width == ProjectThumbnail::c_Width);
		REQUIRE(image->Height == ProjectThumbnail::c_Height);

		// The stripes, not the tail's gray, across the lower middle of the picture.
		int darkest = 255;
		int brightest = 0;
		for (uint32_t x = image->Width * 3 / 8; x < image->Width * 5 / 8; x++)
		{
			const glm::u8vec4 pixel = Tests::GetPixelRGBA8(*image, x, image->Height * 3 / 4);
			darkest = std::min(darkest, static_cast<int>(pixel.g));
			brightest = std::max(brightest, static_cast<int>(pixel.g));
		}
		CAPTURE(darkest);
		CAPTURE(brightest);
		CHECK(brightest - darkest > 50); // Exposed by the scene's mean: white shows near 90, and the tail as one gray as bright

		// The score's capitals span about 0.7 of their 48-pixel em in a window 810 pixels tall, 4% of the picture's height
		// (11 rows of 270); rendered at the picture's own 270 rows they would cover 12% (34 rows).
		uint32_t firstRow = image->Height;
		uint32_t lastRow = 0;
		for (uint32_t y = 0; y < image->Height; y++)
		{
			for (uint32_t x = 0; x < image->Width; x++)
			{
				const glm::u8vec4 pixel = Tests::GetPixelRGBA8(*image, x, y);
				if (pixel.r > 150 && pixel.g < 90 && pixel.b < 90)
				{
					firstRow = std::min(firstRow, y);
					lastRow = std::max(lastRow, y);
				}
			}
		}
		REQUIRE(firstRow <= lastRow);
		const uint32_t textRows = lastRow - firstRow + 1;
		CAPTURE(textRows);
		CHECK(textRows >= 6);
		CHECK(textRows <= 18);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Closing the project never waits for texture thumbnails whose reads have not started")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// One I/O thread, which the test keeps busy (as long reads of other work would): the thumbnail's read stays queued.
		Tests::ScopedJobSystem jobs(2, 1);
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailClose") / "Project").parent_path();
		ThumbnailHarness harness(gpu, project);
		const AssetHandle checker = harness.Find("Textures/Checker.png");
		harness.RequestUntilIdle({}); // The index of the cached thumbnails is read (on the I/O thread) before any work starts
		auto started = std::make_shared<std::atomic<bool>>(false);
		auto release = std::make_shared<std::atomic<bool>>(false);
		JobSystem::SubmitIO([started, release]()
		{
			started->store(true);
			// Lets go after a while on its own, so a close that waits for the read ends too (and fails the check below).
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!release->load() && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		});
		REQUIRE(Tests::WaitUntil([&]() { return started->load(); }, std::chrono::seconds(10)));
		harness.Thumbnails().Request(checker);
		harness.Frame();
		REQUIRE(harness.Thumbnails().IsBusy());

		const auto start = std::chrono::steady_clock::now();
		harness.Context.CloseProject();
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		release->store(true);
		CHECK_MESSAGE(seconds < 2.0, "Closing the project took ", seconds, " s");
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A model whose skeleton stands it up shows upright in its thumbnail and the Asset tab's preview")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("GPUThumbnailRestPose") / "Project").parent_path();
		ThumbnailHarness harness(gpu, project);
		// A Z-up file: in its bind pose the arm lies along +Z, its skeleton's Z_UP-like armature stands it along +Y.
		const std::filesystem::path source = Tests::CreateTemporaryDirectory("GPUThumbnailRestPoseSource") / "StandingArm.gltf";
		REQUIRE(FileSystem::WriteBytes(source, Tests::CreateSkinnedArmGltf(Tests::ZUpArmOptions())));
		const nlohmann::json imported = harness.Run("asset.import", { { "file", FileSystem::ToUTF8(source) }, { "directory", "Models" } });
		const AssetHandle model = *UUIDFromJson(imported["asset"]);

		// The bounding box of the arm's silhouette: the pixels that differ from their left neighbor by more than the preview
		// sky's gradients, the vignette and the output's dither do (the sky changes smoothly along a row; the arm's left and
		// right edges are steps). Taller than wide when the arm stands.
		auto standing = [](nvrhi::ITexture* texture)
		{
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(texture, image));
			uint32_t left = image.Width;
			uint32_t right = 0;
			uint32_t top = image.Height;
			uint32_t bottom = 0;
			for (uint32_t y = 0; y < image.Height; y++)
			{
				for (uint32_t x = 1; x < image.Width; x++)
				{
					const glm::u8vec4 pixel = Tests::GetPixelRGBA8(image, x, y);
					const glm::u8vec4 neighbor = Tests::GetPixelRGBA8(image, x - 1, y);
					int difference = 0;
					for (int channel = 0; channel < 3; channel++)
						difference += std::abs(static_cast<int>(pixel[channel]) - static_cast<int>(neighbor[channel]));
					if (difference <= 24)
						continue;
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = std::max(bottom, y);
				}
			}
			REQUIRE(left <= right);
			INFO("the arm covers (", left, ", ", top, ") to (", right, ", ", bottom, ") of ", image.Width, "x", image.Height);
			return bottom - top > 2 * (right - left);
		};

		harness.RequestUntilIdle({ model });
		REQUIRE(harness.Thumbnails().GetState(model) == ThumbnailState::Ready);
		CHECK(standing(harness.Thumbnails().Request(model)));

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		nvrhi::ITexture* preview = nullptr;
		do
		{
			preview = harness.Thumbnails().RequestPreview(model, 256);
			harness.Frame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		while ((harness.Thumbnails().IsBusy() || harness.Thumbnails().GetStats().PreviewsRendered == 0) && std::chrono::steady_clock::now() < deadline);
		preview = harness.Thumbnails().RequestPreview(model, 256);
		REQUIRE(harness.Thumbnails().GetStats().PreviewsRendered == 1);
		REQUIRE(preview);
		CHECK(preview->getDesc().width == 256);
		CHECK(standing(preview));
		CHECK(harness.Thumbnails().GetStats().Failed == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
