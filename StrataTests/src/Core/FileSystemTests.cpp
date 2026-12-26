#include <doctest/doctest.h>

#include "Strata/Core/AtomicFileWriter.h"
#include "Strata/Core/CaseOnlyRename.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Log.h"
#include "TestHelpers.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace Strata;

namespace
{

	// A folder of a file system that ignores case and, like exFAT, reports success for a rename that changes only the case
	// of a name while it keeps the old one. Entries by name as stored.
	struct CaseBlindFolder
	{
		std::vector<std::string> Names;
		int FailRenamesFrom = -1; // The rename (counted from 0) from which renames fail
		int Renames = 0;

		static std::string Lower(std::string text)
		{
			for (char& c : text)
				c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
			return text;
		}

		std::vector<std::string>::iterator Find(const std::filesystem::path& path)
		{
			const std::string name = Lower(FileSystem::ToUTF8(path.filename()));
			return std::find_if(Names.begin(), Names.end(), [&name](const std::string& item) { return Lower(item) == name; });
		}

		CaseOnlyRename::Operations GetOperations()
		{
			CaseOnlyRename::Operations operations;
			operations.Exists = [this](const std::filesystem::path& path) { return Find(path) != Names.end(); };
			operations.Rename = [this](const std::filesystem::path& from, const std::filesystem::path& to)
			{
				if (FailRenamesFrom >= 0 && Renames++ >= FailRenamesFrom)
					return false;
				const auto source = Find(from);
				if (source == Names.end())
					return false;
				const auto target = Find(to);
				if (target == source)
					return true; // The name differs only in case: "done", and the old name stays
				if (target != Names.end())
					return false;
				*source = FileSystem::ToUTF8(to.filename());
				return true;
			};
			operations.HasEntryNamed = [this](const std::filesystem::path&, const std::filesystem::path& name)
			{
				return std::find(Names.begin(), Names.end(), FileSystem::ToUTF8(name)) != Names.end();
			};
			return operations;
		}
	};

}

