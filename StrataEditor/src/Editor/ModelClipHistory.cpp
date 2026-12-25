#include "Editor/ModelClipHistory.h"

#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>
#include <system_error>

namespace Strata
{

	std::vector<ModelClipHistory::Version> ModelClipHistory::List() const
	{
		std::vector<Version> versions;
		std::error_code error;
		for (std::filesystem::directory_iterator file(m_Folder, error), end; !error && file != end; file.increment(error))
		{
			const std::string name = FileSystem::ToUTF8(file->path().filename());
			Version version { file->path() };
			const char* const last = name.data() + name.size();
			const auto [stop, failed] = std::from_chars(name.data(), last, version.Time);
			if (failed == std::errc() && std::string_view(stop, static_cast<size_t>(last - stop)) == ModelClipFile::c_Extension)
				versions.push_back(std::move(version));
		}
		std::sort(versions.begin(), versions.end(), [](const Version& first, const Version& second) { return first.Time > second.Time; });
		return versions;
	}

	bool ModelClipHistory::Add(std::span<const uint8_t> bytes, std::string* outError) const
	{
		std::vector<Version> versions = List();
		if (!versions.empty())
		{
			const std::optional<std::vector<uint8_t>> newest = FileSystem::ReadBytes(versions.front().Path);
			if (newest && std::equal(newest->begin(), newest->end(), bytes.begin(), bytes.end()))
				return true;
		}
		// Two edits may fall into one tick, and a clock may be set back: the order stays.
		int64_t time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		if (!versions.empty())
			time = std::max(time, versions.front().Time + 1);
		const std::filesystem::path path = m_Folder / FileSystem::FromUTF8(fmt::format("{}{}", time, ModelClipFile::c_Extension));
		if (!FileSystem::WriteBytes(path, bytes))
		{
			if (outError)
				*outError = fmt::format("'{}' cannot be written", FileSystem::ToUTF8(path));
			return false;
		}
		for (size_t index = c_MaxVersions - 1; index < versions.size(); index++)
			FileSystem::Remove(versions[index].Path);
		return true;
	}

	std::optional<ModelClipFile> ModelClipHistory::Read(const Version& version)
	{
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(version.Path);
		return bytes ? ModelClipFile::Deserialize(*bytes) : std::nullopt;
	}

	std::vector<ModelClip> ModelClipHistory::FindEarlier(const ModelClip& present) const
	{
		std::vector<ModelClip> found;
		for (const Version& version : List())
		{
			const std::optional<ModelClipFile> file = Read(version);
			const ModelClip* clip = file ? file->Find(present.Key) : nullptr;
			if (!clip || clip->Origin != ModelClipOrigin::Blender || clip->Keys.empty() || clip->Keys == present.Keys)
				continue;
			if (std::none_of(found.begin(), found.end(), [clip](const ModelClip& other) { return other.Keys == clip->Keys; }))
				found.push_back(*clip);
		}
		return found;
	}

}
