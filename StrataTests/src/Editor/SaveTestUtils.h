#pragma once

#include <doctest/doctest.h>

#include "TestHelpers.h"

#include <Strata/Core/JobSystem.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

// Helpers of the tests of background saves (DocumentSaver, scene.save): a job system whose background pool is one thread,
// and a gate that holds that thread, so that a save submitted meanwhile stays in flight across frames until the test opens
// the gate (its job waits in the queue; a thread that waits for it runs it itself). IOGate holds its I/O threads the same
// way (a cook's cell reads).
namespace Strata::Tests
{
	constexpr uint32_t c_GatedIOThreads = 2;

	struct GatedJobSystem
	{
		GatedJobSystem()
		{
			JobSystemSpecification specification;
			specification.WorkerThreadCount = 2;
			specification.IOThreadCount = c_GatedIOThreads;
			specification.BackgroundThreadCount = 1;
			JobSystem::Init(specification);
		}

		~GatedJobSystem()
		{
			JobSystem::Shutdown();
		}

		GatedJobSystem(const GatedJobSystem&) = delete;
		GatedJobSystem& operator=(const GatedJobSystem&) = delete;
	};

	// How long a gate waits for the threads it holds.
	constexpr std::chrono::milliseconds c_GatePatience = std::chrono::seconds(60);

	// What a gate shares with the jobs that hold its threads. The jobs keep it alive: a gate whose threads did not come in time is gone
	// before its jobs run, and one that then looked for the opened gate in its place would hold its thread, and the process, for ever.
	struct GateState
	{
		std::atomic<uint32_t> Started = 0;
		std::atomic<bool> Open = false;

		void Hold()
		{
			Started.fetch_add(1);
			while (!Open.load())
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	};

	class BackgroundGate
	{
	public:
		// The background thread runs below the normal priority: on a machine whose processors are all busy it may take seconds to come.
		explicit BackgroundGate(std::chrono::milliseconds patience = c_GatePatience)
		{
			m_Job = JobSystem::Submit([state = m_State]() { state->Hold(); }, JobPriority::Background);
			if (!WaitUntil([this]() { return m_State->Started.load() == 1; }, patience))
			{
				// The job may still come: it finds the gate open.
				m_State->Open.store(true);
				FAIL("The background thread did not take the gate's job in time");
			}
		}

		~BackgroundGate()
		{
			Open();
		}

		BackgroundGate(const BackgroundGate&) = delete;
		BackgroundGate& operator=(const BackgroundGate&) = delete;

		void Open()
		{
			m_State->Open.store(true);
			m_Job.Wait();
		}
	private:
		Ref<GateState> m_State = CreateRef<GateState>();
		JobHandle m_Job;
	};

	class IOGate
	{
	public:
		// `threads`: how many I/O threads the job system has.
		explicit IOGate(uint32_t threads = c_GatedIOThreads, std::chrono::milliseconds patience = c_GatePatience)
		{
			for (uint32_t thread = 0; thread < threads; thread++)
				m_Jobs.push_back(JobSystem::SubmitIO([state = m_State]() { state->Hold(); }));
			if (!WaitUntil([this, threads]() { return m_State->Started.load() == threads; }, patience))
			{
				m_State->Open.store(true);
				FAIL("The I/O threads did not take the gate's jobs in time");
			}
		}

		~IOGate()
		{
			Open();
		}

		IOGate(const IOGate&) = delete;
		IOGate& operator=(const IOGate&) = delete;

		void Open()
		{
			m_State->Open.store(true);
			for (const JobHandle& job : m_Jobs)
				job.Wait();
		}
	private:
		Ref<GateState> m_State = CreateRef<GateState>();
		std::vector<JobHandle> m_Jobs;
	};

}
