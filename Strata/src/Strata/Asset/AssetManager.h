#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Asset/AssetManagerExtension.h"
#include "Strata/Asset/AssetResidency.h"
#include "Strata/Asset/AssetStreamingQueue.h"
#include "Strata/Asset/AssetUploadContext.h"
#include "Strata/Math/AABB.h"

#include <array>
#include <atomic>
#include <chrono>
#include <compare>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	struct AssetManagerStats
	{
		uint32_t RegisteredAssets = 0;
		uint32_t LoadedAssets = 0;
		uint32_t LoadingAssets = 0;    // Queued or in flight
		uint32_t FailedAssets = 0;
		uint64_t LoadedMemory = 0;     // Resident bytes of every pool (Resident.GetTotal())
		uint64_t TotalLoadsCompleted = 0;
		uint64_t GetAssetCalls = 0;    // GetAsset calls since the manager was created (what callers look up, per frame by difference)

		uint64_t Frame = 0;            // The manager's frame counter (advanced by Update)
		// Per pool: memory of the asset objects the manager holds, memory assets included and built-in assets (BuiltinAssets:
		// the engine's, the same few for every project and never evicted) left out, so budgets bound the project's content.
		AssetMemoryUsage Resident;
		AssetResidencyBudgets Budgets;
		uint32_t PinnedAssets = 0;     // Assets with at least one pin

		// The streaming queue (see AssetStreamingQueue).
		std::array<uint32_t, 3> QueuedLoads = {}; // Waiting to be dispatched, per priority (High, Normal, Low)
		uint32_t InFlightLoads = 0;
		uint32_t OutstandingReads = 0;
		uint64_t InFlightBytes = 0;
		uint64_t InFlightBytesHighWater = 0; // Since the manager was created

		// Finalization: GPU bytes uploaded and main-thread time, in the last frame (since the previous Update) and at most
		// in one frame of the last c_StatsWindowFrames frames.
		uint64_t UploadedBytesLastFrame = 0;
		uint64_t UploadedBytesWindowMax = 0;
		float FinalizeMsLastFrame = 0.0f;
		float FinalizeMsWindowMax = 0.0f;
		// Of the finalization time, what the upload steps took (writing staging memory, recording copies; see
		// AssetResidencyBudgets::UploadMsPerFrame).
		float UploadMsLastFrame = 0.0f;
		float UploadMsWindowMax = 0.0f;

		uint64_t Evictions = 0;       // Assets evicted for budgets or trims since the manager was created
		// Resident assets that eviction (for budgets or trims) looked at since the manager was created: the cost of keeping
		// the budgets. Eviction for a pool looks only at assets holding memory of that pool.
		uint64_t EvictionChecks = 0;
		uint64_t Cancellations = 0;   // Loads abandoned before they finished (CancelLoad, or unloaded while loading)
		uint64_t StagingReleases = 0; // Times the upload context returned the staging memory that went idle after uploads stopped

		// Loads of dependencies started when the read of an asset that depends on them completed (see GetDependencies), and
		// those dropped on arrival because what they hold no longer fitted in the budgets.
		uint64_t DependencyPrefetches = 0;
		uint64_t DependencyPrefetchesDropped = 0;

		// Loads that read only a prefix of the asset's stored form (see AssetPrefixFunction) since the manager was created,
		// and reads of byte ranges (RequestRange) queued or in flight now and completed in all.
		uint64_t PartialLoads = 0;
		uint32_t RangeReads = 0;
		uint64_t RangeReadsCompleted = 0;
		// What its extensions keeping assets partly resident did (the renderer's texture streamer).
		AssetDetailStats Detail;
	};

	// The residency of one asset (AssetManagerBase::GetResidencyInfo).
	struct AssetResidencyInfo
	{
		AssetHandle Handle = UUID::Null();
		AssetType Type = AssetType::None;
		std::string Path;
		std::string Name;
		AssetState State = AssetState::Unloaded;
		AssetMemoryUsage Usage;          // Of the object the manager holds
		uint64_t LastRequestedFrame = 0; // The manager's frame of the latest request (GetAsset, RequestLoad, Pin)
		uint32_t PinCount = 0;
		bool IsMemoryAsset = false;
		// A built-in asset (BuiltinAssets): listed with its usage, which the manager's figures and budgets leave out
		// (AssetManagerBase::ChargesResidency), so AssetManagerStats::Resident is the sum of the other assets' usage.
		bool IsBuiltin = false;
		std::optional<AssetDetailLevels> Detail; // For assets kept partly resident (textures streaming their mip levels)
	};

	// Versions of an asset's source (AssetManagerBase::GetSourceRevisions), so that data derived from an asset can be kept
	// while the asset is not loaded (evicted) and recognized as stale once its source changed (reimported meanwhile).
	struct AssetSourceRevisions
	{
		// Changes when the asset is registered, with every ReloadAsset (a reimport, a changed file) whether or not it is
		// loaded, and when a memory asset is added again; never with loads, unloads or evictions. Unique in the process:
		// no other asset, and no other manager, has the same revision. 0 for unknown assets.
		uint64_t Current = 0;
		// The revision the loaded object was read from (the previous version's while a reload is under way, so it may be
		// older than Current); 0 while no object is loaded.
		uint64_t Loaded = 0;
	};

	// The residency of one asset without its names (AssetManagerBase::GetResidencySamples).
	struct AssetResidencySample
	{
		AssetHandle Handle = UUID::Null();
		AssetType Type = AssetType::None;
		AssetState State = AssetState::Unloaded;
		AssetMemoryUsage Usage;
		uint64_t LastRequestedFrame = 0;
		uint32_t PinCount = 0;
		bool IsMemoryAsset = false;
		std::optional<AssetDetailLevels> Detail; // For assets kept partly resident (AssetResidencyInfo::Detail)
	};

	// The stored bytes a loader decodes. Loaders read them as a span (it converts to one, so loaders may take a span);
	// a loader whose asset keeps the bytes, or most of them, takes them over with TakeBytes instead of copying them,
	// which spares a second copy of large assets while they load.
	class AssetLoadData
	{
	public:
		// Bytes the loader may take over (TakeBytes moves them out of `bytes`). `storedSize` is the size of the asset's whole
		// stored form when the bytes are only a prefix of it (a partial load, see AssetPrefixFunction); 0: all of it.
		explicit AssetLoadData(std::vector<uint8_t>& bytes, uint64_t storedSize = 0)
			: m_Bytes(bytes), m_Owner(&bytes), m_ReadSize(bytes.size()), m_StoredSize(std::max<uint64_t>(storedSize, bytes.size()))
		{
		}

		// Bytes the loader may only read (TakeBytes copies them), e.g. to validate a document.
		explicit AssetLoadData(std::span<const uint8_t> bytes)
			: m_Bytes(bytes), m_ReadSize(bytes.size()), m_StoredSize(bytes.size())
		{
		}

		std::span<const uint8_t> GetBytes() const { return m_Bytes; }
		operator std::span<const uint8_t>() const { return m_Bytes; }

		// The size of the asset's whole stored form, and whether the load read only a prefix of it (the bytes, until they are
		// taken): the loader makes an asset of what the prefix holds, which reads the rest by range later.
		uint64_t GetStoredSize() const { return m_StoredSize; }
		bool IsPartial() const { return m_StoredSize > m_ReadSize; }

		// Whether the load was given up meanwhile: cancelled (AssetManagerBase::CancelLoad, a SceneLoadRequest cancelled or
		// replaced), superseded by a newer load, or its manager shuts down. Loaders of large documents ask between pieces of
		// their work (SceneReadOptions::IsCancelled) and give up, returning no asset: nobody takes what they would make. Any
		// thread; costs a lock of the manager, so ask every few hundred entities rather than every one.
		bool IsCancelled() const { return m_IsCancelled && m_IsCancelled(); }
		// What IsCancelled asks (the manager sets it for every load; without it a load is never cancelled).
		void SetCancelCheck(std::function<bool()> check) { m_IsCancelled = std::move(check); }

		// The bytes as a vector of the caller's own: moved out when they were handed over (GetBytes is empty afterwards),
		// copied otherwise.
		std::vector<uint8_t> TakeBytes()
		{
			if (!m_Owner)
				return std::vector<uint8_t>(m_Bytes.begin(), m_Bytes.end());
			std::vector<uint8_t> bytes = std::move(*m_Owner);
			m_Owner->clear();
			m_Owner = nullptr;
			m_Bytes = {};
			return bytes;
		}
	private:
		std::span<const uint8_t> m_Bytes;
		std::vector<uint8_t>* m_Owner = nullptr;
		uint64_t m_ReadSize = 0;
		uint64_t m_StoredSize = 0;
		std::function<bool()> m_IsCancelled;
	};

	// The first bytes of an asset's stored form a partial load reads to find out how much it needs (AssetPrefixFunction):
	// the whole header of a cooked texture fits, and the mip tail of most.
	constexpr uint64_t c_AssetPrefixHeadBytes = 64ull << 10;

	// Given the first bytes of an asset's stored form (`head`: c_AssetPrefixHeadBytes, or all of a smaller asset) and its
	// whole size, the size of the prefix a first, partial load reads: the part the loader makes a usable asset of (a cooked
	// texture's header and mip tail), which then reads the rest by range when it is needed (AssetManagerBase::RequestRange,
	// e.g. the renderer's texture streamer). nullopt (or the whole size) loads all of it: stored forms the function does not
	// split. Runs on I/O threads; must not touch engine state.
	using AssetPrefixFunction = std::function<std::optional<uint64_t>(std::span<const uint8_t> head, uint64_t storedSize)>;

	// Converts an asset's stored bytes (cooked or source, depending on the type) into an Asset object. Runs on
	// worker threads and must not touch engine state.
	using AssetLoadFunction = std::function<Ref<Asset>(const AssetMetadata& metadata, AssetLoadData& data, std::string* outError)>;

	// Loaders for every asset type, registered by the module that owns the type (Engine::RegisterBuiltinModules opens the
	// registry and registers the engine's modules). Registering a type again replaces its loader (at startup only, before
	// any asset loads). Using the registry before BeginRegistration fails ST_CORE_VERIFY.
	class AssetLoaderRegistry
	{
	public:
		static void BeginRegistration();
		static void Register(AssetType type, AssetLoadFunction loader);
		static const AssetLoadFunction* Find(AssetType type);
		// Lets loads of the type read only a prefix of the stored form (see AssetPrefixFunction and
		// AssetManagerBase::SetPartialLoads); its loader then gets partial data (AssetLoadData::IsPartial).
		static void RegisterPrefix(AssetType type, AssetPrefixFunction prefix);
		static const AssetPrefixFunction* FindPrefix(AssetType type);
	};

	// What polling a range read reports (AssetManagerBase::PollRange).
	enum class AssetRangeStatus : uint8_t
	{
		Pending = 0, // Queued or reading
		Complete,    // The bytes were handed over (the read is done with)
		Failed,      // Could not be read, or the asset changed or went away meanwhile (the read is done with)
		Unknown      // No such read (never requested, or done with already)
	};

	// How far a dependency closure reaches (AssetManagerBase::GetDependencyClosure).
	enum class AssetClosureScope : uint8_t
	{
		// Everything the asset references, transitively: what a game that uses it must ship (pack planning).
		All = 0,
		// What using the asset needs loaded: scene assets other than the asset itself are left out, with what only they
		// reference. A scene that names another (a script field holding the next level, or a sub-scene streamed in later)
		// does not load it: scenes load as levels of their own (SceneLoader), never along with what names them.
		Load
	};

	// The load of an asset together with everything it depends on (AssetManagerBase::RequestLoadWithDependencies), or of
	// a group of assets the caller chose (RequestLoadGroup): a loading screen's or a prefetch's handle on a group of loads.
	// It pins every member while it lives, so nothing of the group is evicted, until it is destroyed or cancelled. Movable,
	// not copyable; a request that outlives its manager reports what it saw last. Thread-safe like the manager (one
	// request is used by one thread at a time).
	class AssetGroupRequest
	{
	public:
		AssetGroupRequest() = default;
		AssetGroupRequest(AssetGroupRequest&&) noexcept = default;
		AssetGroupRequest& operator=(AssetGroupRequest&&) noexcept = default;
		AssetGroupRequest(const AssetGroupRequest&) = delete;
		AssetGroupRequest& operator=(const AssetGroupRequest&) = delete;

		// Whether the request names any asset (false for unknown assets and default-constructed requests).
		bool IsValid() const { return !m_Assets.empty(); }
		AssetHandle GetRoot() const { return m_Assets.empty() ? UUID::Null() : m_Assets.front(); }
		// The members: the root, then its dependencies breadth first.
		const std::vector<AssetHandle>& GetAssets() const { return m_Assets; }

		// The share of the members' stored bytes that finished loading (Ready or Failed), in [0, 1]. Never decreases: a
		// member that finished stays counted (also while a hot reload replaces it). A member the manager no longer has
		// (unregistered: deleted, or its source removed) counts as failed. 1 for an invalid request. A member loaded partly
		// (a texture whose first load holds its mip tail, see SetPartialLoads) counts whole once it is Ready: its finer
		// levels stream later, as views need them.
		float Progress() const;
		// Every member finished loading (Ready or Failed).
		bool IsComplete() const;
		// A member failed to load (or is no longer registered).
		bool HasFailed() const;
		// Releases the pins and abandons the loads of the members that have not finished (AssetManagerBase::CancelLoad):
		// queued reads never start. Members someone else pins keep loading, and so do members requested again later.
		void Cancel();
	private:
		friend class AssetManagerBase;

		// Records the members that finished since the last call.
		void Refresh() const;
	private:
		std::weak_ptr<AssetManagerBase> m_Manager;
		std::vector<AssetHandle> m_Assets;
		std::vector<uint64_t> m_Weights; // Per member: its stored size (at least 1)
		std::vector<AssetPin> m_Pins;
		uint64_t m_TotalWeight = 0;
		mutable std::vector<bool> m_Finished;
		mutable uint64_t m_FinishedWeight = 0;
		mutable size_t m_FinishedCount = 0;
		mutable bool m_Failed = false;
	};

	// Asset registry plus asynchronous loading and residency. Subclasses provide where the bytes come from (the editor
	// reads and imports project files, the runtime reads asset packs).
	//
	// Loading pipeline: RequestLoad queues the load in the streaming queue (AssetStreamingQueue), which dispatches reads
	// to the I/O pool in priority order while the bytes in flight and the outstanding reads stay within limits; decoding
	// runs on the worker pool, and Update() (main thread, once per frame) finalizes loaded assets - creating GPU resources
	// within a per-frame upload and time budget - and publishes them. GetAsset never blocks: it returns null until the
	// asset is Ready and requests the load.
	//
	// Residency: every resident asset is accounted per memory pool (Asset::GetMemoryUsage). After finalizing, Update
	// evicts the least recently requested assets of the pools over budget (see AssetResidencyBudgets); an evicted asset is
	// Unloaded again and loads on its next request. Requests (GetAsset, RequestLoad, Pin) mark an asset as used in the
	// current frame, so code that draws or uses assets every frame keeps them. Hold handles across frames, not Refs: an
	// object referenced outside the manager is never evicted (dropping it would free nothing), so held Refs defeat the
	// budgets. Pin what gameplay must keep (AssetPin).
	//
	// Managers must be owned by a Ref (pins refer to them weakly). All functions are thread-safe unless noted;
	// finalization only happens on the main thread.
	class AssetManagerBase : public std::enable_shared_from_this<AssetManagerBase>
	{
	public:
		// Registers the built-in assets (see BuiltinAssets) and takes the default budgets (GetDefaultResidencyBudgets).
		// Must be constructed on the main thread.
		AssetManagerBase();
		virtual ~AssetManagerBase();

		AssetManagerBase(const AssetManagerBase&) = delete;
		AssetManagerBase& operator=(const AssetManagerBase&) = delete;

		bool IsHandleValid(AssetHandle handle) const;
		std::optional<AssetMetadata> GetMetadata(AssetHandle handle) const;
		AssetType GetAssetType(AssetHandle handle) const;
		std::vector<AssetMetadata> GetAllMetadata(AssetType filter = AssetType::None) const;
		// Whether any asset of the type is registered, at the same cost with any number of assets (for code that asks every frame).
		bool HasAssetOfType(AssetType type) const;
		AssetHandle FindAssetByPath(std::string_view path) const; // Relative path; null when not found

		// Returns the loaded asset, or null while it has never finished loading (requesting the load if needed, or raising
		// the queued request to this priority). During a hot reload the previous version is returned until the new one is
		// ready.
		Ref<Asset> GetAsset(AssetHandle handle, AssetPriority priority = AssetPriority::Normal);
		// What GetAsset does for each of `handles` (distinct) when every one is ready and its loaded object is still the one
		// in `expected` (compared by ownership, so a new object at a freed one's address is another object), under one lock
		// of the manager instead of one per handle: each counts as used in this frame (residency's recency order and
		// GetAssetCalls). For callers that ask for the same loaded assets frame after frame (a renderer's still frames,
		// AssetResolveCache::Replay). Returns false, changing nothing, when one is not ready, was replaced, or waits for a
		// request (dependencies deferred while it was only prefetched): the caller then asks for them one by one.
		bool TouchLoadedAssets(std::span<const AssetHandle> handles, std::span<const std::weak_ptr<Asset>> expected);
		// Counts each of `handles` that is loaded as used in this frame (residency's recency order), under one lock of the
		// manager: for a caller that found them loaded before (GetAsset) and goes on using them without looking at them again.
		// Null handles and assets that are not loaded are passed over: that one went is a content change (GetContentChanges).
		void KeepLoadedAssets(std::span<const AssetHandle> handles);
		// The loaded object (the previous version during a reload), or null, without requesting anything: no load starts and
		// the asset does not count as used (residency's recency order and GetAssetCalls stay as they are). For tools that
		// observe streaming without changing it, such as the editor's debug views; code that draws or plays an asset requests
		// it (GetAsset). Do not keep the result across frames.
		Ref<Asset> PeekLoadedAsset(AssetHandle handle) const;
		// Loads synchronously. Main thread only (finalization runs here); meant for tools, tests and loading screens,
		// not for per-frame game code. Returns null if the asset fails to load. Must not be called from
		// Asset::FinalizeOnMainThread.
		Ref<Asset> LoadAssetSync(AssetHandle handle);
		// GetAsset, PeekLoadedAsset and LoadAssetSync of an asset of type T: null for an invalid handle, an asset that is not
		// loaded, and an asset of another type. The static helpers of AssetManager forward to these.
		template<typename T>
		Ref<T> GetAsset(AssetHandle handle, AssetPriority priority = AssetPriority::Normal)
		{
			return handle.IsValid() ? CastAsset<T>(GetAsset(handle, priority)) : nullptr;
		}
		template<typename T>
		Ref<T> PeekLoadedAsset(AssetHandle handle) const
		{
			return handle.IsValid() ? CastAsset<T>(PeekLoadedAsset(handle)) : nullptr;
		}
		template<typename T>
		Ref<T> LoadAssetSync(AssetHandle handle)
		{
			return handle.IsValid() ? CastAsset<T>(LoadAssetSync(handle)) : nullptr;
		}
		AssetState GetAssetState(AssetHandle handle) const;
		std::string GetAssetError(AssetHandle handle) const;
		// Starts loading an unloaded asset, or raises the queued load of a loading one (a higher priority, or the same
		// priority with a higher score: within a priority, higher scores load first). Never lowers a request.
		void RequestLoad(AssetHandle handle, AssetPriority priority = AssetPriority::Normal, float score = 0.0f);
		// Abandons a load that has not finished: a queued request is removed, a running one is discarded before it is
		// decoded (or before its result is published). The asset is Unloaded again; an asset being reloaded keeps serving
		// its previous version (Ready). Returns false when the asset was not loading, and for pinned assets.
		bool CancelLoad(AssetHandle handle);
		// Drops the loaded object (and a queued or running load); it is loaded again on the next request. Memory assets
		// cannot be unloaded. Unloads pinned assets too: pins only protect from eviction.
		void UnloadAsset(AssetHandle handle);
		// Re-reads the asset if it was loaded (hot reload). In-flight loads of the old version are discarded. Either way the
		// asset's source revision changes (GetSourceRevisions); an asset without a loaded object also publishes a content
		// change, so that caches keeping data derived from it while it is not loaded (the render layouts of evicted meshes)
		// learn that the data is stale. A loaded asset publishes one when its new version arrives.
		void ReloadAsset(AssetHandle handle);
		// The revisions of the asset's source and of its loaded object (both 0 for unknown assets).
		AssetSourceRevisions GetSourceRevisions(AssetHandle handle) const;
		// Main thread: makes `asset` the loaded object of a registered asset at once, replacing what is loaded or loading (a
		// load in flight is discarded), so that a change shows in the same frame: editors publish documents they edit this
		// way (a material while its value is dragged, or right after saving it). The object is finalized here without a
		// budget, so this is meant for small assets such as documents. Fails (changing nothing) for unknown and memory
		// assets, objects of another type, objects that fail to finalize, and from Asset::FinalizeOnMainThread.
		bool ReplaceLoadedAsset(AssetHandle handle, const Ref<Asset>& asset, std::string* outError = nullptr);

		// Registers an asset that exists only in memory (built-in or created at runtime). Returns its handle.
		AssetHandle AddMemoryAsset(const Ref<Asset>& asset, AssetMetadata metadata);

		// Main thread, once per frame: advances the frame counter, finalizes completed loads within the upload and time
		// budgets, runs a scheduled trim, evicts assets of the pools over budget and returns idle staging memory. An arrival
		// in use first makes room for itself in the pools it needs (see GetEvictionGraceFrames); with a renderer, one that
		// allocates GPU memory then waits until the GPU memory evicted for it is released (the frames in flight plus one).
		// Arrivals are finalized in order: those behind a waiting one wait for it, making room at once (so their waits
		// overlap) for up to UploadBytesPerFrame of GPU memory in all.
		virtual void Update();
		// Main thread: finalizes loads until nothing is pending or the timeout expires. Returns true if idle.
		bool WaitForPendingLoads(std::chrono::milliseconds timeout = std::chrono::milliseconds(30000));
		// Loads are queued, in flight or waiting to be finalized.
		bool HasPendingLoads() const;
		// Makes the manager's finalizations record their GPU uploads into `context` instead of the running renderer's (the
		// IAssetGraphics engine service); null goes back to the renderer's. For tools and tests that drive finalization
		// themselves. Main thread, not while finalizing.
		void SetUploadContext(Ref<AssetUploadContext> context);

		//////////////////////////////////////////////////////////////////////////
		// Partial residency
		//////////////////////////////////////////////////////////////////////////

		// Whether loads of types with a prefix function (AssetLoaderRegistry::RegisterPrefix) read only that prefix: the
		// asset becomes Ready with what it holds (a texture with its mip tail), and an extension of the manager reads the rest
		// as it is needed (AssetManagerExtension::RefinesPartialAssets: the renderer's texture streamer, while the manager
		// uploads through the renderer). On by default; off, every load reads the whole stored form. Takes effect for loads
		// requested afterwards. Main thread.
		void SetPartialLoads(bool enabled);
		// Loads read prefixes now: allowed, and an extension refines what they hold.
		bool ArePartialLoadsActive() const { return m_PartialLoadsActive.load(std::memory_order_acquire); }
		// The bytes a load of an asset with this metadata starting now reads, about what its loaded form holds at first: its
		// stored size, or, while loads read prefixes and its type has a prefix function, the head a partial load reads
		// (c_AssetPrefixHeadBytes at most, which holds a cooked texture's header and the mip tail of most). The streaming
		// queue counts it in flight; a scene load estimates its members' memory with it (SceneLoader). Any thread.
		uint64_t EstimateFirstLoadBytes(const AssetMetadata& metadata) const;

		// Whether the asset has a stored form the manager can read parts of again (RequestRange): registered, neither a memory
		// asset nor a built-in one.
		bool HasStoredForm(AssetHandle handle) const;
		// Re-reads what a loaded asset holds (Asset::GetMemoryUsage) after it changed without being replaced, e.g. a texture
		// that made more or fewer of its mip levels resident: the pool totals, the per-pool recency orders and what eviction
		// sees follow. Ignored for assets that are not loaded (or whose loaded object is not `asset`). Main thread.
		void UpdateMemoryUsage(AssetHandle handle, const Asset& asset);

		// Reads [offset, offset + size) of a loaded asset's stored form in the background, through the streaming queue at
		// `priority` and `score` (its in-flight bytes and reads limit range reads like loads; the bytes count in flight until
		// the read is polled complete or cancelled), and returns the read's id (0 when the asset is not loaded or the range
		// lies outside its stored form). The read fails when the asset is unloaded, evicted or reloaded before it completes.
		uint64_t RequestRange(AssetHandle handle, uint64_t offset, uint64_t size, AssetPriority priority = AssetPriority::Normal, float score = 0.0f);
		// Never waits: Pending, or Complete with the bytes moved into outData, or Failed (with the reason); either ends the
		// read. Main thread.
		AssetRangeStatus PollRange(uint64_t id, std::vector<uint8_t>& outData, std::string* outError = nullptr);
		// Moves a queued read up to a higher priority, or a higher score within its priority (never lowers it).
		void RaiseRange(uint64_t id, AssetPriority priority, float score);
		// Abandons a read: a queued one never starts, a running one's bytes are dropped.
		void CancelRange(uint64_t id);

		// The manager's extension of type T (see AssetManagerExtensionRegistry), or null.
		template<typename T>
		T* FindExtension() const
		{
			for (const Scope<AssetManagerExtension>& extension : m_Extensions)
			{
				if (T* found = dynamic_cast<T*>(extension.get()))
					return found;
			}
			return nullptr;
		}

		//////////////////////////////////////////////////////////////////////////
		// Residency
		//////////////////////////////////////////////////////////////////////////

		// Keeps the asset resident while the pin lives, and requests its load if it is not loaded (or raises it). Returns an
		// empty pin for unknown assets.
		AssetPin Pin(AssetHandle handle, AssetPriority priority = AssetPriority::High);
		uint32_t GetPinCount(AssetHandle handle) const;

		// Budgets take effect at the next Update (pool budgets) or dispatch (in-flight bytes).
		void SetResidencyBudgets(const AssetResidencyBudgets& budgets);
		AssetResidencyBudgets GetResidencyBudgets() const;
		// The budgets new managers start with: derived from the graphics device's memory budget while the renderer runs
		// (AssetResidencyBudgets::FromDeviceBudget), else without pool limits.
		static AssetResidencyBudgets GetDefaultResidencyBudgets();

		// Evicts every evictable asset (see AssetResidencyBudgets) that was not requested in the last `unusedFrames`
		// frames, whatever the budgets; assets that hold no memory stay (evicting them would free nothing). Returns how
		// many assets were evicted.
		uint32_t TrimUnused(uint32_t unusedFrames);
		// Runs TrimUnused(unusedFrames) in the Update `delayFrames` updates from now, sparing the assets in `keep`: after a
		// scene switch, so that the new scene has requested what it uses first (AssetResidency::c_SceneSwitchTrimFrames), and
		// what its load brought in for it stays whether it was drawn yet or not (SceneLoadRequest::GetAssets): the trim takes
		// what only the previous scene used. Replaces an earlier schedule.
		void ScheduleTrim(uint32_t delayFrames, uint32_t unusedFrames, std::span<const AssetHandle> keep = {});

		// Assets requested this recently are never evicted for budgets: the frames the GPU may still be working on plus two.
		uint32_t GetEvictionGraceFrames() const { return m_EvictionGraceFrames; }
		uint64_t GetFrameIndex() const;

		AssetManagerStats GetStats() const;
		// What the resident assets hold per pool (AssetManagerStats::Resident), without the rest of the statistics.
		AssetMemoryUsage GetResidentMemory() const;
		// The assets that are resident, loading, failed or pinned (unloaded, unpinned ones are left out), in no order. Costs what
		// is listed, not what is registered: the listed entries are kept as their states change.
		std::vector<AssetResidencyInfo> GetResidencyInfo() const;
		// The same without names, into a vector the caller keeps (its capacity is reused): cheap enough to call several times
		// a second with tens of thousands of assets (the editor's Streaming panel); names come from GetMetadata, which change
		// only with GetMetadataVersion.
		void GetResidencySamples(std::vector<AssetResidencySample>& outAssets) const;
		// Entries GetResidencyInfo and GetResidencySamples looked at so far (tests: they visit what is listed only).
		uint64_t GetResidencyVisitCount() const;
		// Whether the listed entries are exactly those a look at every entry finds (tests; with the reason when not).
		bool ValidateResidencyIndex(std::string* outError = nullptr) const;
		// Changes whenever an asset is registered (or registered again), unregistered or gets other metadata (a move), so
		// caches of names and paths revalidate cheaply.
		uint64_t GetMetadataVersion() const { return m_MetadataVersion.load(std::memory_order_acquire); }

		// Changes whenever an asset object is published, replaced or dropped (a load or reload finished, a memory asset was
		// added, an asset was unloaded, evicted or unregistered), when an asset without a loaded object is reloaded (its
		// source changed: see ReloadAsset), when an asset's stored form is rewritten (PublishStoredFormChange) and when the
		// bounds recorded for an asset change (GetBounds), so that caches of data derived from assets can check cheaply
		// whether to revalidate.
		uint64_t GetContentVersion() const { return m_ContentVersion.load(std::memory_order_acquire); }
		// Appends the handles of the assets whose objects changed after content version `sinceVersion` (a handle may appear
		// more than once), so that such caches revalidate only what changed. Returns false, appending nothing, if the
		// manager no longer remembers that far back (it keeps the latest c_MaxContentChanges changes): then any asset may
		// have changed.
		bool GetContentChanges(uint64_t sinceVersion, std::vector<AssetHandle>& outHandles) const;
		static constexpr size_t c_MaxContentChanges = 4096;

		// Frames the window maximums of AssetManagerStats cover.
		static constexpr uint32_t c_StatsWindowFrames = 120;

		//////////////////////////////////////////////////////////////////////////
		// Dependencies, bounds and group loads
		//////////////////////////////////////////////////////////////////////////

		// The assets an asset references directly, as the asset pipeline recorded them (AssetDependencies): a material's
		// textures; the meshes, materials, textures, prefabs, models, audio clips and fonts the entities of a scene, prefab or
		// model use (their components' asset properties and script fields); a mesh's default materials. The editor answers from
		// its import records, games from their pack's dependency table. Empty for unknown assets and assets without any.
		//
		// When the read of a requested asset completes, the manager requests its direct dependencies at the same priority,
		// behind direct requests (c_DependencyPrefetchScore), so that e.g. a material's textures load alongside the material
		// instead of after it. Documents that place entities (scenes, prefabs, models) prefetch nothing: what their entities
		// use is requested by whatever draws or plays it once it is needed (group loads take a whole closure, see
		// RequestLoadWithDependencies). Prefetches stay within the budgets without evicting anything:
		// - a dependency is prefetched only while its stored size fits in every pool with a budget beside what is resident,
		//   reserved for arrivals, on its way (the stored bytes of every load queued or in flight, prefetches included, until
		//   it is finalized) and a window of InFlightBytes kept free for the requests to come (stored sizes estimate what an
		//   asset holds): tight budgets prefetch nothing;
		// - an arrival nobody requested meanwhile is dropped, unfinalized, when what it holds does not fit beside what is
		//   resident, reserved and still on its way (it would be uploaded only to be evicted); otherwise it is published
		//   without making room, and is the first to be evicted until something requests it (a prefetch marks nothing as
		//   used);
		// - prefetches do not chain: an asset that arrives only prefetched requests nothing when it is finalized (its finalizer
		//   sees AssetFinalizeContext::Prefetched; a material leaves its textures alone), and its own dependencies are
		//   prefetched, like those of a requested asset, once something requests it (GetAsset, RequestLoad, Pin);
		// - the streaming queue bounds them like any load (in-flight bytes and reads).
		std::vector<AssetHandle> GetDependencies(AssetHandle handle) const;
		// The asset and everything it depends on, transitively, as far as `scope` reaches: the asset, then breadth first, each
		// once. Unknown handles are left out (an empty list for an unknown asset).
		std::vector<AssetHandle> GetDependencyClosure(AssetHandle handle, AssetClosureScope scope = AssetClosureScope::All) const;
		// The local bounds of a mesh as recorded when it was imported, known before the mesh loads: valid and finite, or nullopt
		// (other assets, meshes without a record). A change is a content change (GetContentChanges), so that render scenes
		// cull meshes that are not loaded with them (RenderScene::ResolveUnloadedBounds).
		std::optional<AABB> GetBounds(AssetHandle handle) const;
		// What recorded dependencies are made of (SetAssetReferences): the valid handles of `references`, each once in the
		// order given, without `handle` itself (a scene whose script loads it again depends on nothing for that). Code that
		// compares what a stored form references with what was recorded normalizes it alike.
		static std::vector<AssetHandle> NormalizeReferences(AssetHandle handle, std::span<const AssetHandle> references);

		// Loads an asset with what using it needs (GetDependencyClosure with AssetClosureScope::Load: other scenes it names
		// stay unloaded): pins every member at `priority`, which requests the loads in breadth-first order. An invalid
		// request for unknown assets.
		AssetGroupRequest RequestLoadWithDependencies(AssetHandle handle, AssetPriority priority = AssetPriority::Normal);
		// Loads the assets given, in that order (the first one known is the group's root), each pinned once at `priority`:
		// for callers that choose part of a closure, such as a scene load that takes what fits in the budgets (SceneLoader).
		// Unknown handles and repeats are left out; an invalid request when none is known.
		AssetGroupRequest RequestLoadGroup(std::span<const AssetHandle> assets, AssetPriority priority = AssetPriority::Normal);
		// Whether the asset and what using it needs (the members of RequestLoadWithDependencies) are Ready.
		bool IsLoadedWithDependencies(AssetHandle handle) const;

		// Reads `size` bytes of an asset's stored form from `offset` without loading the asset (e.g. one level of a texture's
		// mip chain): packs decode only the blocks the range covers. Thread-safe; blocks the calling thread (use an I/O job).
		bool ReadStoredRange(AssetHandle handle, uint64_t offset, uint64_t size, std::vector<uint8_t>& outData, std::string* outError = nullptr);
		// Reads an asset's whole stored form without loading the asset (the file of a document stored as it is, which the
		// editor reads under its file lock, so that it never keeps a save from replacing the file). Thread-safe; blocks.
		bool ReadStoredData(AssetHandle handle, std::vector<uint8_t>& outData, std::string* outError = nullptr);

		// The queue score of dependency prefetches: below the default score of direct requests of the same priority.
		static constexpr float c_DependencyPrefetchScore = -1.0f;
	protected:
		// Reads part of an asset's stored form; any thread. The default reads it all (ReadAssetData) and keeps the range.
		virtual bool ReadAssetRange(const AssetMetadata& metadata, uint64_t offset, uint64_t size, std::vector<uint8_t>& outData, std::string* outError);
		// Records what an asset depends on and its bounds (subclasses: from import records, from the pack's tables), as
		// NormalizeReferences leaves them: duplicates, the null handle and the asset itself are left out. Does nothing for
		// unknown assets.
		void SetAssetReferences(AssetHandle handle, std::span<const AssetHandle> dependencies, std::optional<AABB> bounds);
	private:
		// The asset as a T, or null when there is none or it is of another type: the type check of the typed accessors.
		template<typename T>
		static Ref<T> CastAsset(Ref<Asset> asset)
		{
			if (!asset || asset->GetType() != T::GetStaticType())
				return nullptr;
			return std::static_pointer_cast<T>(std::move(asset));
		}
		// Requests the direct dependencies of an asset whose read completed (see GetDependencies). Any thread.
		void PrefetchDependencies(AssetHandle handle, AssetPriority priority);
		// The closure of GetDependencyClosure. Requires m_Mutex.
		std::vector<AssetHandle> GetDependencyClosureLocked(AssetHandle handle, AssetClosureScope scope) const;
	protected:
		// Reads the stored bytes of an asset. Called on I/O threads; must be thread-safe.
		virtual bool ReadAssetData(const AssetMetadata& metadata, std::vector<uint8_t>& outData, std::string* outError) = 0;
		// Whether the asset's stored form is not there yet because its first import is still running (an editor importing in
		// the background). A load of it waits, Loading, instead of failing; ResumeLoadsAwaitingImport starts it once the import
		// is applied. Any thread; must be thread-safe.
		virtual bool IsAwaitingImport(const AssetMetadata& metadata) const;
		// Starts the loads of these assets that waited for their import (IsAwaitingImport), with the priority they were
		// requested at. Main thread.
		void ResumeLoadsAwaitingImport(std::span<const AssetHandle> handles);

		// Stops dispatching loads and blocks until no load job is running. Subclasses must call this first in their
		// destructor: in-flight jobs call ReadAssetData on the subclass.
		void WaitForInFlightLoads();

		// Registers an asset (or updates the metadata of a registered one, keeping its loaded state).
		void RegisterAsset(const AssetMetadata& metadata);
		// RegisterAsset of many, under one lock (a scan inserts thousands of assets in slices).
		void RegisterAssets(std::span<const AssetMetadata> metadata);
		void UnregisterAsset(AssetHandle handle);
		void UpdateAssetMetadata(const AssetMetadata& metadata);
		// Records how many bytes loading the asset reads (AssetMetadata::StoredSize).
		void SetStoredSize(AssetHandle handle, uint64_t storedSize);
		// Publishes a content change (GetContentChanges) for a registered asset whose stored form was rewritten without a
		// reload (a document written in the background after its object was published): caches keyed by the stored form
		// (thumbnails) learn that it changed. Does nothing for unknown assets.
		void PublishStoredFormChange(AssetHandle handle);
	private:
		// An asset's place in the recency orders (m_RecencyOrders): the frame of its latest request, then the order of
		// requests within a frame. Ascending order is least recently requested first.
		struct RecencyKey
		{
			uint64_t Frame = 0;
			uint64_t Sequence = 0;

			auto operator<=>(const RecencyKey&) const = default;
		};
		using RecencyOrder = std::map<RecencyKey, AssetHandle>;

		struct AssetEntry
		{
			AssetHandle Handle = UUID::Null(); // Its key in m_Entries
			AssetMetadata Metadata;
			Ref<Asset> Loaded;
			AssetState State = AssetState::Unloaded;
			// Changes on (re)registration, reload and unload so stale completions are discarded. Generations come from
			// one manager-wide counter that never repeats, so even a re-registered entry never matches an old load.
			uint64_t Generation = 0;
			uint64_t Registration = 0; // The generation the entry was registered with; pins count for one registration
			// See AssetSourceRevisions. A published load always read the current source: a reload since its dispatch would
			// have changed the generation and discarded it.
			uint64_t SourceRevision = 0;
			uint64_t LoadedRevision = 0; // The SourceRevision Loaded was read from (0 without Loaded; set by SetLoadedLocked)
			bool IsMemoryAsset = false;
			std::string Error;

			// Residency
			AssetMemoryUsage Usage;          // Of Loaded, read when it was published
			uint64_t LastRequestedFrame = 0;
			uint32_t PinCount = 0;
			// While the entry is evictable and resident (loaded, not a memory asset), it is in the recency order of every pool
			// its Usage holds memory of (indexed by AssetMemoryPool; the others are unset), so a request moves it without
			// searching the order.
			std::array<RecencyOrder::iterator, 3> RecencyNodes {};
			bool InRecencyOrders = false;

			// Recorded by the subclass (SetAssetReferences)
			std::vector<AssetHandle> Dependencies;
			std::optional<AABB> Bounds;
			// Loading because an asset that depends on it was read, and requested by nobody since (see GetDependencies).
			bool PrefetchOnly = false;
			// Read while PrefetchOnly, so its own dependencies were not prefetched: its next request prefetches them.
			bool DependenciesDeferred = false;
			// Loading, but not dispatched: its import has not finished (IsAwaitingImport). Cleared when the entry leaves Loading.
			bool AwaitingImport = false;
			AssetPriority AwaitedPriority = AssetPriority::Normal;
		};

		struct Completion
		{
			AssetHandle Handle = UUID::Null();
			uint64_t Generation = 0;
			Ref<Asset> LoadedAsset;
			std::string Error;
			uint64_t InFlightBytes = 0; // Counted in flight by the streaming queue until this completion is handled
			bool RoomMade = false;        // MakeRoomFor ran for it
			AssetMemoryUsage Reserved;    // Its memory, reserved in the budgets by MakeRoomFor until it is published
			uint64_t FinalizeFrame = 0;   // Not finalized (with a budget) before this frame: memory evicted for it is released then
			bool FinalizeStarted = false; // Its finalization is under way (it continues over several frames)
		};

		// What MakeRoomFor did for an arrival.
		struct RoomResult
		{
			uint64_t EvictedGpuBytes = 0; // GPU memory evicted for it, released once no frame in flight can use it
			AssetMemoryUsage Reserved;    // Its memory, now reserved (see m_Reserved)
		};

		struct LoadState;

		struct ContentChange
		{
			uint64_t Version = 0; // Content version the change produced
			AssetHandle Handle = UUID::Null();
		};

		struct ScheduledTrim
		{
			uint64_t Frame = 0;
			uint32_t UnusedFrames = 0;
			std::unordered_set<AssetHandle> Keep;
		};

		// A read of a byte range of an asset's stored form (RequestRange), from its request until it is polled done or
		// cancelled.
		struct RangeRead
		{
			AssetHandle Handle = UUID::Null();
			uint64_t Generation = 0; // The asset's generation when it was requested: a read of another version fails
			uint64_t Offset = 0;
			uint64_t Size = 0;
			bool Dispatched = false; // Counted in flight by the streaming queue (Size bytes) until it is done with
			bool Running = false;    // Its job runs
			bool Done = false;       // Its job ended: Data holds the bytes, or Error why there are none
			bool Cancelled = false;  // Abandoned while queued or running: whoever sees it last forgets it
			std::vector<uint8_t> Data;
			std::string Error;
		};

		friend class AssetPin;

		static void PushCompletion(const Ref<LoadState>& loadState, Completion completion) noexcept;
		// Advances the content version for a changed asset object and remembers the change. Requires m_Mutex.
		void PublishContentChange(AssetHandle handle);
		// Finalizes queued completions; returns the number processed. With the budget, stops once the frame's upload bytes
		// or finalization time are used up (after at least one completion).
		size_t ProcessCompletions(bool applyBudget);

		// Streaming (AssetManager.cpp)
		bool DispatchLoad(const AssetStreamingRequest& request);
		void RunLoad(const AssetMetadata& metadata, const AssetStreamingRequest& request);
		// Reads what a partial load decodes: the prefix the type's AssetPrefixFunction asks for, or all of the stored form when
		// it splits nothing. outStoredSize: the whole stored form's size when only a prefix was read, else 0. I/O threads.
		bool ReadPrefix(const AssetMetadata& metadata, std::vector<uint8_t>& outData, uint64_t& outStoredSize, std::string* outError);
		// Whether a load of the entry reads only a prefix (ArePartialLoadsActive, a prefix function, a stored form larger than
		// the head), and the bytes the streaming queue counts for it. Requires m_Mutex.
		bool IsPartialLoadLocked(const AssetEntry& entry) const;
		uint64_t GetLoadBytesLocked(const AssetEntry& entry) const;
		// Whether a load of an asset with this metadata starting now reads only a prefix (IsPartialLoadLocked's rule).
		bool ReadsPrefix(const AssetMetadata& metadata) const;
		bool DispatchRange(const AssetStreamingRequest& request);
		void RunRange(const AssetMetadata& metadata, const AssetStreamingRequest& request);
		// A range read's job ended: the manager may be destroyed from now on (WaitForInFlightLoads).
		void EndRangeJob();
		// Whether partial loads are allowed and an extension refines them for the current upload context. Main thread.
		void UpdatePartialLoads();
		// Before the manager's own eviction: lets the extensions free memory of the pools over budget (main thread, within the
		// frame's upload batch).
		void ReleaseExtensionMemory(const AssetFinalizeContext& context);
		bool IsLoadCurrent(AssetHandle handle, uint64_t generation) const;
		void UpdateStreamingLimits();

		// Residency bookkeeping (AssetResidency.cpp); every function requires m_Mutex.
		void TouchLocked(AssetEntry& entry);
		// Every change of an entry's state goes through here, and entries enter and leave with AddEntryLocked and
		// RemoveEntryLocked, so the counts GetStats reports (m_StateCounts, m_PinnedAssets) stay exact without visiting the
		// entries.
		void SetStateLocked(AssetEntry& entry, AssetState state);
		AssetEntry& AddEntryLocked(AssetHandle handle, bool& outInserted);
		// Every change of an entry's metadata that can change its type.
		void SetMetadataLocked(AssetEntry& entry, const AssetMetadata& metadata);
		// Keeps m_Listed in step with what the entry is: listed while it is not unloaded, holds a loaded object or is pinned
		// (IsListed). Called wherever one of those changes (SetStateLocked, SetLoadedLocked, Pin, Unpin, RemoveEntryLocked).
		void UpdateListedLocked(const AssetEntry& entry);
		static bool IsListed(const AssetEntry& entry);
		// Calls `visit` with each listed entry (GetResidencyInfo, GetResidencySamples), counting the entries it looks at.
		template<typename Visit>
		void ForEachListedLocked(Visit&& visit) const;
		// RegisterAsset's work for one asset (requires m_Mutex; the caller bumps the metadata version).
		void RegisterAssetLocked(const AssetMetadata& metadata);
		void RemoveEntryLocked(std::unordered_map<AssetHandle, AssetEntry>::iterator it);
		// Replaces the loaded object (null drops it), keeping the pool totals and the recency orders. Returns the previous
		// object, to be released after the lock (destroying assets may be slow).
		Ref<Asset> SetLoadedLocked(AssetEntry& entry, Ref<Asset> asset);
		// Whether the entry's Usage counts in m_Resident: every asset but the built-in ones (AssetManagerStats::Resident).
		static bool ChargesResidency(const AssetEntry& entry) { return !entry.Metadata.IsBuiltin(); }
		// Adds the entry to (removes it from) the recency orders of the pools its Usage holds memory of.
		void LinkRecencyLocked(AssetEntry& entry);
		void UnlinkRecencyLocked(AssetEntry& entry);
		// The entry's place in the recency orders (valid while InRecencyOrders and its Usage holds memory of some pool).
		std::optional<RecencyKey> GetRecencyKeyLocked(const AssetEntry& entry) const;
		void LinkRecencyLocked(AssetEntry& entry, const RecencyKey& key);
		// Whether the entry may be evicted, apart from when it was requested (see AssetResidencyBudgets).
		bool CanEvictLocked(const AssetEntry& entry) const;
		// Whether the entry was requested in the last `frames` frames (or in the current one).
		bool WasRequestedWithinLocked(const AssetEntry& entry, uint32_t frames) const;
		void EvictLocked(AssetEntry& entry, std::vector<Ref<Asset>>& released);
		// Removes the queued load of an entry that stops loading (unload, cancellation, reload); a running one is discarded
		// by the caller's generation change. Returns whether the entry was loading.
		bool AbandonLoadLocked(AssetEntry& entry);
		// Evicts what TrimUnused evicts, except the assets in `keep` (when given).
		uint32_t EvictUnusedLocked(uint32_t unusedFrames, std::vector<Ref<Asset>>& released, const std::unordered_set<AssetHandle>* keep = nullptr);
		// Evicts the least recently requested assets holding memory of the pool until `extraBytes` more fit in its budget
		// (or the rest is protected).
		void EvictToFitLocked(AssetMemoryPool pool, uint64_t extraBytes, std::vector<Ref<Asset>>& released);
		void EvictToBudgets();
		// Before an asset is finalized: when it is in use (requested within the grace window, so it will stay), evicts what
		// its memory, beside the arrivals reserved before it, would put over budget in the pools it needs, and reserves its
		// memory until it is published (see ProcessCompletions). Arrivals that need room then wait until the GPU memory
		// evicted for them is released, so that the device holds the budget at most, not the budget plus the arrivals.
		RoomResult MakeRoomFor(AssetHandle handle, const AssetMemoryUsage& incoming);
		void Unpin(AssetHandle handle, uint64_t registration);
		// Records the frame's finalization statistics and lets the upload context return idle staging (main thread).
		void EndFrameUploads();
		// Where finalizations record their uploads: the context SetUploadContext gave, else the running renderer's (the
		// IAssetGraphics engine service), else none. Main thread.
		AssetUploadContext* GetUploadContext() const;

		// Dependency prefetch (see GetDependencies); every function requires m_Mutex.
		// Whether `bytes` more fit in every pool with a budget beside what is resident, reserved for arrivals, on its way
		// (`pendingBytes`: the stored bytes of the loads queued or in flight) and a window of InFlightBytes.
		bool FitsPrefetchLocked(uint64_t bytes, uint64_t pendingBytes) const;
		// Before an arrival is finalized: drops it when nobody requested it since it was prefetched and what it holds does not
		// fit in a pool's budget beside what is resident, reserved and still on its way (`pendingBytes`, the other loads queued
		// or in flight): it is Unloaded again, unfinalized. Returns whether it was dropped.
		bool DropUnfittingPrefetchLocked(AssetEntry& entry, const AssetMemoryUsage& incoming, uint64_t pendingBytes);
	private:
		mutable std::mutex m_Mutex;
		std::unordered_map<AssetHandle, AssetEntry> m_Entries;
		std::unordered_map<std::string, AssetHandle> m_PathIndex; // Path -> top-level asset handle
		std::unordered_map<AssetType, uint32_t> m_TypeCounts;     // Per type: its entries (AddEntryLocked, SetMetadataLocked, RemoveEntryLocked)
		uint64_t m_TotalLoadsCompleted = 0;
		uint64_t m_GetAssetCalls = 0; // Guarded by m_Mutex
		std::vector<AssetEntry*> m_TouchedEntries; // TouchLoadedAssets' (guarded by m_Mutex; kept for its capacity)
		uint64_t m_NextGeneration = 1; // Guarded by m_Mutex
		Ref<LoadState> m_LoadState;
		AssetStreamingQueue m_Queue;

		// Residency (guarded by m_Mutex)
		AssetResidencyBudgets m_Budgets;
		uint32_t m_EvictionGraceFrames = 4;
		// Frames until the GPU memory of a dropped asset is released: the frames in flight plus one (the bindless table keeps
		// textures that long).
		uint32_t m_GpuReleaseFrames = 3;
		uint64_t m_FrameIndex = 0;
		AssetMemoryUsage m_Resident; // Without built-in assets (AssetManagerStats::Resident, ChargesResidency)
		// Memory of arrivals in use that made room for themselves and are not published yet: room made for later arrivals
		// leaves room for these too.
		AssetMemoryUsage m_Reserved;
		// Per pool (indexed by AssetMemoryPool): the evictable resident assets holding memory of the pool, least recently
		// requested first, so eviction for a pool over budget looks only at assets that free its memory. Requests move an
		// asset to the end in constant time (AssetEntry::RecencyNodes); an arrival requested long ago is placed in
		// logarithmic time.
		std::array<RecencyOrder, 3> m_RecencyOrders;
		uint64_t m_NextRecencySequence = 0;
		std::optional<ScheduledTrim> m_ScheduledTrim;
		// The entries per state (indexed by AssetState) and the pinned ones, kept with every change (SetStateLocked,
		// AddEntryLocked, RemoveEntryLocked, Pin, Unpin), so GetStats costs the same with any number of assets.
		std::array<uint32_t, 4> m_StateCounts = {};
		// The entries GetResidencyInfo lists (not unloaded, loaded or pinned), kept with every change (UpdateListedLocked), and
		// how many entries those functions visited.
		std::unordered_set<AssetHandle> m_Listed;
		mutable uint64_t m_ResidencyVisits = 0;
		uint32_t m_PinnedAssets = 0;
		uint64_t m_Evictions = 0;
		uint64_t m_EvictionChecks = 0;
		uint64_t m_Cancellations = 0;
		uint64_t m_StagingReleases = 0;
		uint64_t m_DependencyPrefetches = 0;
		uint64_t m_DependencyPrefetchesDropped = 0;
		uint64_t m_FrameUploadedBytes = 0; // Since the last Update
		float m_FrameFinalizeMs = 0.0f;
		float m_FrameUploadMs = 0.0f;
		std::array<uint64_t, c_StatsWindowFrames> m_UploadedBytesHistory = {};
		std::array<float, c_StatsWindowFrames> m_FinalizeMsHistory = {};
		std::array<float, c_StatsWindowFrames> m_UploadMsHistory = {};
		size_t m_HistoryCursor = 0;
		uint64_t m_LastFrameUploadedBytes = 0;
		float m_LastFrameFinalizeMs = 0.0f;
		float m_LastFrameUploadMs = 0.0f;

		Ref<AssetUploadContext> m_UploadContext; // SetUploadContext's (main thread only)

		// Partial residency
		bool m_PartialLoadsAllowed = true;                // SetPartialLoads (main thread)
		std::atomic<bool> m_PartialLoadsActive = false;   // See ArePartialLoadsActive (set on the main thread)
		std::atomic<uint64_t> m_PartialLoads = 0;         // Loads that read a prefix
		std::unordered_map<uint64_t, RangeRead> m_RangeReads; // Guarded by m_Mutex
		uint64_t m_NextRangeId = 1;                       // Guarded by m_Mutex
		uint64_t m_RangeReadsCompleted = 0;               // Guarded by m_Mutex
		std::atomic<uint64_t> m_ContentVersion = 0; // See GetContentVersion; changed with m_Mutex held
		std::atomic<uint64_t> m_MetadataVersion = 0; // See GetMetadataVersion; changed with m_Mutex held
		std::deque<ContentChange> m_ContentChanges; // The latest changes, oldest first (guarded by m_Mutex)
		bool m_ProcessingCompletions = false; // Main thread only
		// Declared last: destroyed first, while what they use of the manager still exists.
		std::vector<Scope<AssetManagerExtension>> m_Extensions;
	};

	// Process-wide access to the active asset manager (set by the project). Every function here uses that one manager, so
	// new code that works for a scene uses none of them: it reaches the scene's manager (Scene::GetAssetManager) and its
	// typed accessors instead.
	class AssetManager
	{
	public:
		static void SetActive(const Ref<AssetManagerBase>& manager);
		static const Ref<AssetManagerBase>& GetActive();
		static bool HasActive() { return GetActive() != nullptr; }

		// AssetManagerBase::GetAsset<T> of the active manager (null without one).
		template<typename T>
		static Ref<T> GetAsset(AssetHandle handle, AssetPriority priority = AssetPriority::Normal)
		{
			const Ref<AssetManagerBase>& manager = GetActive();
			return manager ? manager->GetAsset<T>(handle, priority) : nullptr;
		}

		// AssetManagerBase::PeekLoadedAsset<T> of the active manager (null without one).
		template<typename T>
		static Ref<T> PeekLoadedAsset(AssetHandle handle)
		{
			const Ref<AssetManagerBase>& manager = GetActive();
			return manager ? manager->PeekLoadedAsset<T>(handle) : nullptr;
		}

		// AssetManagerBase::LoadAssetSync<T> of the active manager (null without one).
		template<typename T>
		static Ref<T> LoadAssetSync(AssetHandle handle)
		{
			const Ref<AssetManagerBase>& manager = GetActive();
			return manager ? manager->LoadAssetSync<T>(handle) : nullptr;
		}

		static AssetState GetAssetState(AssetHandle handle);
		static AssetType GetAssetType(AssetHandle handle);
		static bool IsHandleValid(AssetHandle handle);
	};

}
