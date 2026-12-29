#include "stpch.h"
#include "Strata/Renderer/PipelineCacheFile.h"

#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Hash.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/Platform.h"
#include "Strata/Core/Version.h"
#include "Strata/Renderer/GraphicsDevice.h"

#include <cstring>
#include <system_error>
#include <type_traits>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_Magic = 0x43505453u; // "STPC"
		constexpr uint32_t c_FormatVersion = 1;

		// Read on the machine that wrote it alone: in the processor's byte order.
		struct FileHeader
		{
			uint32_t Magic = c_Magic;
			uint32_t Version = c_FormatVersion;
			uint64_t Build = 0;    // Hash of the engine's build
			uint64_t DataSize = 0; // Of the bytes that follow, to the file's end
			uint32_t Checksum = 0; // CRC-32C of them
			uint32_t Reserved = 0;
		};
		static_assert(sizeof(FileHeader) == 32 && std::is_trivially_copyable_v<FileHeader>);

		std::string GetBuild()
		{
			return fmt::format("{} {}", c_EngineVersion, c_EngineCommit);
		}

	}

	std::string PipelineCacheFile::Encode(std::span<const uint8_t> data, std::string_view build)
	{
		FileHeader header;
		header.Build = Hash::FNV1a(build);
		header.DataSize = data.size();
		header.Checksum = Hash::CRC32C(data);
		std::string contents(sizeof(header) + data.size(), '\0');
		std::memcpy(contents.data(), &header, sizeof(header));
		if (!data.empty())
			std::memcpy(contents.data() + sizeof(header), data.data(), data.size());
		return contents;
	}

	std::optional<std::span<const uint8_t>> PipelineCacheFile::Decode(std::string_view contents, std::string_view build, std::string& outReason)
	{
		FileHeader header;
		if (contents.size() < sizeof(header))
		{
			outReason = "it is truncated";
			return std::nullopt;
		}
		std::memcpy(&header, contents.data(), sizeof(header));
		if (header.Magic != c_Magic || header.Version != c_FormatVersion)
		{
			outReason = "it is not such a file, or of another version";
			return std::nullopt;
		}
		if (header.Build != Hash::FNV1a(build))
		{
			outReason = "another build of the engine wrote it";
			return std::nullopt;
		}
		const std::span<const uint8_t> data(reinterpret_cast<const uint8_t*>(contents.data()) + sizeof(header), contents.size() - sizeof(header));
		if (header.DataSize != data.size() || header.Checksum != Hash::CRC32C(data))
		{
			outReason = "it is damaged";
			return std::nullopt;
		}
		return data;
	}

	std::vector<uint8_t> PipelineCacheFile::Read(const std::filesystem::path& path)
	{
		std::error_code missing;
		if (path.empty() || !std::filesystem::exists(path, missing))
			return {};
		std::string reason;
		const std::optional<std::string> contents = Platform::ReadTrustedFile(path, sizeof(FileHeader) + c_MaxDataSize, &reason);
		const std::optional<std::span<const uint8_t>> data = contents ? Decode(*contents, GetBuild(), reason) : std::nullopt;
		if (!data)
		{
			ST_CORE_INFO("The compiled pipelines kept in {} are not used: {}. The graphics driver compiles them again", FileSystem::ToUTF8(path), reason);
			return {};
		}
		return std::vector<uint8_t>(data->begin(), data->end());
	}

	bool PipelineCacheFile::Write(const std::filesystem::path& path, std::span<const uint8_t> data, std::string& outError)
	{
		if (data.size() > c_MaxDataSize)
		{
			outError = fmt::format("{} bytes are more than such a file may hold", data.size());
			return false;
		}
		return Platform::WritePrivateFile(path, Encode(data, GetBuild()), &outError);
	}

	PipelineCacheSaver::PipelineCacheSaver(const GraphicsDevice& device, std::filesystem::path path)
		: m_Device(device), m_Path(std::move(path)), m_State(CreateRef<State>())
	{
		m_State->SavedSize = m_Device.GetPipelineCacheSize();
		m_State->SeenSize = m_State->SavedSize;
	}

	PipelineCacheSaver::~PipelineCacheSaver()
	{
		JobSystem::Wait(m_Job);
	}

	void PipelineCacheSaver::Update(double time)
	{
		if (!m_LastLook)
			m_LastLook = time;
		if (time - *m_LastLook < c_Interval || !m_Job.IsComplete())
			return;
		m_LastLook = time;
		m_Job = JobSystem::SubmitIO([&device = m_Device, path = m_Path, state = m_State]
		{
			const size_t size = device.GetPipelineCacheSize();
			if (std::exchange(state->SeenSize, size) == size && !state->Failed)
				Save(device, path, *state);
		}, JobPriority::Low);
	}

	void PipelineCacheSaver::Flush()
	{
		JobSystem::Wait(m_Job);
		Save(m_Device, m_Path, *m_State);
	}

	void PipelineCacheSaver::Save(const GraphicsDevice& device, const std::filesystem::path& path, State& state)
	{
		const size_t size = device.GetPipelineCacheSize();
		if (size == 0 || size == state.SavedSize)
			return;
		const std::vector<uint8_t> data = device.GetPipelineCacheData();
		if (data.empty())
			return;
		std::string error;
		if (PipelineCacheFile::Write(path, data, error))
		{
			state.SavedSize = size;
			return;
		}
		// Once: what held the file for a moment is often gone when the program ends, which tries again.
		if (std::exchange(state.Failed, true))
			return;
		ST_CORE_WARN("The compiled pipelines could not be kept in {} ({}): the graphics driver may compile them again at the next start",
			FileSystem::ToUTF8(path), error);
	}

}
