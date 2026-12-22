#include "Editor/AuditProbeBake.h"

#include "Editor/ProbeBake.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureFormat.h"

#include <glm/gtc/packing.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	namespace
	{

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

	}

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

}
