#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Log.h"
#include "Strata/Scene/SceneReadProgress.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace Strata::Tests
{

	// Holds the reads of a scene asset's document on the loading workers at their first report of progress (a part of the
	// document is read, SceneReadProgress) until Open. A test that looks at a load under way holds it there: however long
	// the machine keeps the main thread waiting, the read cannot finish between two updates of it. One at a time; made after
	// (so destroyed before) the job system and the asset manager whose loads it holds: a manager waits for its reads as it
	// goes, so a gate that went after it would keep a failed test waiting. The gate gives up after c_MaxWait for the same
	// reason, longer than the tests wait for anything (a test it gave up on has failed by its own deadline).
	class SceneReadGate
	{
	public:
		static constexpr std::chrono::seconds c_MaxWait { 120 };

		explicit SceneReadGate(AssetHandle scene)
			: m_State(std::make_shared<State>())
		{
			SceneReadProgress::SetObserver([state = m_State, scene](AssetHandle read, float share)
			{
				if (read != scene)
					return;
				std::unique_lock lock(state->Mutex);
				state->Share = share;
				if (!state->Changed.wait_for(lock, c_MaxWait, [&state]() { return state->Open; }))
				{
					ST_CORE_ERROR("SceneReadGate: nothing opened the gate of scene {} in {} s: its reads go on", static_cast<uint64_t>(scene), c_MaxWait.count());
					state->Open = true;
				}
			});
		}

		~SceneReadGate()
		{
			SceneReadProgress::SetObserver(nullptr);
			Open();
		}

		SceneReadGate(const SceneReadGate&) = delete;
		SceneReadGate& operator=(const SceneReadGate&) = delete;

		// Lets the held reads and every later one go on.
		void Open()
		{
			std::lock_guard lock(m_State->Mutex);
			m_State->Open = true;
			m_State->Changed.notify_all();
		}

		// The share of the document the reads last reported: 0 until a read reached the gate.
		float GetShare() const
		{
			std::lock_guard lock(m_State->Mutex);
			return m_State->Share;
		}
	private:
		// Shared with the observer: a read may still leave it while the gate goes.
		struct State
		{
			mutable std::mutex Mutex;
			std::condition_variable Changed;
			float Share = 0.0f;
			bool Open = false;
		};

		std::shared_ptr<State> m_State;
	};

}
