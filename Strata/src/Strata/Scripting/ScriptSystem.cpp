#include "stpch.h"
#include "Strata/Scripting/ScriptSystem.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Prefetch.h"
#include "Strata/Input/InputActions.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneHierarchy.h"
#include "Strata/Scripting/ScriptEngine.h"
#include "Strata/Scripting/ScriptHostAPI.h"
#include "Strata/Scripting/ScriptModule.h"
#include "Strata/Scripting/ScriptingComponents.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Strata
{

	namespace
	{

		// Scripts that keep creating work for the current sync point (e.g. a prefab whose script spawns the same prefab
		// in OnCreate) must not hang the frame: what is left after this many rounds waits for the next sync point.
		constexpr uint32_t c_MaxSyncRounds = 64;
		// How many instances ahead callback dispatch prefetches an instance, and the module's object of an instance (once
		// the instance itself has arrived). A callback of a trivial script takes about 20 ns, memory about 100 ns.
		constexpr size_t c_InstancePrefetchDistance = 12;
		constexpr size_t c_ScriptObjectPrefetchDistance = 4;
		// Play starts sort the scripted entities into hierarchy order when at most one entity in this many has scripts: sorting
		// n entities costs about n log n comparisons of a few node reads each, walking the hierarchy a few reads per entity.
		constexpr size_t c_SortedScriptStartRatio = 64;
		// Distinct API problems reported per playing scene before further ones are dropped.
		constexpr size_t c_MaxReportedProblems = 1024;

		bool ImplementsContactCallbacks(const ScriptClassInfo& info)
		{
			return info.Implements(ScriptCallback::OnCollisionEnter) || info.Implements(ScriptCallback::OnCollisionExit)
				|| info.Implements(ScriptCallback::OnTriggerEnter) || info.Implements(ScriptCallback::OnTriggerExit);
		}

		std::string DescribeEntity(const Scene& scene, UUID entityID)
		{
			if (const Entity entity = scene.GetEntityByUUID(entityID))
				return fmt::format("'{}'", entity.GetName());
			return entityID.ToString();
		}

	}

	ScriptSystem::ScriptSystem(Scene& scene, Ref<ScriptEngine> engine)
		: m_Scene(scene), m_Engine(std::move(engine))
	{
		m_Context = RegisterScriptContext(*this);
		if (m_Engine)
			m_Engine->AttachSystem(*this);
	}

	ScriptSystem::~ScriptSystem()
	{
		// Scenes stop their systems before destroying them; this only matters if that did not happen.
		if (m_Running)
		{
			m_CreationBlocked = true;
			DestroyAllInstances(false);
			EndBindingCapture();
		}
		m_Connections.clear();
		if (m_Engine)
			m_Engine->DetachSystem(*this);
		UnregisterScriptContext(*this);
	}

	ScriptModule* ScriptSystem::GetUsableModule() const
	{
		ScriptModule* module = m_Engine ? m_Engine->GetModule() : nullptr;
		return module && !module->IsFaulted() ? module : nullptr;
	}

	ScriptCallSite ScriptSystem::MakeCallSite(const Instance& instance, const char* method) const
	{
		return ScriptCallSite { instance.Class, method, instance.Entity, &m_Scene };
	}

	////////////////////////////////////////////////////////////////////////////////
	// Runtime
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::OnRuntimeStart()
	{
		ST_PROFILE_FUNCTION();

		m_Running = true;
		m_CreationBlocked = false;
		ConnectSignals();
		// Services are offered from the creation of the systems that provide them (before any starts) until they are destroyed.
		if (ICollisionEventSource* contacts = m_Scene.GetService<ICollisionEventSource>())
			m_CollisionListener = contacts->AddCollisionListener([this](const CollisionEvent& event) { OnCollision(event); }, CollisionListenerScope::WatchedEntities);
		if (IAnimationEventSource* animation = m_Scene.GetService<IAnimationEventSource>())
			m_AnimationListener = animation->AddAnimationEventListener([this](const AnimationEventInfo& event) { OnAnimationEvent(event); });
		if (IUIEvents* ui = m_Scene.GetService<IUIEvents>())
			m_UIListener = ui->AddUIEventListener([this](const UIEventInfo& event) { OnUIEvent(event); });
		if (IJointControl* joints = m_Scene.GetService<IJointControl>())
			m_JointBreakListener = joints->AddJointBreakListener([this](const JointBreakEvent& event) { OnJointBreak(event); });

		// The scripted entities in hierarchy order, so that creation is deterministic: sorted when they are few among many
		// entities (a play start must not walk a million-entity hierarchy for a few scripts), else taken from the hierarchy.
		std::vector<Entity> scripted;
		const auto& scripts = m_Scene.GetRegistry().storage<ScriptComponent>();
		if (scripts.size() <= m_Scene.GetEntityCount() / c_SortedScriptStartRatio)
		{
			scripted.reserve(scripts.size());
			for (const entt::entity handle : static_cast<const entt::sparse_set&>(scripts))
			{
				if (m_Scene.GetRegistry().all_of<HierarchyComponent>(handle))
					scripted.emplace_back(handle, &m_Scene);
			}
			std::sort(scripted.begin(), scripted.end(), [this](Entity a, Entity b) { return m_Scene.CompareHierarchyOrder(a, b) < 0; });
		}
		else
		{
			for (const Entity entity : m_Scene.GetEntitiesInHierarchyOrder())
			{
				if (entity.HasComponent<ScriptComponent>())
					scripted.push_back(entity);
			}
		}
		for (const Entity entity : scripted)
			MarkDirty(entity.GetUUID());

		if (!m_DirtyEntities.empty() && !(m_Engine && m_Engine->IsModuleLoaded()))
			ST_CORE_WARN("Scene '{}' has Script components but no script module is loaded; its scripts do not run", m_Scene.GetName());
	}

	void ScriptSystem::OnRuntimeStarted()
	{
		ST_PROFILE_FUNCTION();

		SyncPoint();
	}

	void ScriptSystem::EndBindingCapture()
	{
		// A rebinding menu's capture ends with its scripts: while it listens every action reads as up, and nobody would poll it.
		if (m_BindingCapture != 0 && InputActions::GetCaptureId() == m_BindingCapture && InputActions::IsCapturing())
			InputActions::CancelCapture();
		m_BindingCapture = 0;
	}

	void ScriptSystem::OnRuntimeStop()
	{
		ST_PROFILE_FUNCTION();

		if (!m_Running)
			return;

		if (m_CollisionListener != c_InvalidCollisionListener)
		{
			if (ICollisionEventSource* contacts = m_Scene.GetService<ICollisionEventSource>())
				contacts->RemoveCollisionListener(m_CollisionListener);
			m_CollisionListener = c_InvalidCollisionListener;
		}
		if (m_AnimationListener != 0)
		{
			if (IAnimationEventSource* animation = m_Scene.GetService<IAnimationEventSource>())
				animation->RemoveAnimationEventListener(m_AnimationListener);
			m_AnimationListener = 0;
		}
		if (m_UIListener != 0)
		{
			if (IUIEvents* ui = m_Scene.GetService<IUIEvents>())
				ui->RemoveUIEventListener(m_UIListener);
			m_UIListener = 0;
		}
		if (m_JointBreakListener != c_InvalidJointBreakListener)
		{
			if (IJointControl* joints = m_Scene.GetService<IJointControl>())
				joints->RemoveJointBreakListener(m_JointBreakListener);
			m_JointBreakListener = c_InvalidJointBreakListener;
		}
		m_CreationBlocked = true;
		DestroyAllInstances(true);
		// After OnDestroy, which may still release the grabs itself.
		ReleaseGrabs();
		// After OnDestroy, which may still request or release assets: what the scripts kept loaded may go now.
		m_AssetPins.clear();
		m_AssetGroups.clear();
		m_Connections.clear();
		ClearUpdateOrder();
		m_PendingStart.clear();
		m_PendingReloads.clear();
		m_DirtyEntities.clear();
		m_DirtySet.clear();
		m_CreationQueue.clear();
		m_CreationQueued.clear();
		m_CreationCursor = 0;
		m_DeferredDestroys.clear();
		m_ReconcileAll = false;
		EndBindingCapture();
		m_Running = false;
		m_CreationBlocked = false;
	}

	void ScriptSystem::OnUpdate(Timestep timestep)
	{
		ST_PROFILE_FUNCTION();

		m_DeltaTime = timestep;
		SyncPoint();
		RebuildUpdateOrder();
		RunCallbacks(ScriptCallback::OnUpdate, timestep);
		SyncPoint();
	}

	void ScriptSystem::OnFixedUpdate(float fixedTimestep)
	{
		ST_PROFILE_FUNCTION();

		RunCallbacks(ScriptCallback::OnFixedUpdate, fixedTimestep);
		SyncPoint();
	}

	void ScriptSystem::OnLateUpdate(Timestep timestep)
	{
		ST_PROFILE_FUNCTION();

		m_DeltaTime = timestep;
		RunCallbacks(ScriptCallback::OnLateUpdate, timestep);
		SyncPoint();
	}

	void ScriptSystem::OnEntityDestroying(const Entity& entity)
	{
		const UUID entityID = entity.GetUUID();
		auto it = m_Instances.find(entityID);
		if (it == m_Instances.end())
			return;

		// A copy: OnDestroy runs script code, which may change the instance lists.
		const std::vector<Ref<Instance>> instances = it->second;
		for (auto instance = instances.rbegin(); instance != instances.rend(); ++instance)
			DestroyInstance(**instance, true);
		RemoveDestroyedInstances(entityID);

		// Should the entity survive after all (a script moved it out of the destroyed hierarchy), it gets new instances.
		if (entity.HasComponent<ScriptComponent>())
			MarkDirty(entityID);
	}

	void ScriptSystem::RunCallbacks(ScriptCallback callback, float argument)
	{
		ScriptModule* module = GetUsableModule();
		if (!module || !m_Running)
			return;

		// Only instances whose class implements the callback are listed. Instances created during this phase are appended
		// and wait for the next phase (indices stay valid; the list is read by index because appending may reallocate it).
		// The instances stay alive while listed: m_UpdateOrder owns them and is not rebuilt during the walk.
		const std::vector<Instance*>& dispatch = GetDispatchList(callback);
		const entt::registry& registry = m_Scene.GetRegistry();
		const bool wasDispatching = m_Dispatching;
		m_Dispatching = true;
		const size_t count = dispatch.size();
		for (size_t index = 0; index < count; index++)
		{
			// Instances live in heap blocks of their own, and so do the module's script objects, so the first read of each
			// waits for memory unless it was fetched ahead. The hardware prefetchers do that only when they recognize the
			// allocation pattern, which they track by the address of the reading instruction: with identical sources, a
			// frame of 300,000 trivial scripts took 6.6 or 9.8 ms depending on where unrelated code moved this loop. The
			// loop fetches ahead itself, so it is fast in every code layout. Prefetching never faults, so it may name module
			// memory outside a guarded call (and instances the walk will skip).
			if (index + c_InstancePrefetchDistance < count)
			{
				const Instance* ahead = dispatch[index + c_InstancePrefetchDistance];
				Prefetch(ahead);
				Prefetch(&ahead->Removed);
			}
			if (index + c_ScriptObjectPrefetchDistance < count)
				Prefetch(dispatch[index + c_ScriptObjectPrefetchDistance]->Handle);

			Instance& instance = *dispatch[index];
			if (instance.Removed || instance.Disabled || !instance.Created || !instance.Handle)
				continue;

			// Entities destroyed during this frame keep updating until the frame ends, like every other system sees them.
			// Activity is read from the cache the scene keeps exact.
			const entt::entity handle = instance.EntityHandle;
			if (!registry.valid(handle) || registry.get<IDComponent>(handle).ID != instance.Entity || !registry.get<WorldTransformComponent>(handle).ActiveInHierarchy)
				continue;

			Invoke(instance, callback, argument);
			if (module->IsFaulted())
				break;
		}
		m_Dispatching = wasDispatching;
	}

	void ScriptSystem::Invoke(Instance& instance, ScriptCallback callback, float argument)
	{
		ScriptModule* module = GetUsableModule();
		if (!module || !instance.Handle)
			return;

		const ScriptCallSite site = MakeCallSite(instance, ScriptCallbackToString(callback));
		HandleCallResult(instance, callback, module->InvokeCallback(site, instance.Handle, callback, argument));
	}

	void ScriptSystem::HandleCallResult(Instance& instance, ScriptCallback callback, ScriptCallResult result)
	{
		if (result != ScriptCallResult::Exception)
			return;

		instance.Disabled = true;
		const ScriptModule* module = m_Engine ? m_Engine->GetModule() : nullptr;
		Log::GetScriptLogger()->error("Script '{}' on entity {} threw an exception in {}: {}. The script is disabled.", instance.ClassName,
			DescribeEntity(m_Scene, instance.Entity), ScriptCallbackToString(callback), module ? module->GetLastExceptionMessage() : std::string());
	}

	////////////////////////////////////////////////////////////////////////////////
	// Contacts
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::OnCollision(const CollisionEvent& event)
	{
		const bool begin = event.Type == CollisionEventType::Begin;
		ScriptCallback callback = begin ? ScriptCallback::OnCollisionEnter : ScriptCallback::OnCollisionExit;
		if (event.IsTrigger)
			callback = begin ? ScriptCallback::OnTriggerEnter : ScriptCallback::OnTriggerExit;
		DeliverContact(event.AID, event.BID, begin, callback, event.Point, event.Normal);
		DeliverContact(event.BID, event.AID, begin, callback, event.Point, -event.Normal);
	}

	void ScriptSystem::UpdateContactWatch(Instance& instance)
	{
		const bool watch = !instance.Removed && instance.Handle && instance.Class && ImplementsContactCallbacks(*instance.Class);
		if (watch == instance.WatchesContacts)
			return;
		instance.WatchesContacts = watch;
		// The source exists for as long as instances do (see OnRuntimeStart), so watches stay balanced.
		ICollisionEventSource* contacts = m_Scene.GetService<ICollisionEventSource>();
		if (!contacts)
			return;
		if (watch)
			contacts->WatchCollisions(instance.Entity);
		else
			contacts->UnwatchCollisions(instance.Entity);
	}

	void ScriptSystem::DeliverContact(UUID entityID, UUID otherID, bool begin, ScriptCallback callback, const glm::vec3& point, const glm::vec3& normal)
	{
		if (!m_Running || !GetUsableModule())
			return;
		auto it = m_Instances.find(entityID);
		if (it == m_Instances.end())
			return;
		// Like the update callbacks, contacts begin for the scripts of active entities only (entities destroyed during this
		// frame included). A contact that began ends for the scripts that were told, also when their entity was deactivated
		// meanwhile (that ends its contacts): every Enter has its Exit.
		const Entity entity = m_Scene.GetEntityByUUID(entityID);
		if (!entity || (begin && !m_Scene.IsActiveInHierarchy(entity)))
			return;

		StrataScriptCollision contact = {};
		contact.StructSize = sizeof(StrataScriptCollision);
		contact.Other = static_cast<uint64_t>(otherID);
		for (int axis = 0; axis < 3; axis++)
		{
			contact.Point[axis] = point[axis];
			contact.Normal[axis] = normal[axis];
		}

		// A copy: the callbacks may add or remove scripts (removed instances are flagged and skipped).
		const std::vector<Ref<Instance>> instances = it->second;
		for (const Ref<Instance>& instance : instances)
		{
			if (instance->Removed || instance->Disabled || !instance->Created || !instance->Handle)
				continue;
			// Whether or not the script implements the callback: one that only implements the Exit still gets it.
			if (begin)
				instance->Contacts.insert(otherID);
			else if (instance->Contacts.erase(otherID) == 0)
				continue;
			if (!instance->Class->Implements(callback))
				continue;

			ScriptModule* module = GetUsableModule();
			if (!module)
				return;
			const ScriptCallSite site = MakeCallSite(*instance, ScriptCallbackToString(callback));
			HandleCallResult(*instance, callback, module->InvokeContactCallback(site, instance->Handle, callback, contact));
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Animation events
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::OnAnimationEvent(const AnimationEventInfo& event)
	{
		if (!m_Running || !GetUsableModule())
			return;
		auto it = m_Instances.find(event.AnimatorID);
		if (it == m_Instances.end() || !event.Animator || !m_Scene.IsActiveInHierarchy(event.Animator))
			return;

		// A copy: the callbacks may add or remove scripts (removed instances are flagged and skipped).
		const std::vector<Ref<Instance>> instances = it->second;
		for (const Ref<Instance>& instance : instances)
		{
			if (instance->Removed || instance->Disabled || !instance->Created || !instance->Handle || !instance->Class->Implements(ScriptCallback::OnAnimationEvent))
				continue;
			ScriptModule* module = GetUsableModule();
			if (!module)
				return;
			const ScriptCallSite site = MakeCallSite(*instance, ScriptCallbackToString(ScriptCallback::OnAnimationEvent));
			HandleCallResult(*instance, ScriptCallback::OnAnimationEvent, module->InvokeAnimationEventCallback(site, instance->Handle, event.Name));
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Game UI events
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::OnUIEvent(const UIEventInfo& event)
	{
		if (!m_Running || !GetUsableModule())
			return;
		ScriptCallback callback = ScriptCallback::OnUIClick;
		switch (event.Type)
		{
			case UIEventType::Click: callback = ScriptCallback::OnUIClick; break;
			case UIEventType::ValueChanged: callback = ScriptCallback::OnUIValueChanged; break;
			case UIEventType::FocusChanged: callback = ScriptCallback::OnUIFocusChanged; break;
			case UIEventType::Submit: callback = ScriptCallback::OnUISubmit; break;
		}

		// The widget's scripts, then its target's: a copy of each list, since the callbacks may add or remove scripts
		// (removed instances are flagged and skipped). An instance on both is called once (the target is never the widget).
		const uint64_t widget = static_cast<uint64_t>(event.WidgetID);
		for (const Entity receiver : { event.Widget, event.Target })
		{
			if (!receiver || !m_Scene.GetRegistry().valid(receiver.GetHandle()))
				continue;
			auto it = m_Instances.find(receiver.GetUUID());
			if (it == m_Instances.end())
				continue;
			const std::vector<Ref<Instance>> instances = it->second;
			for (const Ref<Instance>& instance : instances)
			{
				if (instance->Removed || instance->Disabled || !instance->Created || !instance->Handle || !instance->Class->Implements(callback))
					continue;
				ScriptModule* module = GetUsableModule();
				if (!module)
					return;
				const ScriptCallSite site = MakeCallSite(*instance, ScriptCallbackToString(callback));
				HandleCallResult(*instance, callback, module->InvokeUIEventCallback(site, instance->Handle, callback, widget, event.Value, event.Focused));
			}
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Physics joints
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::OnJointBreak(const JointBreakEvent& event)
	{
		if (!m_Running || !GetUsableModule())
			return;

		StrataScriptJointBreak jointBreak = {};
		jointBreak.StructSize = sizeof(StrataScriptJointBreak);
		jointBreak.Joint = static_cast<uint64_t>(event.JointID);
		jointBreak.BodyA = static_cast<uint64_t>(event.BodyAID);
		jointBreak.BodyB = static_cast<uint64_t>(event.BodyBID);
		for (int axis = 0; axis < 3; axis++)
		{
			jointBreak.Force[axis] = event.Force[axis];
			jointBreak.Torque[axis] = event.Torque[axis];
		}

		// The joint's scripts, then body A's and body B's: an entity that is more than one of them (a joint on its own body)
		// is called once. Like the animation events, the event reaches active entities only.
		const UUID receivers[] = { event.JointID, event.BodyAID, event.BodyBID };
		for (size_t index = 0; index < std::size(receivers); index++)
		{
			const UUID receiverID = receivers[index];
			if (!receiverID.IsValid() || std::find(receivers, receivers + index, receiverID) != receivers + index)
				continue;
			auto it = m_Instances.find(receiverID);
			if (it == m_Instances.end())
				continue;
			const Entity receiver = m_Scene.GetEntityByUUID(receiverID);
			if (!receiver || !m_Scene.IsActiveInHierarchy(receiver))
				continue;

			// A copy: the callbacks may add or remove scripts (removed instances are flagged and skipped).
			const std::vector<Ref<Instance>> instances = it->second;
			for (const Ref<Instance>& instance : instances)
			{
				if (instance->Removed || instance->Disabled || !instance->Created || !instance->Handle || !instance->Class->Implements(ScriptCallback::OnJointBreak))
					continue;
				ScriptModule* module = GetUsableModule();
				if (!module)
					return;
				const ScriptCallSite site = MakeCallSite(*instance, ScriptCallbackToString(ScriptCallback::OnJointBreak));
				HandleCallResult(*instance, ScriptCallback::OnJointBreak, module->InvokeJointBreakCallback(site, instance->Handle, jointBreak));
			}
		}
	}

	void ScriptSystem::AddGrab(PhysicsGrabID grab, const glm::quat& rotation)
	{
		// Grabs end without the scripts' word (their body destroyed, play stopped): forget those once there are many, so a game
		// that grabs and drops all along keeps a short list.
		constexpr size_t c_GrabsBeforeCleanup = 64;
		if (m_Grabs.size() >= c_GrabsBeforeCleanup)
		{
			IJointControl* joints = m_Scene.GetService<IJointControl>();
			std::erase_if(m_Grabs, [joints](const auto& entry) { return !joints || !joints->IsGrabbing(entry.first); });
		}
		m_Grabs[grab] = rotation;
	}

	glm::quat* ScriptSystem::FindGrabRotation(PhysicsGrabID grab)
	{
		auto it = m_Grabs.find(grab);
		return it != m_Grabs.end() ? &it->second : nullptr;
	}

	void ScriptSystem::RemoveGrab(PhysicsGrabID grab)
	{
		m_Grabs.erase(grab);
	}

	void ScriptSystem::ReleaseGrabs()
	{
		if (m_Grabs.empty())
			return;
		if (IJointControl* joints = m_Scene.GetService<IJointControl>())
		{
			for (const auto& [grab, rotation] : m_Grabs)
				joints->ReleaseGrab(grab);
		}
		m_Grabs.clear();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Change tracking
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::ConnectSignals()
	{
		m_Connections.clear();
		entt::registry& registry = m_Scene.GetRegistry();
		m_Connections.emplace_back(registry.on_construct<ScriptComponent>().connect<&ScriptSystem::OnScriptComponentChanged>(*this));
		m_Connections.emplace_back(registry.on_update<ScriptComponent>().connect<&ScriptSystem::OnScriptComponentChanged>(*this));
		m_Connections.emplace_back(registry.on_destroy<ScriptComponent>().connect<&ScriptSystem::OnScriptComponentChanged>(*this));
	}

	void ScriptSystem::OnScriptComponentChanged(entt::registry& registry, entt::entity handle)
	{
		// While an entity is being destroyed its ID may already be gone; a full pass then finds the orphaned instances.
		if (const IDComponent* id = registry.try_get<IDComponent>(handle))
			MarkDirty(id->ID);
		else
			m_ReconcileAll = true;
	}

	void ScriptSystem::MarkDirty(UUID entity)
	{
		if (m_DirtySet.insert(entity).second)
			m_DirtyEntities.push_back(entity);
		if (m_CreationQueued.insert(entity).second)
			m_CreationQueue.push_back(entity);
	}

	bool ScriptSystem::HasPendingWork() const
	{
		return !m_DeferredDestroys.empty() || !m_DirtyEntities.empty() || m_ReconcileAll || !m_PendingStart.empty() || !m_PendingReloads.empty();
	}

	void ScriptSystem::SyncPoint()
	{
		for (uint32_t round = 0; m_Running && HasPendingWork(); round++)
		{
			if (round == c_MaxSyncRounds)
			{
				ReportProblem("Scripting", fmt::format("scripts keep creating scripted entities while starting; the rest is created at the next update "
					"(after {} rounds)", c_MaxSyncRounds));
				// Removals still complete now (each instance is destroyed once, so this ends); creation waits.
				DestroyRemovedInstances(m_UpdateOrder);
				return;
			}

			FlushDeferredDestroys();
			ReconcileDirtyEntities(true);
			RunPendingReloads();
			RunPendingStarts();
		}
	}

	void ScriptSystem::FlushDeferredDestroys()
	{
		const std::vector<UUID> destroys = std::move(m_DeferredDestroys);
		m_DeferredDestroys.clear();
		// One batch, so that destroying many entities of a long sibling list compacts it once.
		std::vector<Entity> entities;
		entities.reserve(destroys.size());
		for (UUID entityID : destroys)
		{
			if (const Entity entity = m_Scene.GetEntityByUUID(entityID))
				entities.push_back(entity);
		}
		m_Scene.DestroyEntities(entities);
	}

	void ScriptSystem::ReconcileDirtyEntities(bool allowRemovals)
	{
		if (m_ReconcileAll)
		{
			// Every entity that has scripts or instances, in hierarchy order so creation stays deterministic.
			m_ReconcileAll = false;
			for (const Entity entity : m_Scene.GetEntitiesInHierarchyOrder())
			{
				if (entity.HasComponent<ScriptComponent>() || m_Instances.count(entity.GetUUID()))
					MarkDirty(entity.GetUUID());
			}
			std::vector<UUID> orphaned;
			for (const auto& [entityID, instances] : m_Instances)
			{
				if (!m_Scene.GetEntityByUUID(entityID))
					orphaned.push_back(entityID);
			}
			std::sort(orphaned.begin(), orphaned.end());
			for (UUID entityID : orphaned)
				MarkDirty(entityID);
		}

		if (allowRemovals)
		{
			const std::vector<UUID> dirty = std::move(m_DirtyEntities);
			m_DirtyEntities.clear();
			m_DirtySet.clear();
			// The entities queued for creation are all among them (MarkDirty queues both).
			m_CreationQueue.clear();
			m_CreationQueued.clear();
			m_CreationCursor = 0;
			for (UUID entityID : dirty)
				ReconcileEntity(entityID, true);
			return;
		}

		// Creation only (script code may be on the stack): the entities stay queued for the next full pass. Each entity
		// changed since the previous creation pass is reconciled once, so spawning many scripted entities in one update
		// stays linear. Script code run by the creations may queue more entities; this loop takes them too, and so does a
		// creation pass nested in that code (both advance the same cursor).
		while (m_CreationCursor < m_CreationQueue.size())
		{
			const UUID entityID = m_CreationQueue[m_CreationCursor++];
			m_CreationQueued.erase(entityID);
			ReconcileEntity(entityID, false);
		}
		m_CreationQueue.clear();
		m_CreationCursor = 0;
	}

	void ScriptSystem::ReconcileEntity(UUID entityID, bool allowRemovals)
	{
		m_ReconcileCount++;
		const Entity entity = m_Scene.GetEntityByUUID(entityID);

		if (allowRemovals)
		{
			auto it = m_Instances.find(entityID);
			if (it != m_Instances.end())
			{
				// Copies: destroying instances runs script code, which may change the component and the lists.
				const std::vector<Ref<Instance>> instances = it->second;
				for (auto instance = instances.rbegin(); instance != instances.rend(); ++instance)
				{
					const ScriptComponent* component = entity ? entity.TryGetComponent<ScriptComponent>() : nullptr;
					if (!(*instance)->Removed && component && component->FindScript((*instance)->ClassName))
						continue;
					DestroyInstance(**instance, entity.IsValid());
				}
				RemoveDestroyedInstances(entityID);
			}
		}

		const ScriptComponent* component = entity ? entity.TryGetComponent<ScriptComponent>() : nullptr;
		ScriptModule* module = GetUsableModule();
		if (!component || component->Scripts.empty() || m_CreationBlocked || !module)
			return;

		// Usually every entry has its instance already (the entity changed in some other way): then there is nothing to
		// create, and no reason to copy the entries.
		const bool complete = std::all_of(component->Scripts.begin(), component->Scripts.end(),
			[&](const ScriptEntry& entry) { return FindInstance(entityID, entry.ClassName) != nullptr; });
		if (!complete)
		{
			// A copy: constructors run script code, which may change the component.
			const std::vector<ScriptEntry> entries = component->Scripts;
			std::unordered_set<std::string> seen;
			for (const ScriptEntry& entry : entries)
			{
				if (!seen.insert(entry.ClassName).second)
				{
					ReportProblem("Script component", fmt::format("entity {} lists script '{}' more than once; the duplicate is ignored", DescribeEntity(m_Scene, entityID), entry.ClassName));
					continue;
				}
				if (FindInstance(entityID, entry.ClassName))
					continue;

				const ScriptClassInfo* info = module->FindClass(entry.ClassName);
				if (!info)
				{
					ReportProblem("Script component", fmt::format("entity {} uses script '{}', which the module '{}' does not contain", DescribeEntity(m_Scene, entityID),
						entry.ClassName, module->GetName()));
					continue;
				}

				CreateInstance(entity, entry, *info);
				if (!GetUsableModule() || !entity.IsValid())
					return;
			}
		}

		// Keep the instances in entry order (the update order on this entity).
		auto it = m_Instances.find(entityID);
		const ScriptComponent* current = entity.TryGetComponent<ScriptComponent>();
		if (it != m_Instances.end() && current)
		{
			auto entryIndex = [current](const Ref<Instance>& instance)
			{
				for (size_t index = 0; index < current->Scripts.size(); index++)
				{
					if (current->Scripts[index].ClassName == instance->ClassName)
						return index;
				}
				return current->Scripts.size();
			};
			std::stable_sort(it->second.begin(), it->second.end(), [&](const Ref<Instance>& a, const Ref<Instance>& b) { return entryIndex(a) < entryIndex(b); });
		}
	}

	void ScriptSystem::RunPendingReloads()
	{
		const std::vector<Ref<Instance>> reloads = std::move(m_PendingReloads);
		m_PendingReloads.clear();
		for (const Ref<Instance>& instance : reloads)
		{
			if (!GetUsableModule())
				return;
			if (!instance->Removed && instance->Handle && !instance->Disabled && instance->Class->Implements(ScriptCallback::OnReload))
				Invoke(*instance, ScriptCallback::OnReload, 0.0f);
		}
	}

	void ScriptSystem::RunPendingStarts()
	{
		const std::vector<Ref<Instance>> starts = std::move(m_PendingStart);
		m_PendingStart.clear();
		for (const Ref<Instance>& instance : starts)
		{
			if (!GetUsableModule())
				return;
			if (instance->Removed || instance->Created || !instance->Handle)
				continue;

			// Marked first: OnCreate runs once, even if it throws.
			instance->Created = true;
			if (instance->Class->Implements(ScriptCallback::OnCreate))
				Invoke(*instance, ScriptCallback::OnCreate, 0.0f);
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Instances
	////////////////////////////////////////////////////////////////////////////////

	Ref<ScriptSystem::Instance> ScriptSystem::FindInstance(UUID entity, std::string_view className) const
	{
		auto it = m_Instances.find(entity);
		if (it == m_Instances.end())
			return nullptr;
		for (const Ref<Instance>& instance : it->second)
		{
			if (!instance->Removed && instance->ClassName == className)
				return instance;
		}
		return nullptr;
	}

	Ref<ScriptSystem::Instance> ScriptSystem::CreateInstance(Entity entity, const ScriptEntry& entry, const ScriptClassInfo& info)
	{
		Ref<Instance> instance = CreateRef<Instance>();
		instance->Entity = entity.GetUUID();
		instance->EntityHandle = entity.GetHandle();
		instance->ClassName = info.Name;
		instance->Class = &info;

		// Registered before construction, so script code run by the constructor sees it as existing (and never creates it
		// a second time).
		m_Instances[instance->Entity].push_back(instance);
		m_InstanceSetVersion++;
		if (!ConstructInstance(*instance, &entry))
		{
			instance->Removed = true;
			RemoveDestroyedInstances(instance->Entity);
			return nullptr;
		}

		AppendToUpdateOrder(instance);
		m_PendingStart.push_back(instance);
		return instance;
	}

	bool ScriptSystem::ConstructInstance(Instance& instance, const ScriptEntry* entry)
	{
		ScriptModule* module = GetUsableModule();
		if (!module || !instance.Class)
			return false;

		StrataScriptInstance handle = nullptr;
		const ScriptCallResult result = module->CreateInstance(MakeCallSite(instance, "Create"), m_Context, &handle);
		if (result != ScriptCallResult::Ok)
		{
			if (result == ScriptCallResult::Exception)
			{
				Log::GetScriptLogger()->error("Script '{}' on entity {} threw an exception in its constructor: {}. The script is not created.", instance.ClassName,
					DescribeEntity(m_Scene, instance.Entity), module->GetLastExceptionMessage());
			}
			return false;
		}

		instance.Handle = handle;
		UpdateContactWatch(instance);
		if (entry)
			ApplyFieldOverrides(instance, entry->Fields, true);
		return true;
	}

	void ScriptSystem::ApplyFieldOverrides(Instance& instance, const std::vector<ScriptFieldValue>& fields, bool reportProblems)
	{
		for (const ScriptFieldValue& field : fields)
		{
			ScriptModule* module = GetUsableModule();
			if (!module || !instance.Handle)
				return;

			const uint32_t index = instance.Class->FindFieldIndex(field.Name);
			if (index == UINT32_MAX)
			{
				if (reportProblems)
					ReportProblem("Script fields", fmt::format("script '{}' has no field '{}'; the stored value is ignored", instance.ClassName, field.Name));
				continue;
			}

			// Serialized enum values are integers (script fields have no enum type).
			const PropertyType storedType = field.Type == PropertyType::Enum ? PropertyType::Int : field.Type;
			const ScriptFieldInfo& info = instance.Class->Fields[index];
			if (storedType != info.Type || field.Value.index() != GetPropertyValueIndex(info.Type))
			{
				if (reportProblems)
				{
					ReportProblem("Script fields", fmt::format("field '{}.{}' is {}, but the stored value is {}; it is ignored", instance.ClassName, field.Name,
						PropertyTypeToString(info.Type), PropertyTypeToString(field.Type)));
				}
				continue;
			}

			const ScriptCallResult result = module->SetField(MakeCallSite(instance, "SetField"), instance.Handle, index, field.Value);
			if (result == ScriptCallResult::Exception)
			{
				Log::GetScriptLogger()->error("Script '{}' on entity {} threw an exception while setting field '{}': {}", instance.ClassName,
					DescribeEntity(m_Scene, instance.Entity), field.Name, module->GetLastExceptionMessage());
			}
		}
	}

	void ScriptSystem::DestroyInstance(Instance& instance, bool callOnDestroy)
	{
		if (instance.Removed && !instance.Handle)
			return;
		instance.Removed = true;
		UpdateContactWatch(instance);
		m_InstanceSetVersion++;
		// Gone once this returns; it stays in the update order (skipped) until the order is compacted.
		m_RemovalsSinceCompaction++;
		if (!instance.Handle)
			return;

		// A faulted module is never called again: its instances are abandoned (their memory is leaked).
		if (ScriptModule* module = GetUsableModule())
		{
			if (callOnDestroy && instance.Created && !instance.Disabled && instance.Class->Implements(ScriptCallback::OnDestroy))
				Invoke(instance, ScriptCallback::OnDestroy, 0.0f);

			if (!module->IsFaulted() && instance.Handle)
			{
				const ScriptCallResult result = module->DestroyInstance(MakeCallSite(instance, "Destroy"), instance.Handle);
				if (result == ScriptCallResult::Exception)
				{
					Log::GetScriptLogger()->error("Script '{}' on entity {} threw an exception in its destructor: {}", instance.ClassName,
						DescribeEntity(m_Scene, instance.Entity), module->GetLastExceptionMessage());
				}
			}
		}
		instance.Handle = nullptr;
	}

	void ScriptSystem::DestroyAllInstances(bool callOnDestroy)
	{
		// Descendants before ancestors and the last script of an entity first: the reverse of the update order. Instances
		// of entities that left the scene without notice come first then; their entities are gone (no OnDestroy).
		std::vector<Ref<Instance>> order = CollectInstances();
		std::reverse(order.begin(), order.end());
		for (const Ref<Instance>& instance : order)
			DestroyInstance(*instance, callOnDestroy && m_Scene.GetEntityByUUID(instance->Entity).IsValid());

		m_Instances.clear();
		ClearUpdateOrder();
		m_PendingStart.clear();
		m_PendingReloads.clear();
	}

	std::vector<Ref<ScriptSystem::Instance>> ScriptSystem::CollectInstances()
	{
		RebuildUpdateOrder();
		// Destroyed instances that are still listed are left out.
		std::vector<Ref<Instance>> instances;
		instances.reserve(m_UpdateOrder.size());
		std::copy_if(m_UpdateOrder.begin(), m_UpdateOrder.end(), std::back_inserter(instances), [](const Ref<Instance>& instance) { return !IsDestroyed(instance); });

		std::vector<UUID> orphaned;
		for (const auto& [entityID, entityInstances] : m_Instances)
		{
			if (!m_Scene.GetEntityByUUID(entityID))
				orphaned.push_back(entityID);
		}
		std::sort(orphaned.begin(), orphaned.end());
		for (UUID entityID : orphaned)
		{
			const std::vector<Ref<Instance>>& entityInstances = m_Instances[entityID];
			instances.insert(instances.end(), entityInstances.begin(), entityInstances.end());
		}
		return instances;
	}

	void ScriptSystem::DestroyRemovedInstances(std::vector<Ref<Instance>> order)
	{
		// OnDestroy may remove further scripts, also of instances this pass already went by: repeat until a pass finds
		// none. Every instance is destroyed at most once, so this ends.
		bool destroyedAny = true;
		while (destroyedAny)
		{
			destroyedAny = false;
			for (auto it = order.rbegin(); it != order.rend(); ++it)
			{
				Instance& instance = **it;
				if (!instance.Removed || !instance.Handle)
					continue;
				DestroyInstance(instance, m_Scene.GetEntityByUUID(instance.Entity).IsValid());
				destroyedAny = true;
			}
		}
		for (const Ref<Instance>& instance : order)
		{
			if (instance->Removed)
				RemoveDestroyedInstances(instance->Entity);
		}
	}

	void ScriptSystem::RemoveDestroyedInstances(UUID entity)
	{
		auto it = m_Instances.find(entity);
		if (it == m_Instances.end())
			return;
		std::vector<Ref<Instance>>& instances = it->second;
		const size_t count = instances.size();
		instances.erase(std::remove_if(instances.begin(), instances.end(), &IsDestroyed), instances.end());
		if (instances.size() != count)
			m_InstanceSetVersion++;
		if (instances.empty())
			m_Instances.erase(it);
	}

	template<typename Element>
	void ScriptSystem::MergeIntoOrder(std::vector<Element>& list, size_t count, const std::vector<entt::entity>& entities, std::vector<std::vector<Element>>& groups) const
	{
		std::vector<size_t> positions(entities.size());
		size_t total = count;
		size_t from = 0;
		for (size_t index = 0; index < entities.size(); index++)
		{
			from = FindOrderPosition(list, from, count, Entity(entities[index], &m_Scene));
			positions[index] = from;
			total += groups[index].size();
		}

		// From the back, within the list (entries after `count` are dropped).
		list.resize(std::max(total, list.size()));
		size_t write = total;
		size_t read = count;
		for (size_t index = entities.size(); index-- > 0;)
		{
			while (read > positions[index])
				list[--write] = std::move(list[--read]);
			for (auto element = groups[index].rbegin(); element != groups[index].rend(); ++element)
				list[--write] = std::move(*element);
		}
		list.resize(total);
	}

	template<typename Element>
	size_t ScriptSystem::FindOrderPosition(const std::vector<Element>& list, size_t first, size_t last, Entity entity) const
	{
		const entt::registry& registry = m_Scene.GetRegistry();
		while (first < last)
		{
			const size_t middle = first + (last - first) / 2;
			// A destroyed instance (or one whose entity went without notice) cannot be compared: the probe moves on to the
			// next entry that can. Positions among such entries are all equally right.
			size_t probe = middle;
			while (probe < last && ((list[probe]->Removed && !list[probe]->Handle) || !registry.valid(list[probe]->EntityHandle)))
				probe++;
			if (probe == last)
				last = middle;
			else if (m_Scene.CompareHierarchyOrder(Entity(list[probe]->EntityHandle, &m_Scene), entity) < 0)
				first = probe + 1;
			else
				last = middle;
		}
		return first;
	}

	void ScriptSystem::RebuildUpdateOrder()
	{
		const uint64_t hierarchyVersion = m_Scene.GetHierarchyVersion();
		if (m_OrderInstanceSetVersion == m_InstanceSetVersion && m_OrderHierarchyVersion == hierarchyVersion)
			return;
		ST_CORE_ASSERT(!m_Dispatching, "The script update order changed while callbacks were dispatched from it");
		if (m_OrderNeedsFullBuild)
		{
			BuildUpdateOrderFromScene();
			return;
		}

		// The entities whose instances are placed (again): scripted entities of the subtrees that moved since the order was
		// computed, and entities with new instances. Every other pair of entities keeps its relative order, since creating
		// and destroying entities never reorders the others (see Scene::GetHierarchyMoves).
		const entt::registry& registry = m_Scene.GetRegistry();
		std::vector<entt::entity> placing;
		std::unordered_set<entt::entity> placingSet;
		const auto place = [&](entt::entity handle)
		{
			if (placingSet.insert(handle).second)
				placing.push_back(handle);
		};
		if (m_PlacedCount > 0 && m_OrderHierarchyVersion != hierarchyVersion)
		{
			std::vector<entt::entity> moved;
			if (!m_Scene.GetHierarchyMoves(m_OrderHierarchyVersion, moved))
			{
				BuildUpdateOrderFromScene();
				return;
			}
			// Each entity is examined once, also when moved subtrees nest or an entity moved several times.
			std::unordered_set<entt::entity> visited;
			std::vector<entt::entity> stack;
			for (const entt::entity root : moved)
			{
				if (!registry.valid(root) || !visited.insert(root).second)
					continue;
				stack.push_back(root);
				while (!stack.empty())
				{
					const entt::entity current = stack.back();
					stack.pop_back();
					if (m_Instances.contains(registry.get<IDComponent>(current).ID))
						place(current);
					for (entt::entity child = registry.get<HierarchyComponent>(current).FirstChild; child != entt::null; child = registry.get<HierarchyComponent>(child).NextSibling)
					{
						if (visited.insert(child).second)
							stack.push_back(child);
					}
				}
			}
		}
		for (size_t index = m_PlacedCount; index < m_UpdateOrder.size(); index++)
		{
			const Instance& instance = *m_UpdateOrder[index];
			if (IsListed(instance))
				place(instance.EntityHandle);
		}

		// Destroyed instances stay listed (the dispatch skips them) until they could make up an eighth of the order:
		// dropping them takes a pass over the whole order, so a few destructions per frame cost nothing here.
		const bool compact = m_RemovalsSinceCompaction > m_PlacedCount / 8;
		if (placing.empty() && !compact && m_PlacedCount == m_UpdateOrder.size())
		{
			// Only entities without scripts were created, destroyed or moved, or a few instances were destroyed.
			m_OrderInstanceSetVersion = m_InstanceSetVersion;
			m_OrderHierarchyVersion = hierarchyVersion;
			return;
		}

		// Placing an entity takes a few comparisons of hierarchy positions (sorting the placed entities, then a binary search
		// among the listed ones), each costing about as much as a step of the walk over the scene's whole hierarchy: many
		// placements in a small scene take the walk instead.
		const double placements = static_cast<double>(placing.size());
		const double comparisons = placements * (std::log2(placements + 1.0) + std::log2(static_cast<double>(m_PlacedCount) + 1.0));
		if (comparisons > static_cast<double>(m_Scene.GetEntityCount()))
		{
			BuildUpdateOrderFromScene();
			return;
		}

		m_UpdateOrderRebuildCount++;
		std::sort(placing.begin(), placing.end(), [this](entt::entity a, entt::entity b)
		{
			return m_Scene.CompareHierarchyOrder(Entity(a, &m_Scene), Entity(b, &m_Scene)) < 0;
		});
		// Each placed entity's instances form a group in entry order. Placed instances among them (their entity moved, or got
		// another script) must leave their old places, which takes the pass over the whole order too.
		std::vector<std::vector<Ref<Instance>>> groups(placing.size());
		bool replacing = false;
		for (size_t index = 0; index < placing.size(); index++)
		{
			const UUID entityID = registry.get<IDComponent>(placing[index]).ID;
			RemoveDestroyedInstances(entityID);
			auto it = m_Instances.find(entityID);
			if (it == m_Instances.end())
				continue;
			for (const Ref<Instance>& instance : it->second)
			{
				replacing = replacing || instance->Placed;
				instance->EntityHandle = placing[index];
				instance->Placing = true;
				groups[index].push_back(instance);
			}
		}

		if (compact || replacing)
		{
			// The placed instances that stay keep their order, compacted in place (the unplaced ones are all in groups, or
			// gone). Instances of destroyed entities were destroyed with them; the handle check keeps an instance whose
			// entity went without notice out of the comparisons.
			size_t kept = 0;
			for (size_t index = 0; index < m_PlacedCount; index++)
			{
				Ref<Instance>& instance = m_UpdateOrder[index];
				if (instance->Placing || IsDestroyed(instance) || !registry.valid(instance->EntityHandle))
					continue;
				if (kept != index)
					m_UpdateOrder[kept] = std::move(instance);
				kept++;
			}
			m_RemovalsSinceCompaction = 0;
			for (const std::vector<Ref<Instance>>& group : groups)
			{
				for (const Ref<Instance>& instance : group)
				{
					instance->Placing = false;
					instance->Placed = true;
				}
			}
			MergeIntoOrder(m_UpdateOrder, kept, placing, groups);
			RebuildDispatchLists();
		}
		else
		{
			// Only new instances: each list drops the tail they were appended to and takes them in at their places, without
			// looking at the other instances.
			const auto dropTail = [](std::vector<Instance*>& list)
			{
				while (!list.empty() && !list.back()->Placed)
					list.pop_back();
			};
			dropTail(m_UpdateDispatch);
			dropTail(m_FixedUpdateDispatch);
			dropTail(m_LateUpdateDispatch);
			for (const ScriptCallback callback : { ScriptCallback::OnUpdate, ScriptCallback::OnFixedUpdate, ScriptCallback::OnLateUpdate })
			{
				std::vector<std::vector<Instance*>> dispatchGroups(placing.size());
				for (size_t index = 0; index < placing.size(); index++)
				{
					for (const Ref<Instance>& instance : groups[index])
					{
						if (instance->Class && instance->Class->Implements(callback))
							dispatchGroups[index].push_back(instance.get());
					}
				}
				std::vector<Instance*>& list = GetDispatchList(callback);
				MergeIntoOrder(list, list.size(), placing, dispatchGroups);
			}
			for (const std::vector<Ref<Instance>>& group : groups)
			{
				for (const Ref<Instance>& instance : group)
				{
					instance->Placing = false;
					instance->Placed = true;
				}
			}
			MergeIntoOrder(m_UpdateOrder, m_PlacedCount, placing, groups);
		}
		m_PlacedCount = m_UpdateOrder.size();
		m_OrderInstanceSetVersion = m_InstanceSetVersion;
		m_OrderHierarchyVersion = hierarchyVersion;
	}

	void ScriptSystem::BuildUpdateOrderFromScene()
	{
		m_UpdateOrderRebuildCount++;
		m_FullUpdateOrderBuildCount++;
		m_UpdateOrder.clear();
		for (auto it = m_Instances.begin(); it != m_Instances.end();)
		{
			std::vector<Ref<Instance>>& instances = it->second;
			instances.erase(std::remove_if(instances.begin(), instances.end(), &IsDestroyed), instances.end());
			it = instances.empty() ? m_Instances.erase(it) : std::next(it);
		}

		if (!m_Instances.empty())
		{
			for (const Entity entity : m_Scene.GetEntitiesInHierarchyOrder())
			{
				auto it = m_Instances.find(entity.GetUUID());
				if (it == m_Instances.end())
					continue;
				for (const Ref<Instance>& instance : it->second)
				{
					instance->EntityHandle = entity.GetHandle();
					instance->Placed = true;
					m_UpdateOrder.push_back(instance);
				}
			}
		}
		m_PlacedCount = m_UpdateOrder.size();
		m_RemovalsSinceCompaction = 0;
		m_OrderNeedsFullBuild = false;
		RebuildDispatchLists();
		m_OrderInstanceSetVersion = m_InstanceSetVersion;
		m_OrderHierarchyVersion = m_Scene.GetHierarchyVersion();
	}

	bool ScriptSystem::IsListed(const Instance& instance) const
	{
		if (instance.Removed && !instance.Handle)
			return false;
		const entt::registry& registry = m_Scene.GetRegistry();
		if (!registry.valid(instance.EntityHandle))
			return false;
		const IDComponent* id = registry.try_get<IDComponent>(instance.EntityHandle);
		return id && id->ID == instance.Entity;
	}

	void ScriptSystem::ClearUpdateOrder()
	{
		ST_CORE_ASSERT(!m_Dispatching, "The script update order changed while callbacks were dispatched from it");
		m_UpdateOrder.clear();
		m_PlacedCount = 0;
		m_UpdateDispatch.clear();
		m_FixedUpdateDispatch.clear();
		m_LateUpdateDispatch.clear();
		m_RemovalsSinceCompaction = 0;
		// Instances that stay (a module reload recreates them in place, without appending them) are found again by walking
		// the scene.
		m_OrderNeedsFullBuild = !m_Instances.empty();
		m_InstanceSetVersion++;
	}

	void ScriptSystem::AppendToUpdateOrder(const Ref<Instance>& instance)
	{
		m_UpdateOrder.push_back(instance);
		AddToDispatchLists(*instance);
	}

	void ScriptSystem::AddToDispatchLists(Instance& instance)
	{
		if (!instance.Class)
			return;
		if (instance.Class->Implements(ScriptCallback::OnUpdate))
			m_UpdateDispatch.push_back(&instance);
		if (instance.Class->Implements(ScriptCallback::OnFixedUpdate))
			m_FixedUpdateDispatch.push_back(&instance);
		if (instance.Class->Implements(ScriptCallback::OnLateUpdate))
			m_LateUpdateDispatch.push_back(&instance);
	}

	void ScriptSystem::RebuildDispatchLists()
	{
		m_UpdateDispatch.clear();
		m_FixedUpdateDispatch.clear();
		m_LateUpdateDispatch.clear();
		for (const Ref<Instance>& instance : m_UpdateOrder)
			AddToDispatchLists(*instance);
	}

	std::vector<ScriptSystem::Instance*>& ScriptSystem::GetDispatchList(ScriptCallback callback)
	{
		switch (callback)
		{
			case ScriptCallback::OnFixedUpdate: return m_FixedUpdateDispatch;
			case ScriptCallback::OnLateUpdate: return m_LateUpdateDispatch;
			default:
				ST_CORE_ASSERT(callback == ScriptCallback::OnUpdate, "Only update callbacks are dispatched from lists");
				return m_UpdateDispatch;
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Module reloads
	////////////////////////////////////////////////////////////////////////////////

	void ScriptSystem::BeginModuleReload()
	{
		if (!m_Running)
			return;

		// Script code run by the destructors must not create instances in the module that is going away.
		m_CreationBlocked = true;
		// Scripts that were removed but not destroyed yet end in the old module (with OnDestroy); they are not carried over.
		DestroyRemovedInstances(CollectInstances());
		m_ReloadOrder = CollectInstances();
		ClearUpdateOrder();
		m_PendingStart.clear();
		// The instances are made anew from their fields only, so no script would know of a grab held across the reload.
		ReleaseGrabs();

		for (const Ref<Instance>& instance : m_ReloadOrder)
		{
			instance->ReloadFields.clear();
			instance->Restore = false;

			// Removed by script code that ran during this loop (a destructor): it ends here as well.
			if (instance->Removed)
			{
				DestroyInstance(*instance, m_Scene.GetEntityByUUID(instance->Entity).IsValid());
				instance->Class = nullptr;
				continue;
			}

			// Without a usable module (it crashed) instances cannot be saved: they are abandoned and start over.
			ScriptModule* module = GetUsableModule();
			if (module && instance->Handle)
			{
				std::vector<ScriptFieldValue> snapshot;
				for (uint32_t index = 0; index < instance->Class->Fields.size(); index++)
				{
					const ScriptFieldInfo& field = instance->Class->Fields[index];
					PropertyValue value;
					if (module->GetField(MakeCallSite(*instance, "GetField"), instance->Handle, index, value) == ScriptCallResult::Ok)
						snapshot.push_back(ScriptFieldValue { field.Name, field.Type, std::move(value) });
					if (module->IsFaulted())
						break;
				}

				// Deleted without OnDestroy: the script continues in the new module.
				if (!module->IsFaulted() && module->DestroyInstance(MakeCallSite(*instance, "Destroy"), instance->Handle) != ScriptCallResult::Faulted)
				{
					instance->ReloadFields = std::move(snapshot);
					instance->Restore = true;
				}
			}
			instance->Handle = nullptr;
			instance->Class = nullptr;
			UpdateContactWatch(*instance);
		}
		m_PendingReloads.clear();
	}

	void ScriptSystem::EndModuleReload()
	{
		if (!m_Running)
			return;

		ScriptModule* module = GetUsableModule();
		const std::vector<Ref<Instance>> instances = std::move(m_ReloadOrder);
		m_ReloadOrder.clear();
		for (const Ref<Instance>& instance : instances)
		{
			if (instance->Removed)
				continue;

			const Entity entity = m_Scene.GetEntityByUUID(instance->Entity);
			const ScriptClassInfo* info = module ? module->FindClass(instance->ClassName) : nullptr;
			if (!entity || !info)
			{
				if (entity && module)
					ReportProblem("Hot reload", fmt::format("script '{}' no longer exists; it was removed from entity {}", instance->ClassName, DescribeEntity(m_Scene, instance->Entity)));
				instance->Removed = true;
				continue;
			}

			// The script may have been removed from the entity while the module was being replaced.
			const ScriptComponent* component = entity.TryGetComponent<ScriptComponent>();
			const ScriptEntry* entry = component ? component->FindScript(instance->ClassName) : nullptr;
			if (!entry)
			{
				instance->Removed = true;
				continue;
			}

			instance->Class = info;
			instance->Disabled = false;
			// The entry is copied: construction runs script code, which may change the component.
			const ScriptEntry entryCopy = *entry;
			if (!ConstructInstance(*instance, &entryCopy))
			{
				instance->Removed = true;
				if (!GetUsableModule())
					break;
				continue;
			}

			// The running values win over the stored overrides; fields that were removed or changed type keep their defaults.
			if (instance->Restore)
				ApplyFieldOverrides(*instance, instance->ReloadFields, false);
			instance->ReloadFields.clear();

			if (instance->Restore && instance->Created)
				m_PendingReloads.push_back(instance);
			else
			{
				// Never started, or its state was lost with a crashed module: it starts over (and knows of no contacts).
				instance->Created = false;
				instance->Contacts.clear();
				m_PendingStart.push_back(instance);
			}
			instance->Restore = false;
		}

		for (const Ref<Instance>& instance : instances)
		{
			if (instance->Removed)
				RemoveDestroyedInstances(instance->Entity);
		}
		// The instances now belong to the new module's classes, which may implement other callbacks.
		m_InstanceSetVersion++;
		RebuildUpdateOrder();
		m_CreationBlocked = false;
		// Scripts whose class was missing before may exist now, and scripts added meanwhile are still to be created.
		m_ReconcileAll = true;
	}

	void ScriptSystem::OnModuleLoaded()
	{
		if (m_Running)
			m_ReconcileAll = true;
	}

	void ScriptSystem::OnModuleUnloading()
	{
		if (!m_Running)
			return;
		m_CreationBlocked = true;
		DestroyAllInstances(true);
		// The instances that held the scripts' grabs are gone.
		ReleaseGrabs();
		m_CreationBlocked = false;
		m_ReconcileAll = true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Inspection
	////////////////////////////////////////////////////////////////////////////////

	size_t ScriptSystem::GetInstanceCount() const
	{
		size_t count = 0;
		for (const auto& [entityID, instances] : m_Instances)
		{
			for (const Ref<Instance>& instance : instances)
			{
				if (!instance->Removed && instance->Handle)
					count++;
			}
		}
		return count;
	}

	bool ScriptSystem::HasInstance(Entity entity, std::string_view className) const
	{
		if (!entity.IsValid())
			return false;
		const Ref<Instance> instance = FindInstance(entity.GetUUID(), className);
		return instance && instance->Handle;
	}

	std::optional<PropertyValue> ScriptSystem::GetFieldValue(Entity entity, std::string_view className, std::string_view fieldName) const
	{
		ScriptModule* module = GetUsableModule();
		const Ref<Instance> instance = entity.IsValid() ? FindInstance(entity.GetUUID(), className) : nullptr;
		if (!module || !instance || !instance->Handle)
			return std::nullopt;

		const uint32_t index = instance->Class->FindFieldIndex(fieldName);
		if (index == UINT32_MAX)
			return std::nullopt;

		PropertyValue value;
		if (module->GetField(MakeCallSite(*instance, "GetField"), instance->Handle, index, value) != ScriptCallResult::Ok)
			return std::nullopt;
		return value;
	}

	bool ScriptSystem::SetFieldValue(Entity entity, std::string_view className, std::string_view fieldName, const PropertyValue& value)
	{
		ScriptModule* module = GetUsableModule();
		const Ref<Instance> instance = entity.IsValid() ? FindInstance(entity.GetUUID(), className) : nullptr;
		if (!module || !instance || !instance->Handle)
			return false;

		const uint32_t index = instance->Class->FindFieldIndex(fieldName);
		if (index == UINT32_MAX || value.index() != GetPropertyValueIndex(instance->Class->Fields[index].Type))
			return false;
		return module->SetField(MakeCallSite(*instance, "SetField"), instance->Handle, index, value) == ScriptCallResult::Ok;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Script host API support
	////////////////////////////////////////////////////////////////////////////////

	void* ScriptSystem::GetInstanceHandle(Entity entity, std::string_view className) const
	{
		if (!entity.IsValid())
			return nullptr;
		const Ref<Instance> instance = FindInstance(entity.GetUUID(), className);
		return instance && !instance->Disabled ? instance->Handle : nullptr;
	}

	bool ScriptSystem::AddScript(Entity entity, std::string_view className, std::string* outError)
	{
		auto fail = [&](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		if (!entity.IsValid() || entity.GetScene() != &m_Scene)
			return fail("Invalid entity");
		if (!m_Running || m_CreationBlocked)
			return fail("Scripts can only be added while the scene is playing");
		ScriptModule* module = GetUsableModule();
		if (!module)
			return fail("No usable script module is loaded");
		if (!module->FindClass(className))
			return fail(fmt::format("The script module has no script '{}'", className));

		ScriptComponent& component = entity.HasComponent<ScriptComponent>() ? entity.GetComponent<ScriptComponent>() : entity.AddComponent<ScriptComponent>();
		if (!component.FindScript(className))
		{
			ScriptEntry& entry = component.Scripts.emplace_back();
			entry.ClassName = std::string(className);
			entity.MarkModified<ScriptComponent>();
		}

		CreatePendingInstances();
		if (!HasInstance(entity, className))
			return fail(fmt::format("Script '{}' could not be created", className));
		return true;
	}

	bool ScriptSystem::RemoveScript(Entity entity, std::string_view className)
	{
		ScriptComponent* component = entity.TryGetComponent<ScriptComponent>();
		if (!component)
			return false;

		auto it = std::find_if(component->Scripts.begin(), component->Scripts.end(), [&](const ScriptEntry& entry) { return entry.ClassName == className; });
		if (it == component->Scripts.end())
			return false;

		component->Scripts.erase(it);
		entity.MarkModified<ScriptComponent>();
		// No more callbacks from now on; OnDestroy and the deletion follow at the next sync point.
		if (const Ref<Instance> instance = FindInstance(entity.GetUUID(), className))
			instance->Removed = true;
		return true;
	}

	void ScriptSystem::DestroyEntity(Entity entity)
	{
		if (!entity.IsValid())
			return;

		// While the scene updates it defers destruction itself. Otherwise (script code run during a module reload) this
		// waits for the next sync point, so script code is never destroyed while it runs.
		if (m_Scene.IsUpdating())
			m_Scene.DestroyEntity(entity);
		else
			m_DeferredDestroys.push_back(entity.GetUUID());
	}

	void ScriptSystem::CreatePendingInstances()
	{
		if (m_Running && !m_CreationBlocked)
			ReconcileDirtyEntities(false);
	}

	bool ScriptSystem::RequestAsset(AssetManagerBase& manager, AssetHandle asset)
	{
		auto it = m_AssetPins.find(asset);
		if (it != m_AssetPins.end())
		{
			// Requested before: the scene holds it already. It may have been unloaded on purpose meanwhile; load it again.
			manager.RequestLoad(asset, AssetPriority::Normal);
			return true;
		}
		// Scripts request assets ahead of their use (e.g. in OnCreate): not more urgent than what is on screen.
		AssetPin pin = manager.Pin(asset, AssetPriority::Normal);
		if (!pin.IsValid())
			return false;
		m_AssetPins.emplace(asset, std::move(pin));
		return true;
	}

	bool ScriptSystem::ReleaseAsset(AssetHandle asset)
	{
		const bool pinned = m_AssetPins.erase(asset) > 0;
		const bool grouped = m_AssetGroups.erase(asset) > 0;
		return pinned || grouped;
	}

	float ScriptSystem::GetAssetLoadProgress(AssetManagerBase& manager, AssetHandle asset)
	{
		auto it = m_AssetGroups.find(asset);
		if (it == m_AssetGroups.end())
		{
			AssetGroupRequest group = manager.RequestLoadWithDependencies(asset, AssetPriority::Normal);
			if (!group.IsValid())
				return -1.0f;
			it = m_AssetGroups.emplace(asset, std::move(group)).first;
		}
		return it->second.Progress();
	}

	void ScriptSystem::ReportProblem(std::string_view function, const std::string& message)
	{
		std::string text;
		const ScriptCallSite* site = ScriptModule::GetCurrentCall();
		if (site && site->Class)
			text = fmt::format("{} (called by script '{}' on entity {}): {}", function, site->Class->Name, DescribeEntity(m_Scene, site->Entity), message);
		else
			text = fmt::format("{}: {}", function, message);

		if (m_ReportedProblems.size() >= c_MaxReportedProblems)
			return;
		if (!m_ReportedProblems.insert(text).second)
			return;

		Log::GetScriptLogger()->warn("{}", text);
		if (m_ReportedProblems.size() == c_MaxReportedProblems)
			Log::GetScriptLogger()->warn("Scene '{}': further script problems are not reported", m_Scene.GetName());
	}

}
