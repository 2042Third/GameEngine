#include <doctest/doctest.h>

#include "TestHelpers.h"

#include "Platform/Vulkan/VulkanPipelineCacheData.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Renderer/PipelineCacheFile.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	std::vector<uint8_t> MakeData(size_t size)
	{
		std::vector<uint8_t> data(size);
		for (size_t index = 0; index < size; index++)
			data[index] = static_cast<uint8_t>(index * 37 + 11);
		return data;
	}

	// The 32 bytes a Vulkan driver's pipeline cache data begins with.
	std::vector<uint8_t> MakeVulkanData(uint32_t headerSize, uint32_t version, uint32_t vendor, uint32_t device, const std::array<uint8_t, 16>& uuid)
	{
		std::vector<uint8_t> data(48, 0);
		const std::array<uint32_t, 4> words = { headerSize, version, vendor, device };
		std::memcpy(data.data(), words.data(), sizeof(words));
		std::memcpy(data.data() + sizeof(words), uuid.data(), uuid.size());
		return data;
	}

}

TEST_SUITE("Renderer.PipelineCacheFile")
{
	TEST_CASE("Compiled pipelines come back from their file, to the build that wrote them alone")
	{
		const std::vector<uint8_t> data = MakeData(1000);
		const std::string contents = PipelineCacheFile::Encode(data, "1.0 abc");
		std::string reason;
		const std::optional<std::span<const uint8_t>> decoded = PipelineCacheFile::Decode(contents, "1.0 abc", reason);
		REQUIRE(decoded);
		CHECK(std::vector<uint8_t>(decoded->begin(), decoded->end()) == data);
		CHECK(reason.empty());

		CHECK_FALSE(PipelineCacheFile::Decode(contents, "1.0 abd", reason));
		CHECK(reason == "another build of the engine wrote it");

		// None at all is a file too.
		const std::string empty = PipelineCacheFile::Encode({}, "1.0 abc");
		const std::optional<std::span<const uint8_t>> none = PipelineCacheFile::Decode(empty, "1.0 abc", reason);
		REQUIRE(none);
		CHECK(none->empty());
	}

	TEST_CASE("Truncated, extended and damaged files hold nothing for the driver")
	{
		const std::string contents = PipelineCacheFile::Encode(MakeData(64), "build");
		for (size_t size = 0; size < contents.size(); size++)
		{
			CAPTURE(size);
			std::string reason;
			CHECK_FALSE(PipelineCacheFile::Decode(std::string_view(contents).substr(0, size), "build", reason));
			CHECK_FALSE(reason.empty());
		}
		std::string reason;
		CHECK_FALSE(PipelineCacheFile::Decode(contents + '\0', "build", reason));
		// Every byte counts, but the header's last four, which hold nothing.
		for (size_t index = 0; index < contents.size(); index++)
		{
			CAPTURE(index);
			std::string damaged = contents;
			damaged[index] = static_cast<char>(damaged[index] ^ 0x10);
			reason.clear();
			CHECK(PipelineCacheFile::Decode(damaged, "build", reason).has_value() == (index >= 28 && index < 32));
		}
	}

	TEST_CASE("The file is written where it is asked for and read back; one that is not there or no such file is none")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PipelineCacheFile");
		const std::filesystem::path path = directory / "Data" / "Pipelines.cache";
		CHECK(PipelineCacheFile::Read(path).empty());
		CHECK(PipelineCacheFile::Read({}).empty());

		const std::vector<uint8_t> data = MakeData(5000);
		std::string error;
		REQUIRE(PipelineCacheFile::Write(path, data, error));
		CHECK(PipelineCacheFile::Read(path) == data);
		// Written again with less, nothing of the first stays.
		const std::vector<uint8_t> less = MakeData(300);
		REQUIRE(PipelineCacheFile::Write(path, less, error));
		CHECK(PipelineCacheFile::Read(path) == less);

		const std::filesystem::path other = directory / "Other.cache";
		REQUIRE(FileSystem::WriteText(other, "Something else that is longer than the header of such a file"));
		CHECK(PipelineCacheFile::Read(other).empty());
		// A folder in its place: said, not asserted.
		CHECK_FALSE(PipelineCacheFile::Write(directory / "Data", data, error));
		CHECK_FALSE(error.empty());
		// More than such a file may hold is not written over what is there.
		error.clear();
		CHECK_FALSE(PipelineCacheFile::Write(path, std::vector<uint8_t>(PipelineCacheFile::c_MaxDataSize + 1), error));
		CHECK_FALSE(error.empty());
		CHECK(PipelineCacheFile::Read(path) == less);
	}

	TEST_CASE("A driver is given only the data of its own device and version")
	{
		std::array<uint8_t, 16> uuid = {};
		for (size_t index = 0; index < uuid.size(); index++)
			uuid[index] = static_cast<uint8_t>(index + 1);
		CHECK(IsPipelineCacheDataOf(MakeVulkanData(32, 1, 0x10DE, 7, uuid), 0x10DE, 7, uuid));
		CHECK_FALSE(IsPipelineCacheDataOf(MakeVulkanData(32, 1, 0x1002, 7, uuid), 0x10DE, 7, uuid));
		CHECK_FALSE(IsPipelineCacheDataOf(MakeVulkanData(32, 1, 0x10DE, 8, uuid), 0x10DE, 7, uuid));
		CHECK_FALSE(IsPipelineCacheDataOf(MakeVulkanData(32, 2, 0x10DE, 7, uuid), 0x10DE, 7, uuid));
		CHECK_FALSE(IsPipelineCacheDataOf(MakeVulkanData(16, 1, 0x10DE, 7, uuid), 0x10DE, 7, uuid));
		// Another driver version has another UUID.
		std::array<uint8_t, 16> updated = uuid;
		updated[15]++;
		CHECK_FALSE(IsPipelineCacheDataOf(MakeVulkanData(32, 1, 0x10DE, 7, uuid), 0x10DE, 7, updated));
		CHECK_FALSE(IsPipelineCacheDataOf({}, 0x10DE, 7, uuid));
		CHECK_FALSE(IsPipelineCacheDataOf(std::span<const uint8_t>(MakeVulkanData(32, 1, 0x10DE, 7, uuid)).first(31), 0x10DE, 7, uuid));
	}
}
