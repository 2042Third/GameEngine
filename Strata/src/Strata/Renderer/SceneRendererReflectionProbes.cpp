#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Core/Log.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/ReflectionProbeOrder.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/RoomList.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <string>

// Reflection probes (ReflectionProbeComponent; DeveloperGuide "Reflections"). Each frame the renderer gathers the probes in
// view, keeps SceneRendererSpecification::MaxReflectionProbes of them (ReflectionProbeOrder: the boxes holding the camera, then
// the nearest) and shades with those whose capture is in its cube array, listed in the shading order (higher priority, then the
// smaller box). A capture (an equirectangular HDR texture asset) is requested
// through the frame's resolve cache, held whole in the texture streamer until it is converted (TextureStreamer::Hold: nothing
// draws it, so nothing else would raise its levels), then converted on the GPU into a slot: a cube with its levels, filtered
// into the slot's prefiltered levels as the sky's environment is, and integrated into the slot's irradiance cube; a room
// probe's baked light by place (ReflectionProbeComponent::RoomLight) goes with its capture into the same slot. The
// slot keeps it while the scene shows (the probe cache: a third cache besides the environment's and the glyph atlases' that
// keeps what assets became across frames), so the texture drops to its mip tail again.

namespace Strata
{

	namespace
	{

		constexpr nvrhi::Format c_ReflectionProbeFormat = nvrhi::Format::RGBA16_FLOAT;
		// The capture's cube is integrated into the irradiance cube from its 32-texel level (2 at 128, 3 at 256): each texel
		// of that level is 2.8 degrees across, finer than a window seen from a room's middle, and its 6,144 texels times the
		// irradiance cube's 1,734 are 10.7 million terms a conversion.
		constexpr uint32_t c_ProbeIrradianceSize = 32;
		constexpr uint32_t c_NoSlot = std::numeric_limits<uint32_t>::max();

		uint32_t GetProbeIrradianceLevel(uint32_t size)
		{
			return RenderData::GetReflectionProbeMipChain(size) - RenderData::GetReflectionProbeMipChain(c_ProbeIrradianceSize);
		}

		// A probe in view, ranked for the frame's list.
		struct ProbeCandidate
		{
			int32_t Priority = 0;
			double Volume = 0.0;
			uint32_t Entity = 0;
			AssetHandle Capture = 0;
			int32_t Override = -1; // Its capture's index among the frame's ReflectionProbeCaptures, or -1: its own Capture
			ReflectionProbeBox Box;
			double Distance = 0.0; // From the camera to the box (0 inside it)
			bool Held = false;     // A slot of the shown cubes holds its capture
			float BlendDistance = 0.0f;
			float Intensity = 0.0f;
			bool BoxProjection = true;
			AssetHandle RoomLight = 0; // A closed room's light by place, which lights its box's surfaces where they are; 0: none
		};

		ReflectionProbeOrder::Rank GetRank(const ProbeCandidate& candidate)
		{
			return ReflectionProbeOrder::Rank { candidate.Priority, candidate.Volume, candidate.Entity, candidate.Distance, candidate.Held };
		}

		float FiniteAtLeast(float value, float minimum)
		{
			return std::isfinite(value) ? std::max(value, minimum) : minimum;
		}

	}

	nvrhi::ITexture* SceneRenderer::GetBoundReflectionProbes() const
	{
		return m_ReflectionProbes ? m_ReflectionProbes->Array.Get() : Renderer::GetBlackCubeArrayTexture();
	}

	nvrhi::ITexture* SceneRenderer::GetBoundReflectionProbeIrradiance() const
	{
		return m_ReflectionProbes ? m_ReflectionProbes->Irradiance.Get() : Renderer::GetBlackCubeArrayTexture();
	}

	nvrhi::ITexture* SceneRenderer::GetBoundRoomLight() const
	{
		return m_ReflectionProbes ? m_ReflectionProbes->RoomLight.Get() : Renderer::GetBlack3DTexture();
	}

	void SceneRenderer::ReleaseReflectionProbeState(std::optional<ReflectionProbeState>& state)
	{
		if (!state)
			return;
		// Frames still in flight may sample the array: released once the GPU is done with them.
		std::vector<nvrhi::ResourceHandle> released;
		released.emplace_back(state->Array.Get());
		released.emplace_back(state->Scratch.Get());
		released.emplace_back(state->Irradiance.Get());
		released.emplace_back(state->RoomLight.Get());
		Renderer::ReleaseDeferred(std::move(released));
		state.reset();
	}

	void SceneRenderer::ReleaseReflectionProbes()
	{
		ReleaseReflectionProbeState(m_ReflectionProbes);
		ReleaseReflectionProbeState(m_ReflectionProbesNext);
		m_ReflectionProbeHolds.clear();
		m_ReflectionProbeList.clear();
		m_ReflectionProbeConversions.clear();
	}

