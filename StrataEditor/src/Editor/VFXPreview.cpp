#include "Editor/VFXPreview.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Renderer/SceneGizmos.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/EffectsSystem.h>
#include <Strata/VFX/ParticleSystemAsset.h>
#include <Strata/VFX/VFXComponents.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		ParticleAssetResolver MakeResolver(AssetManagerBase* assets)
		{
			// As the Effects system resolves them: loaded, loading, or never (a failed load, no such asset, another type).
			return [assets](AssetHandle handle) -> ParticleAssetResolution
			{
				if (!assets)
					return ParticleAssetResolution(nullptr, true);
				if (Ref<ParticleSystemAsset> asset = assets->GetAsset<ParticleSystemAsset>(handle))
					return ParticleAssetResolution(asset);
				const bool failed = !assets->IsHandleValid(handle) || assets->GetAssetType(handle) != AssetType::ParticleSystem
					|| assets->GetAssetState(handle) == AssetState::Failed;
				return ParticleAssetResolution(nullptr, failed);
			};
		}

		// An arc of the ellipse center + cos(t) * u + sin(t) * v for t in [start, start + sweep], placed by `transform`.
		void DrawArc(DebugDraw& debugDraw, const glm::mat4& transform, const glm::vec3& center, const glm::vec3& u, const glm::vec3& v, float start,
			float sweep, uint32_t color)
		{
			const uint32_t segments = std::max(4u, static_cast<uint32_t>(std::ceil(32.0f * sweep / glm::two_pi<float>())));
			glm::vec3 previous = glm::vec3(transform * glm::vec4(center + std::cos(start) * u + std::sin(start) * v, 1.0f));
			for (uint32_t segment = 1; segment <= segments; segment++)
			{
				const float angle = start + sweep * static_cast<float>(segment) / static_cast<float>(segments);
				const glm::vec3 point = glm::vec3(transform * glm::vec4(center + std::cos(angle) * u + std::sin(angle) * v, 1.0f));
				debugDraw.Line(previous, point, color);
				previous = point;
			}
		}

		void DrawLocalLine(DebugDraw& debugDraw, const glm::mat4& transform, const glm::vec3& from, const glm::vec3& to, uint32_t color)
		{
			debugDraw.Line(glm::vec3(transform * glm::vec4(from, 1.0f)), glm::vec3(transform * glm::vec4(to, 1.0f)), color);
		}

		// An emitter's spawn shape (ParticleGPU::ShapeType) in the frame `transform` places it in.
		void DrawShape(DebugDraw& debugDraw, const glm::mat4& transform, const ParticleGPU::GPUShape& shape, bool hasShape, uint32_t color)
		{
			const glm::vec3 x(1.0f, 0.0f, 0.0f);
			const glm::vec3 y(0.0f, 1.0f, 0.0f);
			const glm::vec3 z(0.0f, 0.0f, 1.0f);
			const glm::vec3 origin(0.0f);
			const float radius = shape.Radius;
			// Without a Shape module particles start at the effect's origin.
			const ParticleGPU::ShapeType type = hasShape ? static_cast<ParticleGPU::ShapeType>(shape.Shape) : ParticleGPU::ShapeType::Point;
			switch (type)
			{
				case ParticleGPU::ShapeType::Point:
				{
					constexpr float c_Size = 0.1f;
					DrawLocalLine(debugDraw, transform, -c_Size * x, c_Size * x, color);
					DrawLocalLine(debugDraw, transform, -c_Size * y, c_Size * y, color);
					DrawLocalLine(debugDraw, transform, -c_Size * z, c_Size * z, color);
					break;
				}
				case ParticleGPU::ShapeType::Sphere:
					DrawArc(debugDraw, transform, origin, radius * x, radius * z, 0.0f, glm::two_pi<float>(), color);
					DrawArc(debugDraw, transform, origin, radius * x, radius * y, 0.0f, glm::two_pi<float>(), color);
					DrawArc(debugDraw, transform, origin, radius * z, radius * y, 0.0f, glm::two_pi<float>(), color);
					break;
				case ParticleGPU::ShapeType::Hemisphere:
					DrawArc(debugDraw, transform, origin, radius * x, radius * z, 0.0f, glm::two_pi<float>(), color);
					DrawArc(debugDraw, transform, origin, radius * x, radius * y, 0.0f, glm::pi<float>(), color);
					DrawArc(debugDraw, transform, origin, radius * z, radius * y, 0.0f, glm::pi<float>(), color);
					break;
				case ParticleGPU::ShapeType::Cone:
				{
					// The base disc, the disc its half angle opens to at its height (a unit height when it has none) and four sides.
					const float height = shape.Length > 0.0f ? shape.Length : 1.0f;
					const float top = radius + height * std::tan(std::min(shape.Angle, glm::radians(89.0f)));
					DrawArc(debugDraw, transform, origin, radius * x, radius * z, 0.0f, glm::two_pi<float>(), color);
					DrawArc(debugDraw, transform, height * y, top * x, top * z, 0.0f, glm::two_pi<float>(), color);
					for (const glm::vec3& side : { x, -x, z, -z })
						DrawLocalLine(debugDraw, transform, radius * side, height * y + top * side, color);
					break;
				}
				case ParticleGPU::ShapeType::Box:
					// Scale is the box's size: the transform holds it, the box is a unit one.
					debugDraw.Box(transform, glm::vec3(0.5f), VFXPreview::c_ShapeColor);
					break;
				case ParticleGPU::ShapeType::Circle:
				{
					const float arc = std::clamp(shape.Arc, 0.0f, glm::two_pi<float>());
					DrawArc(debugDraw, transform, origin, radius * x, radius * z, 0.0f, arc, color);
					if (arc < glm::two_pi<float>())
					{
						DrawLocalLine(debugDraw, transform, origin, radius * x, color);
						DrawLocalLine(debugDraw, transform, origin, radius * (std::cos(arc) * x + std::sin(arc) * z), color);
					}
					break;
				}
				case ParticleGPU::ShapeType::Edge:
					DrawLocalLine(debugDraw, transform, -0.5f * shape.Length * x, 0.5f * shape.Length * x, color);
					break;
			}
		}

	}

	VFXPreview::VFXPreview(Scene& scene)
		: m_Scene(scene)
	{
	}

	VFXPreview::~VFXPreview()
	{
		// The scene may live on (a preview made again for it): its world keeps no instance of ours.
		if (ParticleWorld* world = ParticleWorld::Find(m_Scene))
		{
			for (const auto& [entity, previewed] : m_Instances)
			{
				if (previewed.Instance != 0)
					world->Destroy(previewed.Instance);
			}
		}
	}

	ParticleWorld& VFXPreview::GetWorld()
	{
		return ParticleWorld::Ensure(m_Scene);
	}

	void VFXPreview::Update(float timestep, std::span<const UUID> selection)
	{
		Sync(selection);
		if (m_Instances.empty())
		{
			m_Accumulator = 0.0;
			return;
		}
		// Paused: nothing steps, so the records of a seek stay for the renderer until the preview plays again. A seek steps
		// itself (ContinueSeek).
		if (m_State == State::Paused || IsSeeking())
			return;
		const float fixedStep = m_Scene.GetFixedTimestep();
		if (!(fixedStep > 0.0f) || !(timestep > 0.0f))
			return;
		m_Accumulator += timestep;
		const uint32_t maxSteps = std::max(1u, m_Scene.GetMaxFixedSteps());
		uint32_t steps = 0;
		while (m_Accumulator >= fixedStep && steps < maxSteps)
		{
			m_Accumulator -= fixedStep;
			StepWorld(fixedStep);
			if (m_State == State::Playing)
				ReplayEnded();
			steps++;
		}
		// A frame longer than the steps it may run drops the rest, as scenes do.
		if (steps == maxSteps)
			m_Accumulator = std::min(m_Accumulator, static_cast<double>(fixedStep));
	}

	void VFXPreview::Sync(std::span<const UUID> selection)
	{
		m_Wanted.clear();
		auto want = [this](UUID id)
		{
			const Entity entity = m_Scene.GetEntityByUUID(id);
			if (entity && entity.HasComponent<ParticleSystemComponent>() && entity.GetComponent<ParticleSystemComponent>().Effect.IsValid())
				m_Wanted.push_back(id);
		};
		for (const UUID id : selection)
			want(id);
		for (const UUID id : m_Pinned)
			want(id);
		if (m_PlayAll)
		{
			const entt::registry& registry = m_Scene.GetRegistry();
			for (const entt::entity handle : registry.view<ParticleSystemComponent>())
			{
				const Entity entity(handle, &m_Scene);
				if (registry.get<ParticleSystemComponent>(handle).Effect.IsValid())
					m_Wanted.push_back(entity.GetUUID());
			}
		}
		if (m_Wanted.empty() && m_Instances.empty())
			return;
		// In UUID order, so that instance slots do not depend on the selection's order.
		std::sort(m_Wanted.begin(), m_Wanted.end(), [](UUID a, UUID b) { return static_cast<uint64_t>(a) < static_cast<uint64_t>(b); });
		m_Wanted.erase(std::unique(m_Wanted.begin(), m_Wanted.end()), m_Wanted.end());
		if (IsSeeking() && m_Wanted != m_Previewed)
			InterruptSeek("The previewed effects changed during the seek (the selection, pinned entities or Play All)");

		for (auto& [entity, previewed] : m_Instances)
			previewed.Seen = false;
		for (const UUID id : m_Wanted)
			Track(id);
		for (auto it = m_Instances.begin(); it != m_Instances.end();)
		{
			if (it->second.Seen)
			{
				++it;
				continue;
			}
			if (it->second.Instance != 0)
				GetWorld().Destroy(it->second.Instance);
			it = m_Instances.erase(it);
		}
		m_Previewed = m_Wanted;
	}

	void VFXPreview::Track(UUID id)
	{
		const Entity entity = m_Scene.GetEntityByUUID(id);
		const ParticleSystemComponent& component = entity.GetComponent<ParticleSystemComponent>();
		const ParticleInstanceSettings settings = EffectsSystem::MakeSettings(component, id);
		const glm::mat4 matrix = m_Scene.GetWorldTransform(entity);
		const bool active = m_Scene.IsActiveInHierarchy(entity);
		ParticleWorld& world = GetWorld();

		const auto found = m_Instances.find(id);
		if (found != m_Instances.end())
		{
			Previewed& previewed = found->second;
			previewed.Seen = true;
			if (previewed.Instance == 0)
				return; // Refused by the world's budget: it waits until it is no longer previewed
			if (const ParticleInstanceSettings* current = world.GetInstanceSettings(previewed.Instance); current && !(*current == settings))
				world.SetSettings(previewed.Instance, settings);
			if (matrix != previewed.Matrix)
			{
				ParticlePose before;
				ParticlePose pose;
				Math::DecomposeTransform(previewed.Matrix, before.Position, before.Rotation, before.Scale);
				Math::DecomposeTransform(matrix, pose.Position, pose.Rotation, pose.Scale);
				// The scene's rule for a teleport (a step faster than anything it blends): a gizmo drag leaves a trail, a jump none.
				const bool teleport = glm::length(pose.Position - before.Position) > Scene::c_MaxInterpolatedSpeed * m_Scene.GetFixedTimestep();
				previewed.Matrix = matrix;
				world.SetPose(previewed.Instance, pose, teleport);
			}
			if (active != previewed.Active)
			{
				previewed.Active = active;
				world.SetHeld(previewed.Instance, !active);
			}
			return;
		}

		Previewed previewed;
		previewed.Seen = true;
		previewed.Matrix = matrix;
		previewed.Active = active;
		ParticlePose pose;
		Math::DecomposeTransform(matrix, pose.Position, pose.Rotation, pose.Scale);
		std::string error;
		previewed.Instance = world.Create(settings, pose, m_State != State::Stopped, &error);
		if (previewed.Instance == 0)
			ST_WARN("The particle effect of '{}' cannot be previewed: {}", entity.GetName(), error);
		else
		{
			world.SetSpeed(previewed.Instance, m_Speed);
			world.SetHeld(previewed.Instance, !active);
			if (m_State == State::Paused)
				world.Pause(previewed.Instance);
		}
		m_Instances.emplace(id, previewed);
	}

	void VFXPreview::StepWorld(float seconds)
	{
		ParticleWorld& world = GetWorld();
		const uint32_t recordedSteps = std::max(m_Scene.GetMaxFixedSteps() + 1, ParticleWorldSettings().RecordedSteps);
		// After a seek the ring keeps its records while playing pushes them out one a step: a view simulates them only when it
		// draws (a headless editor's only when it captures), and shrinking the ring at once would drop those it has not drawn,
		// so that it caught the effects up without their particles and the fire started again. Once the seek's newest record
		// left, every record is a played step and the ring returns to its size.
		if (m_SeekRecordsKept > 0)
		{
			if (--m_SeekRecordsKept == 0)
			{
				m_RecordedSteps = recordedSteps;
				world.SetRecordedSteps(recordedSteps);
			}
		}
		else if (recordedSteps != m_RecordedSteps)
		{
			m_RecordedSteps = recordedSteps;
			world.SetRecordedSteps(recordedSteps);
		}
		m_StepCount = std::max(m_StepCount, world.GetLatestStep()) + 1;
		world.Step(m_StepCount, seconds, MakeResolver(m_Scene.GetAssetManager()));
		m_Clock += seconds;
	}

	void VFXPreview::ReplayEnded()
	{
		ParticleWorld& world = GetWorld();
		for (auto& [entity, previewed] : m_Instances)
		{
			if (previewed.Instance == 0 || !world.IsLoaded(previewed.Instance) || world.IsAlive(previewed.Instance))
			{
				previewed.EndedAt = -1.0;
				continue;
			}
			if (previewed.EndedAt < 0.0)
				previewed.EndedAt = m_Clock;
			else if (m_Clock - previewed.EndedAt >= c_ReplayDelaySeconds)
			{
				world.Restart(previewed.Instance);
				previewed.EndedAt = -1.0;
			}
		}
	}

	void VFXPreview::InterruptSeek(std::string reason)
	{
		if (!IsSeeking())
			return;
		m_SeekStepsLeft = 0;
		m_SeekInterrupted = std::move(reason);
	}

	void VFXPreview::Play()
	{
		InterruptSeek("Play started before the seek reached its time");
		if (m_State == State::Playing)
			return;
		m_State = State::Playing;
		ParticleWorld* world = ParticleWorld::Find(m_Scene);
		for (auto& [entity, previewed] : m_Instances)
		{
			if (previewed.Instance != 0 && world)
				world->Play(previewed.Instance);
		}
	}

	void VFXPreview::Pause()
	{
		InterruptSeek("The preview was paused before the seek reached its time");
		m_State = State::Paused;
		m_Accumulator = 0.0;
		ParticleWorld* world = ParticleWorld::Find(m_Scene);
		for (auto& [entity, previewed] : m_Instances)
		{
			if (previewed.Instance != 0 && world)
				world->Pause(previewed.Instance);
		}
	}

	void VFXPreview::Stop()
	{
		InterruptSeek("The preview was stopped before the seek reached its time");
		m_State = State::Stopped;
		ParticleWorld* world = ParticleWorld::Find(m_Scene);
		for (auto& [entity, previewed] : m_Instances)
		{
			previewed.EndedAt = -1.0;
			if (previewed.Instance != 0 && world)
				world->Stop(previewed.Instance, true);
		}
	}

	void VFXPreview::Restart()
	{
		InterruptSeek("The preview restarted before the seek reached its time");
		m_State = State::Playing;
		ParticleWorld* world = ParticleWorld::Find(m_Scene);
		for (auto& [entity, previewed] : m_Instances)
		{
			previewed.EndedAt = -1.0;
			if (previewed.Instance != 0 && world)
				world->Restart(previewed.Instance);
		}
	}

	void VFXPreview::SetSpeed(float speed)
	{
		m_Speed = std::isfinite(speed) ? std::clamp(speed, 0.0f, ParticleWorld::c_MaxSpeed) : 1.0f;
		ParticleWorld* world = ParticleWorld::Find(m_Scene);
		for (auto& [entity, previewed] : m_Instances)
		{
			if (previewed.Instance != 0 && world)
				world->SetSpeed(previewed.Instance, m_Speed);
		}
	}

	void VFXPreview::SetPlayAll(bool playAll)
	{
		m_PlayAll = playAll;
	}

	void VFXPreview::SetPinned(std::vector<UUID> entities)
	{
		m_Pinned = std::move(entities);
	}

	uint32_t VFXPreview::GetSeekRecordedSteps(uint64_t steps)
	{
		// Particles born more than the longest lifetime (with the children they start) before the seek's time are dead there:
		// older records are of no use to the image, and the GPU catches instances up past what left the ring.
		const ParticleWorld& world = GetWorld();
		AssetManagerBase* assets = m_Scene.GetAssetManager();
		const double fixedStep = static_cast<double>(m_Scene.GetFixedTimestep());
		double longest = 0.0;
		uint64_t instances = 0;
		for (const UUID entity : m_Previewed)
		{
			const auto found = m_Instances.find(entity);
			const ParticleInstanceSettings* settings = found != m_Instances.end() && found->second.Instance != 0
				? world.GetInstanceSettings(found->second.Instance) : nullptr;
			const Ref<ParticleSystemAsset> asset = settings && assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(settings->Effect) : nullptr;
			if (!asset)
				continue;
			instances++;
			// Seconds of the effect's time pass this much slower than the preview's (its speeds), so particles live longer in steps.
			const double speed = std::max(static_cast<double>(settings->SimulationSpeed) * static_cast<double>(m_Speed), 1.0e-3);
			longest = std::max(longest, static_cast<double>(asset->GetMaxLifetime()) / speed);
		}
		const uint64_t margin = static_cast<uint64_t>(std::max(1u, m_Scene.GetMaxFixedSteps())) + 1;
		const uint64_t lifetime = static_cast<uint64_t>(std::ceil(longest / fixedStep)) + margin;
		uint64_t kept = std::min<uint64_t>({ steps + 1, lifetime, c_MaxSeekRecordedSteps });
		if (instances > 0)
			kept = std::min<uint64_t>(kept, std::max<uint64_t>(margin, c_MaxSeekInstanceRecords / instances));
		return static_cast<uint32_t>(std::max<uint64_t>(kept, m_RecordedSteps));
	}

	VFXPreview::SeekResult VFXPreview::Seek(double seconds, std::string* outError, uint64_t* outSeek)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return SeekResult::Failed;
		};
		if (m_Instances.empty())
			return fail("No effect is previewed: select an entity with a ParticleSystem component, or name entities");
		if (!std::isfinite(seconds) || seconds < 0.0 || seconds > c_MaxSeekSeconds)
			return fail(fmt::format("The time must be between 0 and {} seconds", c_MaxSeekSeconds));
		const float fixedStep = m_Scene.GetFixedTimestep();
		if (!(fixedStep > 0.0f))
			return fail("The scene has no fixed step");

		// Every effect's asset first, so that the steps below start them all at the same step.
		ParticleWorld& world = GetWorld();
		const ParticleAssetResolver resolve = MakeResolver(m_Scene.GetAssetManager());
		bool waiting = false;
		for (const UUID entity : m_Previewed)
		{
			const auto found = m_Instances.find(entity);
			if (found == m_Instances.end() || found->second.Instance == 0)
				continue;
			const ParticleInstanceSettings* settings = world.GetInstanceSettings(found->second.Instance);
			if (!settings)
				continue;
			const ParticleAssetResolution resolution = resolve(settings->Effect);
			if (resolution.Failed)
				return fail(fmt::format("The particle effect {} of entity {} does not load", settings->Effect.ToString(), entity.ToString()));
			waiting = waiting || !resolution.Asset;
		}
		if (waiting)
			return SeekResult::Waiting;

		InterruptSeek("Another seek started");
		m_State = State::Playing;
		// New instances rather than restarted ones (an instance counts its spawns on across restarts, so only a new one spawns
		// the same particles every time), made in UUID order so that their slots are the same every run.
		for (const UUID entity : m_Previewed)
		{
			Previewed& previewed = m_Instances.at(entity);
			previewed.EndedAt = -1.0;
			if (previewed.Instance == 0)
				continue;
			const ParticleInstanceSettings settings = *world.GetInstanceSettings(previewed.Instance);
			world.Destroy(previewed.Instance);
			ParticlePose pose;
			Math::DecomposeTransform(previewed.Matrix, pose.Position, pose.Rotation, pose.Scale);
			std::string error;
			previewed.Instance = world.Create(settings, pose, true, &error);
			if (previewed.Instance == 0)
			{
				ST_WARN("The particle effect of entity {} cannot be previewed: {}", entity.ToString(), error);
				continue;
			}
			world.SetSpeed(previewed.Instance, m_Speed);
			world.SetHeld(previewed.Instance, !previewed.Active);
		}
		const uint64_t steps = static_cast<uint64_t>(std::llround(seconds / static_cast<double>(fixedStep)));
		// The steps the renderer has not simulated keep their records (the steps of playing push them out before the ring
		// returns to its size), as far back as the longest particles reach.
		const uint32_t seekRecords = GetSeekRecordedSteps(steps);
		world.SetRecordedSteps(seekRecords);
		m_SeekRecordsKept = seekRecords;
		m_Seek++;
		m_SeekInterrupted.clear();
		if (outSeek)
			*outSeek = m_Seek;
		if (steps == 0)
		{
			Pause();
			return SeekResult::Done;
		}
		m_SeekStepsLeft = steps;
		return ContinueSeek(m_Seek, outError);
	}

	VFXPreview::SeekResult VFXPreview::ContinueSeek(uint64_t seek, std::string* outError)
	{
		if (seek != m_Seek || !IsSeeking())
		{
			if (seek == m_Seek && m_SeekInterrupted.empty())
				return SeekResult::Done;
			if (outError)
				*outError = seek == m_Seek ? m_SeekInterrupted : std::string("Another seek started");
			return SeekResult::Failed;
		}
		ParticleWorld& world = GetWorld();
		const ParticleAssetResolver resolve = MakeResolver(m_Scene.GetAssetManager());
		const float fixedStep = m_Scene.GetFixedTimestep();
		// A frame's slice: every instance steps in each step, so fewer steps a frame the more instances there are.
		const uint64_t instances = std::max<uint64_t>(1, world.GetInstanceCount());
		const uint64_t slice = std::min<uint64_t>(m_SeekStepsLeft, std::max<uint64_t>(1, c_SeekInstanceStepsPerFrame / instances));
		for (uint64_t step = 0; step < slice; step++)
		{
			m_StepCount = std::max(m_StepCount, world.GetLatestStep()) + 1;
			world.Step(m_StepCount, fixedStep, resolve);
			m_Clock += fixedStep;
		}
		m_SeekStepsLeft -= slice;
		if (IsSeeking())
			return SeekResult::Stepping;
		// Pause interrupts a seek in progress: this one ended, so nothing is interrupted.
		m_State = State::Paused;
		m_Accumulator = 0.0;
		for (const UUID entity : m_Previewed)
		{
			const Previewed& previewed = m_Instances.at(entity);
			if (previewed.Instance != 0)
				world.Pause(previewed.Instance);
		}
		return SeekResult::Done;
	}

	bool VFXPreview::IsAnimating() const
	{
		if (IsSeeking())
			return true;
		if (m_State != State::Playing)
			return false;
		return std::any_of(m_Instances.begin(), m_Instances.end(), [](const auto& entry) { return entry.second.Instance != 0; });
	}

	std::vector<VFXPreview::EffectStatus> VFXPreview::GetStatus() const
	{
		std::vector<EffectStatus> status;
		const ParticleWorld* world = ParticleWorld::Find(m_Scene);
		AssetManagerBase* assets = m_Scene.GetAssetManager();
		for (const auto& [entity, previewed] : m_Instances)
		{
			EffectStatus& effect = status.emplace_back();
			effect.Entity = entity;
			effect.Instance = previewed.Instance;
			if (previewed.Instance == 0 || !world)
				continue;
			if (const ParticleInstanceSettings* settings = world->GetInstanceSettings(previewed.Instance))
				effect.Effect = settings->Effect;
			effect.Time = world->GetTime(previewed.Instance);
			effect.InstanceState = world->GetState(previewed.Instance);
			effect.Loaded = world->IsLoaded(previewed.Instance);
			effect.Alive = world->IsAlive(previewed.Instance);
			const Ref<ParticleSystemAsset> asset = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(effect.Effect) : nullptr;
			if (!asset)
				continue;
			effect.Capacity = asset->GetTotalCapacity();
			for (uint32_t emitter = 0; emitter < asset->GetData().Emitters.size(); emitter++)
				effect.SpawnCounts.push_back(world->GetSpawnCount(previewed.Instance, emitter));
		}
		std::sort(status.begin(), status.end(), [](const EffectStatus& a, const EffectStatus& b)
		{
			return static_cast<uint64_t>(a.Entity) < static_cast<uint64_t>(b.Entity);
		});
		return status;
	}

	EffectInstanceID VFXPreview::FindInstance(UUID entity) const
	{
		const auto found = m_Instances.find(entity);
		return found != m_Instances.end() ? found->second.Instance : 0;
	}

	void VFXPreview::DrawGizmos(DebugDraw& debugDraw, const Scene& scene, std::span<const Entity> entities, bool bounds)
	{
#ifdef ST_DEBUG
		ST_CORE_ASSERT(IsSortedByHandle(entities), "The entities whose effects' gizmos are drawn must be sorted by entity handle");
#endif
		AssetManagerBase* assets = scene.GetAssetManager();
		if (!assets)
			return;
		const uint32_t shapeColor = DebugDraw::PackColor(c_ShapeColor);
		const auto drawEffect = [&](const Entity& entity, const ParticleSystemComponent& component)
		{
			const Ref<ParticleSystemAsset> asset = assets->PeekLoadedAsset<ParticleSystemAsset>(component.Effect);
			if (!asset)
				return;
			const glm::mat4 world = scene.GetWorldTransform(entity);
			const std::vector<ParticleGPU::GPUEmitterParams>& params = asset->GetEmitterParams();
			const std::vector<ParticleEmitterSpawn>& spawns = asset->GetEmitterSpawns();
			for (size_t index = 0; index < params.size(); index++)
			{
				// Child emitters spawn where their parents' particles are, not on a shape.
				if (!spawns[index].Enabled || spawns[index].Child)
					continue;
				const ParticleGPU::GPUShape& shape = params[index].Shape;
				const glm::quat rotation(shape.Rotation.w, shape.Rotation.x, shape.Rotation.y, shape.Rotation.z);
				const glm::mat4 local = glm::translate(glm::mat4(1.0f), shape.Position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), shape.Scale);
				DrawShape(debugDraw, world * local, shape, (params[index].ModuleFlags & ParticleGPU::c_ModuleShape) != 0, shapeColor);
			}
			if (bounds)
			{
				const ParticleSystemData& data = asset->GetData();
				debugDraw.Box(world * glm::translate(glm::mat4(1.0f), data.BoundsCenter), data.BoundsExtents, c_BoundsColor);
			}
		};

		// From whichever side is smaller, as colliders are (DrawSceneGizmos): this runs every frame, and a selected group may
		// hold most of a large scene.
		const auto effects = scene.GetRegistry().view<ParticleSystemComponent>();
		if (effects.size() < entities.size())
		{
			for (const entt::entity handle : effects)
			{
				if (IsListed(entities, scene, handle))
					drawEffect(Entity(handle, const_cast<Scene*>(&scene)), effects.get<ParticleSystemComponent>(handle));
			}
			return;
		}
		for (const Entity& entity : entities)
		{
			if (entity && entity.HasComponent<ParticleSystemComponent>())
				drawEffect(entity, entity.GetComponent<ParticleSystemComponent>());
		}
	}

	void VFXPreview::DrawBounds(DebugDraw& debugDraw, const Scene& scene, std::span<const UUID> entities)
	{
		AssetManagerBase* assets = scene.GetAssetManager();
		if (!assets)
			return;
		for (const UUID id : entities)
		{
			const Entity entity = scene.GetEntityByUUID(id);
			if (!entity || !entity.HasComponent<ParticleSystemComponent>())
				continue;
			const Ref<ParticleSystemAsset> asset = assets->PeekLoadedAsset<ParticleSystemAsset>(entity.GetComponent<ParticleSystemComponent>().Effect);
			if (!asset)
				continue;
			const ParticleSystemData& data = asset->GetData();
			debugDraw.Box(scene.GetWorldTransform(entity) * glm::translate(glm::mat4(1.0f), data.BoundsCenter), data.BoundsExtents, c_BoundsColor);
		}
	}

}