TEST_SUITE("Core.FileSystem")
{
	TEST_CASE("Renames that change only the case of a file or folder show the new name on disk")
	{
		// On the file systems tests run on (NTFS, APFS, ext4) a plain rename already does this: the case-only path must do no
		// harm there. Its exFAT behaviour is checked with a stand-in above.
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("CaseRename");
		REQUIRE(FileSystem::WriteText(directory / "sounds" / "click.wav", "RIFF"));
		REQUIRE(FileSystem::WriteText(directory / "crate.txt", "wood"));
		REQUIRE(FileSystem::Rename(directory / "sounds", directory / "Sounds"));
		REQUIRE(FileSystem::Rename(directory / "crate.txt", directory / "Crate.txt"));

		std::vector<std::string> names;
		std::error_code error;
		for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
			names.push_back(FileSystem::ToUTF8(it->path().filename()));
		std::sort(names.begin(), names.end());
		CHECK(names == std::vector<std::string> { "Crate.txt", "Sounds" });
		CHECK(FileSystem::ReadText(directory / "Sounds" / "click.wav") == "RIFF");
		CHECK(FileSystem::ReadText(directory / "Crate.txt") == "wood");
	}

	TEST_CASE("A case-only rename on a file system that reports success and keeps the old name (exFAT) goes through a hidden name")
	{
		// The puzzle audit's finding 8 on this machine's exFAT drive: asset.moveFolder "sounds" to "Sounds" succeeded and the
		// folder stayed "sounds". A plain rename on such a folder keeps the name, as the stand-in shows first.
		CaseBlindFolder plain;
		plain.Names = { "sounds", "crate.png" };
		CHECK(plain.GetOperations().Rename("Assets/sounds", "Assets/Sounds"));
		CHECK(plain.Names == std::vector<std::string> { "sounds", "crate.png" });

		CaseBlindFolder folder;
		folder.Names = { "sounds", ".sounds.strata-rename-0", "crate.png" };
		CHECK(CaseOnlyRename::Rename("Assets/sounds", "Assets/Sounds", folder.GetOperations()));
		// Through the first free hidden name (the scanner skips names that start with a dot).
		CHECK(folder.Names == std::vector<std::string> { "Sounds", ".sounds.strata-rename-0", "crate.png" });
		CHECK(CaseOnlyRename::GetTemporaryName("Assets/sounds", 1) == std::filesystem::path("Assets") / ".sounds.strata-rename-1");

		// The second step and the restore fail: the rename fails, and the log says where the item is.
		const Tests::LogCapture log;
		CaseBlindFolder stranded;
		stranded.Names = { "crate.png" };
		stranded.FailRenamesFrom = 1;
		CHECK_FALSE(CaseOnlyRename::Rename("Assets/crate.png", "Assets/Crate.png", stranded.GetOperations()));
		CHECK(stranded.Names == std::vector<std::string> { ".crate.png.strata-rename-0" });
		bool named = false;
		for (const LogEntry& entry : log.GetEntries())
			named = named || (entry.Level == LogLevel::Error && entry.Message.find(".crate.png.strata-rename-0") != std::string::npos);
		CHECK_MESSAGE(named, "a failed restore names where the item is");

		// Only the second step fails: the item gets its name back.
		CaseBlindFolder restored;
		restored.Names = { "crate.png" };
		auto operations = restored.GetOperations();
		int renames = 0;
		const auto rename = operations.Rename;
		operations.Rename = [&renames, rename](const std::filesystem::path& from, const std::filesystem::path& to)
		{
			return renames++ == 1 ? false : rename(from, to);
		};
		CHECK_FALSE(CaseOnlyRename::Rename("Assets/crate.png", "Assets/Crate.png", operations));
		CHECK(restored.Names == std::vector<std::string> { "crate.png" });

		// The new name not found on disk after both steps "succeeded": false.
		CaseBlindFolder unchecked;
		unchecked.Names = { "sounds" };
		auto blind = unchecked.GetOperations();
		blind.HasEntryNamed = [](const std::filesystem::path&, const std::filesystem::path&) { return false; };
		CHECK_FALSE(CaseOnlyRename::Rename("Assets/sounds", "Assets/Sounds", blind));

		// No free temporary name: nothing is renamed.
		CaseBlindFolder full;
		full.Names = { "a" };
		auto taken = full.GetOperations();
		taken.Exists = [](const std::filesystem::path&) { return true; };
		CHECK_FALSE(CaseOnlyRename::Rename("Assets/a", "Assets/A", taken));
		CHECK(full.Names == std::vector<std::string> { "a" });

		CHECK(CaseOnlyRename::DifferOnlyInCase("sounds", "Sounds"));
		CHECK_FALSE(CaseOnlyRename::DifferOnlyInCase("sounds", "sounds"));
		CHECK_FALSE(CaseOnlyRename::DifferOnlyInCase("sounds", "noises"));
	}

	TEST_CASE("Paths that resolve to one name are one file where the file system has no file IDs to compare")
	{
		// IsSameFile's answer when std::filesystem::equivalent cannot give one (exFAT).
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ResolvedNames");
		REQUIRE(FileSystem::WriteText(directory / "sounds" / "click.wav", "RIFF"));
		REQUIRE(FileSystem::WriteText(directory / "other.txt", "x"));
		CHECK(CaseOnlyRename::ResolveToSameName(directory / "sounds", directory / "sounds"));
		CHECK(CaseOnlyRename::ResolveToSameName(directory / "sounds" / ".." / "other.txt", directory / "other.txt"));
		CHECK_FALSE(CaseOnlyRename::ResolveToSameName(directory / "sounds", directory / "other.txt"));
		CHECK_FALSE(CaseOnlyRename::ResolveToSameName(directory / "missing", directory / "missing"));
#if defined(ST_PLATFORM_WINDOWS)
		// Windows file systems ignore case: both names resolve to the one on disk.
		CHECK(CaseOnlyRename::ResolveToSameName(directory / "sounds", directory / "Sounds"));
		CHECK(FileSystem::IsSameFile(directory / "sounds", directory / "Sounds"));
#endif
	}

	TEST_CASE("Text and binary files round trip")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystem");

		const std::filesystem::path textPath = directory / "nested" / "file.txt";
		REQUIRE(FileSystem::WriteText(textPath, "Hello, Strata!\nSecond line"));
		CHECK(FileSystem::ReadText(textPath).value() == "Hello, Strata!\nSecond line");

		const std::vector<uint8_t> bytes = { 0, 1, 2, 255, 128, 0 };
		const std::filesystem::path binaryPath = directory / "data.bin";
		REQUIRE(FileSystem::WriteBytes(binaryPath, bytes));
		CHECK(FileSystem::ReadBytes(binaryPath).value() == bytes);
		CHECK(FileSystem::GetFileSize(binaryPath).value() == bytes.size());

		// Overwrites replace the whole file.
		REQUIRE(FileSystem::WriteText(textPath, "short"));
		CHECK(FileSystem::ReadText(textPath).value() == "short");

		// Empty files are valid.
		REQUIRE(FileSystem::WriteText(directory / "empty.txt", ""));
		CHECK(FileSystem::ReadText(directory / "empty.txt").value().empty());

		// No temporary files are left behind by atomic writes.
		size_t fileCount = 0;
		for (const auto& entry : std::filesystem::directory_iterator(directory))
		{
			if (entry.is_regular_file())
				fileCount++;
		}
		CHECK(fileCount == 2);
	}

	TEST_CASE("File operations are counted per thread")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileOperationCount");
		const uint64_t before = FileSystem::GetThreadOperationCount();
		REQUIRE(FileSystem::WriteText(directory / "A.txt", "a"));
		CHECK(FileSystem::Exists(directory / "A.txt"));
		CHECK(FileSystem::ReadText(directory / "A.txt").has_value());
		CHECK(FileSystem::GetThreadOperationCount() >= before + 3);
		{
			AtomicFileWriter writer(directory / "B.txt");
			CHECK(writer.Write("b"));
			CHECK(writer.Commit());
		}
		const uint64_t here = FileSystem::GetThreadOperationCount();
		CHECK(here >= before + 5);
		// Another thread's operations count there, not here.
		uint64_t there = 0;
		std::thread other([&]()
		{
			const uint64_t start = FileSystem::GetThreadOperationCount();
			FileSystem::Exists(directory / "A.txt");
			there = FileSystem::GetThreadOperationCount() - start;
		});
		other.join();
		CHECK(there == 1);
		CHECK(FileSystem::GetThreadOperationCount() == here);
		// Pure path work touches no file.
		CHECK(FileSystem::GetRelativePath(directory / "A.txt", directory) == "A.txt");
		CHECK(FileSystem::ToUTF8(FileSystem::FromUTF8("x/y")) == "x/y");
		CHECK(FileSystem::GetThreadOperationCount() == here);
	}

	TEST_CASE("Reading a missing file fails gracefully")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemMissing");
		CHECK_FALSE(FileSystem::ReadText(directory / "missing.txt").has_value());
		CHECK_FALSE(FileSystem::ReadBytes(directory / "missing.bin").has_value());
		CHECK_FALSE(FileSystem::GetLastWriteTime(directory / "missing.bin").has_value());
	}

	TEST_CASE("Prefixes and ranges of a file read what lies there, fewer bytes at its end")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemRange");
		const std::filesystem::path file = directory / "range.bin";
		std::vector<uint8_t> bytes(1000);
		for (size_t index = 0; index < bytes.size(); index++)
			bytes[index] = static_cast<uint8_t>(index * 7);
		REQUIRE(FileSystem::WriteBytes(file, bytes));

		CHECK(FileSystem::ReadBytesPrefix(file, 10) == std::vector<uint8_t>(bytes.begin(), bytes.begin() + 10));
		CHECK(FileSystem::ReadBytesPrefix(file, 5000) == bytes);
		CHECK(FileSystem::ReadBytesRange(file, 990, 4) == std::vector<uint8_t>(bytes.begin() + 990, bytes.begin() + 994));
		CHECK(FileSystem::ReadBytesRange(file, 990, 100) == std::vector<uint8_t>(bytes.begin() + 990, bytes.end()));
		CHECK(FileSystem::ReadBytesRange(file, 1000, 10) == std::vector<uint8_t>());
		CHECK(FileSystem::ReadBytesRange(file, UINT64_MAX, UINT64_MAX) == std::vector<uint8_t>());
		CHECK(FileSystem::ReadBytesRange(file, 0, 0) == std::vector<uint8_t>());
		CHECK_FALSE(FileSystem::ReadBytesRange(directory / "missing.bin", 0, 10).has_value());
		CHECK_FALSE(FileSystem::ReadBytesRange(directory, 0, 10).has_value());
	}

	TEST_CASE("Reading a directory as a file fails gracefully")
	{
		// On Linux a stream opens a directory, and seeking to its end can report an enormous size.
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemDirectory");
		CHECK_FALSE(FileSystem::ReadText(directory).has_value());
		CHECK_FALSE(FileSystem::ReadBytes(directory).has_value());
	}

	TEST_CASE("UTF-8 byte order mark is stripped")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemBom");
		const std::vector<uint8_t> bytes = { 0xEF, 0xBB, 0xBF, 'h', 'i' };
		REQUIRE(FileSystem::WriteBytes(directory / "bom.txt", bytes));
		CHECK(FileSystem::ReadText(directory / "bom.txt").value() == "hi");
	}

	TEST_CASE("UTF-8 paths are preserved")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemUnicode");
		const std::string name = "\xE6\xB5\x8B\xE8\xAF\x95_\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB.txt"; // "测试_файл.txt"
		const std::filesystem::path path = directory / FileSystem::FromUTF8(name);
		REQUIRE(FileSystem::WriteText(path, "unicode"));
		CHECK(FileSystem::Exists(path));
		CHECK(FileSystem::ToUTF8(path.filename()) == name);
		CHECK(FileSystem::ReadText(path).value() == "unicode");
	}

	TEST_CASE("Names Windows keeps for devices are known, with any extension")
	{
		for (const char* name : { "CON", "nul", "Aux.txt", "prn.tar.gz", "COM1", "com0.blend", "LPT9.x", "NUL .txt" })
			CHECK_MESSAGE(FileSystem::IsReservedDeviceName(name), name);
		for (const char* name : { "", ".", "..", ".nul", "Console", "CON2", "COM", "COM10", "COMA", "LPT", "Null.txt", "a.nul", " NUL" })
			CHECK_FALSE_MESSAGE(FileSystem::IsReservedDeviceName(name), name);
	}

	TEST_CASE("Trailing separators are removed, roots are kept")
	{
		using std::filesystem::path;
		CHECK(FileSystem::RemoveTrailingSeparators(path("a/b/")) == path("a/b"));
		CHECK(FileSystem::RemoveTrailingSeparators(path("a/b//")) == path("a/b"));
		CHECK(FileSystem::RemoveTrailingSeparators(path("a/b")) == path("a/b"));
		CHECK(FileSystem::RemoveTrailingSeparators(path("a/")) == path("a"));
		CHECK(FileSystem::RemoveTrailingSeparators(path("/")) == path("/"));
		CHECK(FileSystem::RemoveTrailingSeparators(path()).empty());
#if defined(ST_PLATFORM_WINDOWS)
		CHECK(FileSystem::RemoveTrailingSeparators(path(L"C:\\Data\\")) == path(L"C:\\Data"));
		CHECK(FileSystem::RemoveTrailingSeparators(path(L"C:\\")) == path(L"C:\\"));
#endif
	}

	TEST_CASE("Relative paths, containment and unique names")
	{
		const std::filesystem::path base = FileSystem::FromUTF8("/project/Assets");
		CHECK(FileSystem::ToUTF8(FileSystem::GetRelativePath(FileSystem::FromUTF8("/project/Assets/Models/a.gltf"), base)) == "Models/a.gltf");
		CHECK(FileSystem::GetRelativePath(FileSystem::FromUTF8("/project/Other/a.gltf"), base).empty());
		CHECK(FileSystem::IsInside(FileSystem::FromUTF8("/project/Assets/x/../y.png"), base));
		CHECK_FALSE(FileSystem::IsInside(FileSystem::FromUTF8("/project/Assets/../y.png"), base));

		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemUnique");
		const std::filesystem::path desired = directory / "Scene.stscene";
		CHECK(FileSystem::GetUniquePath(desired) == desired);
		REQUIRE(FileSystem::WriteText(desired, "{}"));
		CHECK(FileSystem::GetUniquePath(desired).filename() == "Scene (1).stscene");
	}

	TEST_CASE("Resolved containment follows symbolic links")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("FileSystemLinks");
		const std::filesystem::path base = root / "Assets";
		REQUIRE(FileSystem::WriteText(base / "Inside.txt", "inside"));
		REQUIRE(FileSystem::WriteText(root / "Outside.txt", "outside"));
		CHECK(FileSystem::IsInsideResolved(base / "Inside.txt", base));
		CHECK(FileSystem::IsInsideResolved(base / "Missing.txt", base)); // Not yet existing files resolve lexically
		CHECK_FALSE(FileSystem::IsInsideResolved(base / ".." / "Outside.txt", base));

		// Creating links needs privileges on Windows (developer mode); the check is skipped without them.
		std::error_code error;
		std::filesystem::create_symlink(root / "Outside.txt", base / "Escape.txt", error);
		if (error)
		{
			MESSAGE("Symbolic links cannot be created here; skipping the link checks: " << error.message());
			return;
		}
		CHECK(FileSystem::IsInside(base / "Escape.txt", base)); // Lexically inside...
		CHECK_FALSE(FileSystem::IsInsideResolved(base / "Escape.txt", base)); // ...but leads outside
	}

	TEST_CASE("Copy, rename and remove")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemOps");
		REQUIRE(FileSystem::WriteText(directory / "a" / "one.txt", "1"));
		REQUIRE(FileSystem::Copy(directory / "a" / "one.txt", directory / "b" / "two.txt"));
		CHECK(FileSystem::ReadText(directory / "b" / "two.txt").value() == "1");
		// Without overwrite an existing file is no copy: the call fails and the file stays as it was.
		REQUIRE(FileSystem::WriteText(directory / "a" / "other.txt", "2"));
		CHECK_FALSE(FileSystem::Copy(directory / "a" / "other.txt", directory / "b" / "two.txt", false));
		CHECK(FileSystem::ReadText(directory / "b" / "two.txt").value() == "1");
		CHECK(FileSystem::Copy(directory / "a" / "other.txt", directory / "b" / "two.txt"));
		CHECK(FileSystem::ReadText(directory / "b" / "two.txt").value() == "2");
		CHECK_FALSE(FileSystem::Copy(directory / "a" / "missing.txt", directory / "b" / "missing.txt"));

		REQUIRE(FileSystem::Rename(directory / "b" / "two.txt", directory / "c" / "three.txt"));
		CHECK_FALSE(FileSystem::Exists(directory / "b" / "two.txt"));
		CHECK(FileSystem::Exists(directory / "c" / "three.txt"));

		REQUIRE(FileSystem::CopyDirectory(directory / "a", directory / "d"));
		CHECK(FileSystem::Exists(directory / "d" / "one.txt"));

		REQUIRE(FileSystem::Remove(directory / "a"));
		CHECK_FALSE(FileSystem::Exists(directory / "a"));
		CHECK(FileSystem::IsDirectory(directory / "d"));
		CHECK(FileSystem::IsRegularFile(directory / "d" / "one.txt"));
	}

	TEST_CASE("CopyDirectory copies nested directories into existing ones")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemCopyDirectory");
		REQUIRE(FileSystem::WriteText(directory / "Source" / "Top.txt", "top"));
		REQUIRE(FileSystem::WriteText(directory / "Source" / "Nested" / "Deeper" / "Leaf.txt", "leaf"));
		REQUIRE(FileSystem::CreateDirectories(directory / "Source" / "Empty"));
		REQUIRE(FileSystem::WriteText(directory / "Target" / "Top.txt", "old"));
		REQUIRE(FileSystem::WriteText(directory / "Target" / "Kept.txt", "kept"));

		REQUIRE(FileSystem::CopyDirectory(directory / "Source", directory / "Target"));
		CHECK(FileSystem::ReadText(directory / "Target" / "Top.txt") == "top"); // Overwritten
		CHECK(FileSystem::ReadText(directory / "Target" / "Nested" / "Deeper" / "Leaf.txt") == "leaf");
		CHECK(FileSystem::IsDirectory(directory / "Target" / "Empty"));
		CHECK(FileSystem::ReadText(directory / "Target" / "Kept.txt") == "kept");

		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Missing", directory / "Other"));
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source" / "Top.txt", directory / "Other"));
	}

	TEST_CASE("CopyDirectory copies from the source tree's file system")
	{
		// The checkout may live on another volume and file system than the temporary directory (on Windows the
		// standard library's directory copy failed for exFAT sources).
		const std::filesystem::path source = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataScriptCore" / "Include";
		const std::filesystem::path target = Tests::CreateTemporaryDirectory("FileSystemCopySourceTree") / "Include";
		std::string error;
		REQUIRE_MESSAGE(FileSystem::CopyDirectory(source, target, &error), error);
		CHECK(FileSystem::ReadBytes(target / "StrataScript" / "ScriptABI.h") == FileSystem::ReadBytes(source / "StrataScript" / "ScriptABI.h"));

		// Again, overwriting every file.
		REQUIRE(FileSystem::WriteText(target / "StrataScript" / "ScriptABI.h", "stale"));
		REQUIRE_MESSAGE(FileSystem::CopyDirectory(source, target, &error), error);
		CHECK(FileSystem::ReadBytes(target / "StrataScript" / "ScriptABI.h") == FileSystem::ReadBytes(source / "StrataScript" / "ScriptABI.h"));
	}

	TEST_CASE("CopyDirectory fails when an entry cannot be copied")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemCopyDirectoryErrors");
		REQUIRE(FileSystem::WriteText(directory / "Source" / "Top.txt", "top"));
		REQUIRE(FileSystem::WriteText(directory / "Source" / "Nested" / "Leaf.txt", "leaf"));

		// A directory where a file goes.
		REQUIRE(FileSystem::CreateDirectories(directory / "FileBlocked" / "Top.txt"));
		std::string error;
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "FileBlocked", &error));
		CHECK(error.find("Top.txt") != std::string::npos);
		CHECK(FileSystem::IsDirectory(directory / "FileBlocked" / "Top.txt"));

		// A file where a directory goes.
		REQUIRE(FileSystem::WriteText(directory / "DirectoryBlocked" / "Nested", "file"));
		error.clear();
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "DirectoryBlocked", &error));
		CHECK(error.find("Nested") != std::string::npos);

		// A file where the destination goes.
		REQUIRE(FileSystem::WriteText(directory / "TargetIsFile", "file"));
		error.clear();
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "TargetIsFile", &error));
		CHECK_FALSE(error.empty());
		CHECK(FileSystem::ReadText(directory / "TargetIsFile") == "file");

		error.clear();
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Missing", directory / "Other", &error));
		CHECK(error.find("Missing") != std::string::npos);
		CHECK_FALSE(FileSystem::Exists(directory / "Other"));
	}

	TEST_CASE("CopyDirectory refuses to copy a directory into itself")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemCopyIntoSource");
		REQUIRE(FileSystem::WriteText(directory / "Source" / "Nested" / "Leaf.txt", "leaf"));

		std::string error;
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "Source" / "Copy", &error));
		CHECK(error.find("into itself") != std::string::npos);
		CHECK_FALSE(FileSystem::Exists(directory / "Source" / "Copy"));
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "Source" / "Nested" / ".." / "Nested" / "Copy"));
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source", directory / "Source"));
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "Source" / "Nested" / "..", directory / "Source" / "Nested"));

		// Next to the source is fine.
		REQUIRE_MESSAGE(FileSystem::CopyDirectory(directory / "Source", directory / "SourceCopy", &error), error);
		CHECK(FileSystem::ReadText(directory / "SourceCopy" / "Nested" / "Leaf.txt") == "leaf");
	}

	TEST_CASE("CopyDirectory neither follows nor writes through links")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileSystemCopyLinks");
		const std::filesystem::path source = directory / "Source";
		const std::filesystem::path outside = directory / "Outside";
		REQUIRE(FileSystem::WriteText(source / "Real.txt", "real"));
		REQUIRE(FileSystem::WriteText(outside / "Secret.txt", "secret"));

		// Each kind of link the platform lets this process create, as `Source/<name>`.
		std::vector<std::string> links;
		std::error_code linkError;
		std::filesystem::create_symlink(outside / "Secret.txt", source / "FileLink.txt", linkError);
		if (!linkError)
			links.push_back("FileLink.txt");
		std::filesystem::create_directory_symlink(outside, source / "DirectoryLink", linkError);
		if (!linkError)
			links.push_back("DirectoryLink");