	void SceneRenderer::ReleaseStaleReflectionProbeHolds()
	{
		const uint64_t frame = Renderer::GetFrameNumber();
		std::erase_if(m_ReflectionProbeHolds, [frame](const auto& entry) { return entry.second.Frame + 1 < frame; });
	}

	bool SceneRenderer::EnsureReflectionProbeResources()
	{
		const uint32_t slots = std::min(m_Specification.MaxReflectionProbes, RenderData::c_MaxReflectionProbes);
		const uint32_t size = m_Specification.Quality.ReflectionProbeResolution;
		const auto hasSlots = [slots](const std::optional<ReflectionProbeState>& state) { return state && static_cast<uint32_t>(state->Slots.size()) == slots; };
		const auto fits = [&](const std::optional<ReflectionProbeState>& state) { return hasSlots(state) && state->Array->getDesc().width == size; };
		if (fits(m_ReflectionProbes))
		{
			// Back at the shown cubes' size before the new ones took over: those are dropped.
			ReleaseReflectionProbeState(m_ReflectionProbesNext);
			return true;
		}
		if (fits(m_ReflectionProbesNext))
			return true;
		ReleaseReflectionProbeState(m_ReflectionProbesNext); // Made for another size or slot count: of no use now
		if (!m_ProbeIrradiancePipeline)
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Compute;
			layoutDesc.bindings = {
				nvrhi::BindingLayoutItem::Texture_SRV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::ProbeIrradianceParameters))
			};
			m_ProbeIrradianceLayout = Renderer::GetPipelines().GetBindingLayout(layoutDesc);
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("IBL/ProbeIrradiance.comp");
			desc.bindingLayouts = { m_ProbeIrradianceLayout };
			m_ProbeIrradiancePipeline = desc.CS && m_ProbeIrradianceLayout ? Renderer::GetPipelines().GetComputePipeline(desc) : nullptr;
			if (!m_ProbeIrradiancePipeline)
			{
				m_Errors.Report("failed to create the reflection probes' irradiance pipeline; the scene is lit without its probes");
				return false;
			}
		}
		if (!m_RoomLightPipeline)
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Compute;
			layoutDesc.bindings = {
				nvrhi::BindingLayoutItem::Texture_SRV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(0, sizeof(RenderData::RoomLightParameters))
			};
			m_RoomLightLayout = Renderer::GetPipelines().GetBindingLayout(layoutDesc);
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("IBL/RoomLight.comp");
			desc.bindingLayouts = { m_RoomLightLayout };
			m_RoomLightPipeline = desc.CS && m_RoomLightLayout ? Renderer::GetPipelines().GetComputePipeline(desc) : nullptr;
			if (!m_RoomLightPipeline)
			{
				m_Errors.Report("failed to create the room probes' light pipeline; the scene is lit without its probes");
				return false;
			}
		}

		nvrhi::TextureDesc arrayDesc;
		arrayDesc.width = size;
		arrayDesc.height = size;
		arrayDesc.arraySize = 6 * slots;
		arrayDesc.mipLevels = RenderData::c_ReflectionProbeMipCount;
		arrayDesc.dimension = nvrhi::TextureDimension::TextureCubeArray;
		arrayDesc.format = c_ReflectionProbeFormat;
		arrayDesc.isUAV = true;
		arrayDesc.debugName = m_Specification.DebugName + ".ReflectionProbes";
		arrayDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		arrayDesc.keepInitialState = true;
		nvrhi::TextureDesc scratchDesc = arrayDesc;
		scratchDesc.arraySize = 6;
		scratchDesc.mipLevels = RenderData::GetReflectionProbeMipChain(size);
		scratchDesc.dimension = nvrhi::TextureDimension::TextureCube;
		scratchDesc.debugName = m_Specification.DebugName + ".ReflectionProbeCapture";
		nvrhi::TextureDesc irradianceDesc = arrayDesc;
		irradianceDesc.width = RenderData::c_ReflectionProbeIrradianceSize;
		irradianceDesc.height = RenderData::c_ReflectionProbeIrradianceSize;
		irradianceDesc.mipLevels = 1;
		irradianceDesc.debugName = m_Specification.DebugName + ".ReflectionProbeIrradiance";
		nvrhi::TextureHandle array = m_Device->createTexture(arrayDesc);
		nvrhi::TextureHandle scratch = array ? m_Device->createTexture(scratchDesc) : nullptr;
		nvrhi::TextureHandle irradiance = scratch ? m_Device->createTexture(irradianceDesc) : nullptr;
		nvrhi::TextureDesc roomLightDesc = arrayDesc;
		roomLightDesc.width = RenderData::c_RoomLightWidth;
		roomLightDesc.height = RenderData::c_RoomLightRows;
		roomLightDesc.depth = RenderData::c_RoomLightGrid.z * slots;
		roomLightDesc.arraySize = 1;
		roomLightDesc.mipLevels = 1;
		roomLightDesc.dimension = nvrhi::TextureDimension::Texture3D;
		roomLightDesc.debugName = m_Specification.DebugName + ".RoomLight";
		nvrhi::TextureHandle roomLight = irradiance ? m_Device->createTexture(roomLightDesc) : nullptr;
		if (!array || !scratch || !irradiance || !roomLight)
		{
			if (hasSlots(m_ReflectionProbes))
				m_Errors.Report(fmt::format("failed to create the cube array of {} reflection probes at {} texels; the probes keep their cubes of {}", slots, size,
					m_ReflectionProbes->Array->getDesc().width));
			else
				m_Errors.Report(fmt::format("failed to create the cube array of {} reflection probes; the scene is lit without its probes", slots));
			return false;
		}
		ReflectionProbeState state;
		state.Array = std::move(array);
		state.Scratch = std::move(scratch);
		state.Irradiance = std::move(irradiance);
		state.RoomLight = std::move(roomLight);
		state.Slots.resize(slots);
		if (hasSlots(m_ReflectionProbes))
		{
			// A new resolution: the shown cubes keep shading while these are filled, each capture in the slot it has there.
			for (uint32_t index = 0; index < slots; index++)
			{
				const ReflectionProbeSlot& shown = m_ReflectionProbes->Slots[index];
				state.Slots[index].Capture = shown.Capture;
				state.Slots[index].RoomLight = shown.RoomLight;
				state.Slots[index].LastUsed = shown.LastUsed;
			}
			m_ReflectionProbesNext = std::move(state);
			return true;
		}
		ReleaseReflectionProbes();
		m_ReflectionProbes = std::move(state);
		return true;
	}

	bool SceneRenderer::GatherReflectionProbes(Scene& scene, const SceneCamera& camera, std::span<const ReflectionProbeCaptureOverride> captures)
	{
		ST_PROFILE_FUNCTION();
		m_ReflectionProbeList.clear();
		m_ReflectionProbeConversions.clear();
		const uint32_t maxProbes = std::min(m_Specification.MaxReflectionProbes, RenderData::c_MaxReflectionProbes);

		// The probes in view; any probe with a capture at all keeps the cache (its slots) for when it comes into view.
		std::vector<ProbeCandidate> candidates;
		bool sceneHasProbes = false;
		const Frustum frustum = GetCullFrustum(camera);
		for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
		{
			int32_t replaced = -1;
			for (size_t index = 0; index < captures.size() && replaced < 0; index++)
			{
				if (captures[index].Probe.GetScene() == &scene && captures[index].Probe.GetHandle() == entity && captures[index].Capture)
					replaced = static_cast<int32_t>(index);
			}
			if (maxProbes == 0 || !world.ActiveInHierarchy || (replaced < 0 && !probe.Capture.IsValid()))
				continue;
			sceneHasProbes = true;
			ProbeCandidate candidate;
			candidate.Priority = probe.Priority;
			candidate.Entity = static_cast<uint32_t>(entity);
			candidate.Capture = replaced >= 0 ? captures[replaced].Key : probe.Capture;
			candidate.Override = replaced;
			const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe, world.Matrix);
			if (!box)
				continue;
			candidate.Box = *box;
			candidate.Volume = static_cast<double>(box->Extents.x) * box->Extents.y * box->Extents.z;
			candidate.BlendDistance = FiniteAtLeast(probe.BlendDistance, 0.0f);
			candidate.Intensity = FiniteAtLeast(probe.Intensity, 0.0f);
			candidate.BoxProjection = probe.BoxProjection;
			// The light by place is a closed room's, its box the walls': in the open (a yard, a street) a probe lights every place
			// alike. It goes with the bake's capture: the bake that replaces one replaces both.
			if (probe.Room && probe.BoxProjection)
				candidate.RoomLight = replaced < 0 ? probe.RoomLight : captures[replaced].RoomLight ? captures[replaced].Key : AssetHandle(0);
			if (!frustum.IsSphereVisible(glm::vec3(world.Matrix[3]), glm::length(box->Extents)))
				continue;
			candidates.push_back(candidate);
		}
		if (!sceneHasProbes)
		{
			ReleaseReflectionProbes();
			return true;
		}
		if (candidates.empty())
		{
			ReleaseStaleReflectionProbeHolds(); // Nothing in this view waits for its capture
			return true;
		}
		// Without cubes of the quality's size (reported: the frame is degraded) the shown ones keep shading when they have the slots.
		const bool resources = EnsureReflectionProbeResources();
		if (!m_ReflectionProbes || m_ReflectionProbes->Slots.size() != maxProbes)
		{
			m_Stats.ReflectionProbesPending = static_cast<uint32_t>(std::min<size_t>(candidates.size(), maxProbes));
			return false;
		}
		// The probes kept (the boxes holding the camera, then the nearest, those already in a slot a little nearer:
		// ReflectionProbeOrder), in the shading order. Their captures are requested, placed and converted in the keeping order, so
		// after a load the room the camera stands in lights first (conversions are spread over frames).
		const glm::dvec3 cameraPosition = glm::dvec3(camera.Position);
		for (ProbeCandidate& candidate : candidates)
		{
			candidate.Distance = ReflectionProbeOrder::DistanceToBox(cameraPosition, candidate.Box.Center, candidate.Box.Axes, candidate.Box.Extents);
			// A slot without a light by place counts for a probe with one: its light may have been left out (below).
			candidate.Held = std::any_of(m_ReflectionProbes->Slots.begin(), m_ReflectionProbes->Slots.end(), [&candidate](const ReflectionProbeSlot& slot)
				{ return slot.Capture == candidate.Capture && (slot.RoomLight == candidate.RoomLight || !slot.RoomLight.IsValid()); });
		}
		if (candidates.size() > maxProbes)
		{
			// More in view than slots (rare): ReflectionProbeOrder::Select chooses, its result in the shading order.
			std::vector<ReflectionProbeOrder::Rank> ranks;
			ranks.reserve(candidates.size());
			for (const ProbeCandidate& candidate : candidates)
				ranks.push_back(GetRank(candidate));
			const std::vector<uint32_t> kept = ReflectionProbeOrder::Select(ranks, maxProbes);
			std::vector<ProbeCandidate> keptCandidates;
			keptCandidates.reserve(kept.size());
			for (const uint32_t index : kept)
				keptCandidates.push_back(candidates[index]);
			candidates = std::move(keptCandidates);
		}
		else
		{
			// Every one is kept: Select's order without its index lists.
			std::sort(candidates.begin(), candidates.end(),
				[](const ProbeCandidate& a, const ProbeCandidate& b) { return ReflectionProbeOrder::IsStronger(GetRank(a), GetRank(b)); });
		}
		// At most RenderData::c_MaxReflectionProbes are kept: the frame's lists of them live on the stack.
		const size_t keptCount = candidates.size();
		std::array<size_t, RenderData::c_MaxReflectionProbes> placement;
		std::iota(placement.begin(), placement.begin() + keptCount, size_t(0));
		std::sort(placement.begin(), placement.begin() + keptCount,
			[&candidates](size_t a, size_t b) { return ReflectionProbeOrder::IsKeptBefore(GetRank(candidates[a]), GetRank(candidates[b])); });
		const std::span<const size_t> placed(placement.data(), keptCount);

		const uint64_t gather = ++m_ReflectionProbeGathers;
		const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
		TextureStreamer* streamer = manager ? TextureStreamer::Find(*manager) : nullptr;
		uint32_t conversionsLeft = m_Specification.SpreadLightingUpdates ? c_ReflectionProbeConversionsPerFrame : std::numeric_limits<uint32_t>::max();
		// The slot holding a probe's capture, with its light by place, in a set of cubes, or c_NoSlot; and whether that slot was
		// converted from the textures.
		const auto findSlot = [](const ReflectionProbeState& state, const ProbeCandidate& candidate)
		{
			for (uint32_t index = 0; index < static_cast<uint32_t>(state.Slots.size()); index++)
			{
				if (state.Slots[index].Capture == candidate.Capture && state.Slots[index].RoomLight == candidate.RoomLight)
					return index;
			}
			return c_NoSlot;
		};
		const auto isConverted = [](const ReflectionProbeSlot& slot, const Ref<Texture>& texture, const Ref<Texture>& roomLight)
		{
			return texture && slot.Source.lock() == texture && slot.RoomLightSource.lock() == roomLight;
		};
		std::array<Ref<Texture>, RenderData::c_MaxReflectionProbes> textures;
		std::array<Ref<Texture>, RenderData::c_MaxReflectionProbes> roomLights;
		for (const size_t index : placed)
		{
			ProbeCandidate& candidate = candidates[index];
			textures[index] = candidate.Override >= 0 ? captures[candidate.Override].Capture
				: m_Assets.Resolve<Texture>(candidate.Capture, AssetPriority::High);
			if (!candidate.RoomLight.IsValid())
				continue;
			roomLights[index] = candidate.Override >= 0 ? captures[candidate.Override].RoomLight
				: m_Assets.Resolve<Texture>(candidate.RoomLight, AssetPriority::High);
			// One that never loads, or a texture that is none, leaves the capture's light alone, and says so once: nothing else would.
			const bool coming = !roomLights[index] && manager && manager->GetAssetState(candidate.RoomLight) == AssetState::Loading;
			const bool fits = roomLights[index] && roomLights[index]->GetWidth() == RenderData::c_RoomLightWidth
				&& roomLights[index]->GetHeight() == RenderData::c_RoomLightHeight;
			if (!coming && !fits)
			{
				if (candidate.Override < 0 && m_WarnedRoomLights.insert(candidate.RoomLight).second)
				{
					const std::optional<AssetMetadata> metadata = manager ? manager->GetMetadata(candidate.RoomLight) : std::nullopt;
					const std::string name = metadata && !metadata->Path.empty() ? fmt::format("'{}'", metadata->Path) : fmt::format("asset {}", candidate.RoomLight.ToString());
					ST_CORE_WARN("{}: {} is no room's light by place ({}); the room is lit by its middle. Bake its reflection probe again", m_Specification.DebugName, name,
						roomLights[index] ? fmt::format("{} x {} texels, not {} x {}", roomLights[index]->GetWidth(), roomLights[index]->GetHeight(), RenderData::c_RoomLightWidth,
							RenderData::c_RoomLightHeight) : std::string("it could not be loaded"));
				}
				roomLights[index] = nullptr;
				candidate.RoomLight = 0;
			}
		}

		// A capture's slot in a set of cubes: the one holding it, else a free one, else the least recently used one this gather
		// does not use.
		const auto acquireSlot = [&](ReflectionProbeState& cubes, const ProbeCandidate& candidate)
		{
			const uint32_t held = findSlot(cubes, candidate);
			if (held != c_NoSlot)
				return held;
			uint32_t replaceable = c_NoSlot;
			for (uint32_t index = 0; index < static_cast<uint32_t>(cubes.Slots.size()); index++)
			{
				const ReflectionProbeSlot& candidateSlot = cubes.Slots[index];
				if (candidateSlot.LastUsed == gather)
					continue;
				if (replaceable == c_NoSlot || !candidateSlot.Capture.IsValid()
					|| (cubes.Slots[replaceable].Capture.IsValid() && candidateSlot.LastUsed < cubes.Slots[replaceable].LastUsed))
					replaceable = index;
			}
			// At most as many probes as slots are kept, so a slot this gather does not use is left.
			ST_CORE_ASSERT(replaceable != c_NoSlot, "No reflection probe slot left");
			cubes.Slots[replaceable] = ReflectionProbeSlot {};
			cubes.Slots[replaceable].Capture = candidate.Capture;
			cubes.Slots[replaceable].RoomLight = candidate.RoomLight;
			return replaceable;
		};
		// The holds of captures still waiting, renewed for this frame.
		auto hold = [&](AssetHandle capture)
		{
			if (!streamer)
				return;
			ReflectionProbeHold& held = m_ReflectionProbeHolds[capture];
			if (!held.Hold)
				held.Hold = CreateRef<TextureHold>(TextureHold { capture });
			held.Frame = Renderer::GetFrameNumber();
			// Again in every frame it waits: a hold placed in another manager's streamer (a project opened since) lapsed with it.
			streamer->Hold(held.Hold);
		};

		// Holds a capture whole until it is converted, counted as pending for the frame's resolve cache while levels are missing
		// (a capture the frame was given is no asset: it is uploaded whole by whoever made it).
		const auto holdWhole = [&](size_t index)
		{
			const ProbeCandidate& candidate = candidates[index];
			if (candidate.Override >= 0)
				return;
			hold(candidate.Capture);
			if (textures[index] && textures[index]->GetResidentLevel() > 0)
				m_Assets.CountPending(candidate.Capture);
			if (!candidate.RoomLight.IsValid())
				return;
			hold(candidate.RoomLight);
			if (roomLights[index] && roomLights[index]->GetResidentLevel() > 0)
				m_Assets.CountPending(candidate.RoomLight);
		};
		const auto isWhole = [](const Ref<Texture>& texture) { return texture && texture->GetGPUTexture() && texture->GetResidentLevel() == 0; };
		// Whether a set of cubes' slot holds the capture converted, or the frame converts it: the conversion reads the whole
		// capture, so one not loaded with every level, or beyond the frame's conversions, waits.
		const auto convert = [&](const ReflectionProbeState& cubes, uint32_t slot, size_t index)
		{
			const Ref<Texture>& texture = textures[index];
			const Ref<Texture>& roomLight = roomLights[index];
			const bool lit = candidates[index].RoomLight.IsValid();
			if ((!lit || roomLight) && isConverted(cubes.Slots[slot], texture, roomLight))
				return true;
			if (std::any_of(m_ReflectionProbeConversions.begin(), m_ReflectionProbeConversions.end(),
				[slot](const ReflectionProbeConversion& conversion) { return conversion.Slot == slot; }))
				return true;
			if (!isWhole(texture) || (lit && !isWhole(roomLight)) || conversionsLeft == 0)
				return false;
			conversionsLeft--;
			m_ReflectionProbeConversions.push_back(ReflectionProbeConversion { slot, texture, roomLight });
			return true;
		};
		// The slot each kept probe shades from this frame (c_NoSlot: it waits), listed in the shading order once all are placed.
		std::array<uint32_t, RenderData::c_MaxReflectionProbes> listed;
		listed.fill(c_NoSlot);
		const auto list = [&](size_t index, uint32_t slot)
		{
			listed[index] = slot;
		};
		const auto emit = [&](const ProbeCandidate& candidate, uint32_t slot)
		{
			RenderData::ReflectionProbeData data;
			data.CenterBlend = glm::vec4(glm::vec3(candidate.Box.Center - cameraPosition), candidate.BlendDistance);
			data.AxisX = glm::vec4(candidate.Box.Axes[0], candidate.Box.Extents.x);
			data.AxisY = glm::vec4(candidate.Box.Axes[1], candidate.Box.Extents.y);
			data.AxisZ = glm::vec4(candidate.Box.Axes[2], candidate.Box.Extents.z);
			data.Parameters = glm::vec4(candidate.Intensity, candidate.BoxProjection ? 1.0f : 0.0f, static_cast<float>(slot),
				candidate.RoomLight.IsValid() ? 1.0f : 0.0f);
			m_ReflectionProbeList.push_back(data);
		};
		// A probe in view outside a change of resolution: shaded from its slot once converted (or in this frame), else the sky
		// lights its box until it is.
		const auto place = [&](size_t index)
		{
			ReflectionProbeState& cubes = *m_ReflectionProbes;
			const uint32_t slot = acquireSlot(cubes, candidates[index]);
			cubes.Slots[slot].LastUsed = gather;
			if (convert(cubes, slot, index))
			{
				list(index, slot);
			}
			else
			{
				holdWhole(index);
				m_Stats.ReflectionProbesPending++;
			}
		};

		// After a new resolution, while its cubes are filled (m_ReflectionProbesNext), the shown cubes shade with what they hold,
		// and only those captures convert, into the same slots of the new cubes (the two share each slot's irradiance
		// coefficients in the probe buffer). The other probes in view wait. The new cubes take over in the frame that converts the
		// last of those captures, and the probes that waited are then placed as usual.
		const bool filling = m_ReflectionProbesNext.has_value();
		bool filled = true;
		std::vector<size_t> waiting;
		for (const size_t index : placed)
		{
			const ProbeCandidate& candidate = candidates[index];
			const Ref<Texture>& texture = textures[index];
			// A capture that is not on its way (an unknown or failed handle, another type of asset) lights nothing: it takes no
			// slot and counts as pending for nobody, so captures and bakes do not wait for it.
			if (!texture && (!manager || manager->GetAssetState(candidate.Capture) != AssetState::Loading))
				continue;
			if (!filling)
			{
				place(index);
				continue;
			}
			ReflectionProbeState& shown = *m_ReflectionProbes;
			const uint32_t slot = findSlot(shown, candidate);
			if (slot == c_NoSlot || !isConverted(shown.Slots[slot], texture, roomLights[index]))
			{
				waiting.push_back(index);
				continue;
			}
			ReflectionProbeSlot& newSlot = m_ReflectionProbesNext->Slots[slot];
			ST_CORE_ASSERT(newSlot.Capture == candidate.Capture, "The cubes being filled lost the shown cubes' slots");
			shown.Slots[slot].LastUsed = gather;
			newSlot.LastUsed = gather;
			if (!convert(*m_ReflectionProbesNext, slot, index))
			{
				holdWhole(index);
				filled = false;
			}
			list(index, slot);
		}
		if (filling && filled)
		{
			// The new cubes hold what the shown ones shaded with in this view (the list's slots are the same in both): they take
			// over in this frame, its conversions going into them (ConvertReflectionProbes).
			std::optional<ReflectionProbeState> old = std::move(m_ReflectionProbes);
			m_ReflectionProbes = std::move(m_ReflectionProbesNext);
			m_ReflectionProbesNext.reset();
			ReleaseReflectionProbeState(old);
			for (size_t index : waiting)
				place(index);
		}
		else if (filling)
		{
			// Every probe in view waits for the new cubes: those shaded with the old ones too, so captures wait for the change.
			m_Stats.ReflectionProbesPending += static_cast<uint32_t>(std::count_if(listed.begin(), listed.begin() + keptCount,
				[](uint32_t slot) { return slot != c_NoSlot; }));
			for (size_t index : waiting)
			{
				holdWhole(index);
				m_Stats.ReflectionProbesPending++;
			}
		}
		for (size_t index = 0; index < keptCount; index++)
		{
			if (listed[index] != c_NoSlot)
				emit(candidates[index], listed[index]);
		}
		// Captures converted (or no longer wanted) are held no more once no view of this frame or the previous one waited for
		// them: their levels may drop to their tail.
		ReleaseStaleReflectionProbeHolds();
		m_Stats.ReflectionProbes = static_cast<uint32_t>(m_ReflectionProbeList.size());
		m_Stats.RoomLights = static_cast<uint32_t>(std::count_if(m_ReflectionProbeList.begin(), m_ReflectionProbeList.end(),
			[](const RenderData::ReflectionProbeData& data) { return data.Parameters.w > 0.5f; }));
		m_Stats.ReflectionProbeConversions = static_cast<uint32_t>(m_ReflectionProbeConversions.size());
		return resources;
	}

	void SceneRenderer::UploadReflectionProbes(nvrhi::ICommandList* commandList)
	{
		const uint32_t count = static_cast<uint32_t>(m_ReflectionProbeList.size());
		if (count == 0 && m_UploadedReflectionProbes == 0)
			return; // The buffer lists none already
		// The count, then the list (only the listed probes are written).
		RenderData::ReflectionProbeBuffer list;
		const uint32_t slots = m_ReflectionProbes ? static_cast<uint32_t>(m_ReflectionProbes->Slots.size()) : 0u;
		list.Counts = glm::uvec4(count, RenderData::c_ReflectionProbeIrradianceSize, RenderData::c_RoomLightWidth | (RenderData::c_RoomLightRows << 16u),
			RenderData::c_RoomLightGrid.z * slots);
		std::copy(m_ReflectionProbeList.begin(), m_ReflectionProbeList.end(), list.Probes);
		commandList->writeBuffer(m_ReflectionProbeBuffer, &list, sizeof(glm::uvec4) + count * sizeof(RenderData::ReflectionProbeData));
		m_UploadedReflectionProbes = count;
	}

	void SceneRenderer::SetRooms(Scene& scene, const SceneCamera& camera, bool everyRay, RenderData::FrameConstants& frame)
	{
		frame.SkyParams.z = 0.0f;
		frame.SkyParams.w = 0.0f;
		if (!(frame.FogParams.x > 0.0f) && !(frame.FogParams.z > 0.0f))
			return;
		const glm::mat4 viewProjection = camera.Projection * camera.View;
		m_Rooms.Gather(scene, camera.Position, everyRay ? nullptr : &viewProjection);
		m_Stats.Rooms = static_cast<uint32_t>(m_Rooms.GetRooms().size());
		if (!m_Rooms.HasRooms())
			return;
		frame.SkyParams.z = 1.0f;
		// An orthographic camera's rays start beside its position.
		frame.SkyParams.w = camera.Orthographic ? 0.0f : m_Rooms.GetNearestDistance();
	}

	void SceneRenderer::UploadRooms(nvrhi::ICommandList* commandList, const RenderData::FrameConstants& frame)
	{
		const std::span<const RenderData::RoomData> rooms = m_Rooms.GetRooms();
		RenderData::RoomBuffer list;
		list.Counts = glm::uvec4(rooms.size(), 0u, 0u, 0u);
		// Two pixels wider, for the frame's jitter and the pixels an edge crosses.
		const glm::vec2 margin(2.0f * frame.ViewportSize.z, 2.0f * frame.ViewportSize.w);
		list.ScreenBounds = m_Rooms.GetScreenBounds() + glm::vec4(-margin, margin);
		std::copy(rooms.begin(), rooms.end(), list.Rooms);
		commandList->writeBuffer(m_RoomBuffer, &list, offsetof(RenderData::RoomBuffer, Rooms) + rooms.size_bytes());
	}

	void SceneRenderer::ConvertReflectionProbes(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		if (!m_ReflectionProbes)
			return;
		// The gather's conversions go into the cubes being filled after a new resolution, else into the shown ones.
		ReflectionProbeState& state = m_ReflectionProbesNext ? *m_ReflectionProbesNext : *m_ReflectionProbes;
		const uint32_t size = state.Array->getDesc().width; // The row's size (EnsureReflectionProbeResources)
		const uint32_t scratchMips = RenderData::GetReflectionProbeMipChain(size);
		const uint32_t irradianceLevel = GetProbeIrradianceLevel(size);
		for (const ReflectionProbeConversion& conversion : m_ReflectionProbeConversions)
		{
			// The capture into the scratch cube's level 0, then its levels (what filtered importance sampling reads).
			DispatchIBL(commandList, m_EquirectToCubePipeline, conversion.Source->GetGPUTexture(), nvrhi::AllSubresources, nvrhi::TextureDimension::Texture2D,
				state.Scratch, 0, nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { size, conversion.Source->GetWidth(), 0.0f, 1 }, 6);
			for (uint32_t mip = 1; mip < scratchMips; mip++)
			{
				const uint32_t mipSize = std::max(1u, size >> mip);
				DispatchIBL(commandList, m_CubeDownsamplePipeline, state.Scratch, nvrhi::TextureSubresourceSet(mip - 1, 1, 0, 6),
					nvrhi::TextureDimension::Texture2DArray, state.Scratch, mip, nvrhi::TextureDimension::Texture2DArray,
					RenderData::IBLParameters { mipSize, mipSize * 2, 0.0f, 1 }, 6);
			}
			// The slot's levels, one per roughness step (level 0 a copy of the capture's cube), as the sky's prefiltered map.
			const nvrhi::TextureSubresourceSet wholeScratch(0, scratchMips, 0, 6);
			for (uint32_t mip = 0; mip < RenderData::c_ReflectionProbeMipCount; mip++)
			{
				const uint32_t mipSize = std::max(1u, size >> mip);
				const float roughness = static_cast<float>(mip) / static_cast<float>(RenderData::c_ReflectionProbeMipCount - 1);
				DispatchIBL(commandList, m_PrefilterPipeline, state.Scratch, wholeScratch, nvrhi::TextureDimension::TextureCube, state.Array, mip,
					nvrhi::TextureDimension::Texture2DArray, RenderData::IBLParameters { mipSize, size, roughness, RendererQuality::GetProbePrefilterSamples(size, mip) }, 6,
					conversion.Slot * 6);
			}
			// Its irradiance, into the slot's irradiance cube: a work group per texel.
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, state.Scratch, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(irradianceLevel, 1, 0, 6),
					nvrhi::TextureDimension::Texture2DArray),
				nvrhi::BindingSetItem::Texture_UAV(0, state.Irradiance, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, conversion.Slot * 6, 6),
					nvrhi::TextureDimension::Texture2DArray),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::ProbeIrradianceParameters))
			};
			nvrhi::BindingSetHandle bindingSet = m_Device->createBindingSet(setDesc, m_ProbeIrradianceLayout);
			ST_CORE_VERIFY(bindingSet, "SceneRenderer: failed to create a reflection probe irradiance binding set");
			nvrhi::ComputeState computeState;
			computeState.pipeline = m_ProbeIrradiancePipeline;
			computeState.bindings = { bindingSet };
			commandList->setComputeState(computeState);
			RenderData::ProbeIrradianceParameters parameters;
			parameters.SourceSize = std::max(1u, size >> irradianceLevel);
			parameters.OutputSize = RenderData::c_ReflectionProbeIrradianceSize;
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(RenderData::c_ReflectionProbeIrradianceSize, RenderData::c_ReflectionProbeIrradianceSize, 6);
			// The slot holds the capture from now on (a frame that fails before this converts it again).
			state.Slots[conversion.Slot].Source = conversion.Source;
			state.Slots[conversion.Slot].RoomLightSource = conversion.RoomLight;
			if (!conversion.RoomLight)
				continue;
			// The room's light by place, into the slot's part of the volume.
			nvrhi::BindingSetDesc roomSetDesc;
			roomSetDesc.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(0, conversion.RoomLight->GetGPUTexture()),
				nvrhi::BindingSetItem::Texture_UAV(0, state.RoomLight),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::RoomLightParameters))
			};
			nvrhi::BindingSetHandle roomSet = m_Device->createBindingSet(roomSetDesc, m_RoomLightLayout);
			ST_CORE_VERIFY(roomSet, "SceneRenderer: failed to create a room light binding set");
			computeState.pipeline = m_RoomLightPipeline;
			computeState.bindings = { roomSet };
			commandList->setComputeState(computeState);
			RenderData::RoomLightParameters roomParameters;
			roomParameters.GridSlot = glm::uvec4(RenderData::c_RoomLightGrid, conversion.Slot);
			commandList->setPushConstants(&roomParameters, sizeof(roomParameters));
			// IBL/RoomLight.comp's groups of 8 x 3 x 4 points.
			static_assert(RenderData::c_RoomLightWidth % 8 == 0 && RenderData::c_RoomLightRows % 3 == 0 && RenderData::c_RoomLightGrid.z % 4 == 0);
			commandList->dispatch(RenderData::c_RoomLightWidth / 8, RenderData::c_RoomLightRows / 3, RenderData::c_RoomLightGrid.z / 4);
		}
		m_ReflectionProbeConversions.clear(); // The command list keeps the captures' GPU textures until it ran
	}

}
