#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Strata
{

	struct ModelClip;
	class ModelClipFile;

	// The earlier versions of the clips beside a model (ModelClipFile), kept in the project's own folder on this machine: a save in
	// Blender is no undo step, and undo ends with the editor. The ModelClipEditQueue adds the version each edit replaces. Any thread,
	// one at a time for a folder.
	class ModelClipHistory
	{
	public:
		static constexpr const char* c_Folder = "History"; // In ModelClipEdit::GetLocalDirectory
		static constexpr size_t c_MaxVersions = 10;

		struct Version
		{
			std::filesystem::path Path;
			int64_t Time = 0; // When it was replaced: milliseconds since 1970, each version its own
		};

		explicit ModelClipHistory(std::filesystem::path folder)
			: m_Folder(std::move(folder)) {}

		// Keeps a version, unless it is the newest one already, and lets go of the oldest beyond c_MaxVersions.
		bool Add(std::span<const uint8_t> bytes, std::string* outError = nullptr) const;
		// The versions, the newest first; none without a folder.
		std::vector<Version> List() const;
		// Nothing for a version that cannot be read.
		static std::optional<ModelClipFile> Read(const Version& version);
		// The versions of a clip from Blender that differ from `present` and from each other, the newest first.
		std::vector<ModelClip> FindEarlier(const ModelClip& present) const;
	private:
		std::filesystem::path m_Folder;
	};

}