#if defined(ST_PLATFORM_WINDOWS)
		if (Tests::CreateJunction(source / "Junction", outside))
			links.push_back("Junction");
#endif
		if (links.empty())
		{
			MESSAGE("Links cannot be created here; skipping the link checks: " << linkError.message());
			return;
		}

		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		std::string error;
		REQUIRE_MESSAGE(FileSystem::CopyDirectory(source, directory / "Target", &error), error);
		CHECK(FileSystem::ReadText(directory / "Target" / "Real.txt") == "real");
		const std::vector<LogEntry> log = Log::GetBuffer().GetEntries(logStart);
		for (const std::string& link : links)
		{
			INFO("Link ", link);
			std::error_code statusError;
			CHECK(std::filesystem::symlink_status(directory / "Target" / link, statusError).type() == std::filesystem::file_type::not_found);
			// Skipping it was reported.
			CHECK(std::any_of(log.begin(), log.end(), [&](const LogEntry& entry)
			{
				return entry.Level == LogLevel::Warn && entry.Message.find("skipped") != std::string::npos && entry.Message.find(link) != std::string::npos;
			}));
		}
		CHECK_FALSE(FileSystem::Exists(directory / "Target" / "Secret.txt"));

		// A link in the destination where a file or directory of the source goes is not written through.
		const std::string& link = links.back();
		REQUIRE(FileSystem::WriteText(directory / "LinkSource" / link / "Secret.txt", "overwritten"));
		CHECK_FALSE(FileSystem::CopyDirectory(directory / "LinkSource", source, &error));
		CHECK(error.find(link) != std::string::npos);
		CHECK(FileSystem::ReadText(outside / "Secret.txt") == "secret");

		// Links are removed themselves, not what they point to.
		for (const std::string& name : links)
		{
			std::error_code removeError;
			std::filesystem::remove(source / name, removeError);
		}
		CHECK(FileSystem::ReadText(outside / "Secret.txt") == "secret");
	}
}
