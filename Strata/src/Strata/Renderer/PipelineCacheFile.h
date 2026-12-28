#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/JobSystem.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class GraphicsDevice;

	// The file that keeps what the graphics driver compiled for a program's next start (GraphicsDevice::GetPipelineCacheData), one
	// per program and user: a pipeline found there takes a tenth of a millisecond instead of up to a second and a half.
	//
	// The data is the driver's own and is handed back to it, so what comes from the file is checked first: a file someone else
	// could have written, a truncated or damaged one and one of another build of the engine count as none. The device compares
	// the data with the GPU and the driver itself.
	class PipelineCacheFile
	{
	public:
		// Larger data is neither read nor kept (a level's pipelines take 2 to 3 MB).
		static constexpr size_t c_MaxDataSize = 128 * 1024 * 1024;

		// The file's contents for `data`, compiled by `build` of the engine. Another build has other shaders: what it left would
		// only make the file grow with every update.
		static std::string Encode(std::span<const uint8_t> data, std::string_view build);
		// The data in such contents; nullopt, with the reason in `outReason`, when they are damaged or another build's.
		static std::optional<std::span<const uint8_t>> Decode(std::string_view contents, std::string_view build, std::string& outReason);

		// The data kept in `path` for this build of the engine. Empty when there is none (a reason other than a missing file is
		// logged): the driver then compiles, as at the first start.
		static std::vector<uint8_t> Read(const std::filesystem::path& path);
		// Replaces the file, which only the user may change. False, with the reason in `outError`, when it could not be written.
		// Any thread.
		static bool Write(const std::filesystem::path& path, std::span<const uint8_t> data, std::string& outError);
	};

	// Writes a device's compiled pipelines to its file while the program runs, once no new one came for a while (a program that is
	// killed keeps them too), and when it ends. While it runs, the driver's copying and the writing happen on an I/O
	// thread; the end waits for both. Main thread only.
	class PipelineCacheSaver
	{
	public:
		// The device was created with what `path` held.
		PipelineCacheSaver(const GraphicsDevice& device, std::filesystem::path path);
		// Waits for a write under way.
		~PipelineCacheSaver();

		PipelineCacheSaver(const PipelineCacheSaver&) = delete;
		PipelineCacheSaver& operator=(const PipelineCacheSaver&) = delete;

		// Once per frame; `time` in seconds, of any clock.
		void Update(double time);
		// Writes what is not in the file yet, before the device goes.
		void Flush();
		// The device is asked this often (seconds), and has its pipelines written when none came in between.
		static constexpr double c_Interval = 5.0;
	private:
		// Written by the job until it completed.
		struct State
		{
			size_t SavedSize = 0; // The device's (GraphicsDevice::GetPipelineCacheSize) with what the file holds
			size_t SeenSize = 0;  // At the previous look
			bool Failed = false;  // Reported; only the end tries again
		};
		static void Save(const GraphicsDevice& device, const std::filesystem::path& path, State& state);
	private:
		const GraphicsDevice& m_Device;
		std::filesystem::path m_Path;
		Ref<State> m_State;
		JobHandle m_Job;
		std::optional<double> m_LastLook;
	};

}
