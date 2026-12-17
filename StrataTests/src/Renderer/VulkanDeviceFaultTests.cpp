#include <doctest/doctest.h>

#include "Platform/Vulkan/VulkanDeviceFault.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;

namespace
{
	void SetDescription(char (&target)[VK_MAX_DESCRIPTION_SIZE], std::string_view text)
	{
		std::memcpy(target, text.data(), text.size());
		target[text.size()] = '\0';
	}
}

TEST_SUITE("Renderer.DeviceFault")
{
	TEST_CASE("A fault is logged with its description, the range of each address and the vendor's codes")
	{
		VulkanDeviceFault fault;
		fault.Description = "Page fault";
		fault.Addresses.push_back({ 1, 0x12345678ull, 0x1000 });
		fault.Addresses.push_back({ 6, 0xabcdefull, 1 });
		fault.VendorInfos.push_back({ "MMU fault", 0x1f, 0xdeadbeef });
		fault.VendorBinaryBytes = 4096;

		const std::vector<std::string> lines = FormatVulkanDeviceFault(fault);
		REQUIRE(lines.size() == 4);
		CHECK(lines[0] == "Device fault: Page fault (2 addresses, 1 vendor record, a vendor dump of 4096 bytes)");
		CHECK(lines[1] == "Device fault address: read of an invalid address in 0x0000000012345000 to 0x0000000012345fff (reported 0x0000000012345678)");
		CHECK(lines[2] == "Device fault address: instruction pointer of the fault at 0x0000000000abcdef");
		CHECK(lines[3] == "Device fault vendor record: MMU fault (code 0x1f, data 0xdeadbeef)");
	}

	TEST_CASE("A fault with nothing to say still gets its line, and unknown address types their number")
	{
		VulkanDeviceFault fault;
		fault.Addresses.push_back({ 99, 0x10, 0 });
		fault.VendorInfos.push_back({});
		const std::vector<std::string> lines = FormatVulkanDeviceFault(fault);
		REQUIRE(lines.size() == 3);
		CHECK(lines[0] == "Device fault: no description (1 address, 1 vendor record, a vendor dump of 0 bytes)");
		CHECK(lines[1] == "Device fault address: type 99 at 0x0000000000000010");
		CHECK(lines[2] == "Device fault vendor record: no description (code 0x0, data 0x0)");
		CHECK(GetVulkanFaultAddressTypeName(0) == "no address");
		CHECK(GetVulkanFaultAddressTypeName(2) == "write to an invalid address");
	}

	TEST_CASE("A fault is copied out of the Vulkan structs within the counts the driver filled and the arrays given")
	{
		// The second vkGetDeviceFaultInfoEXT call may fill fewer records than the arrays hold (VK_INCOMPLETE), and a
		// description may fill its whole fixed array without a terminator.
		std::vector<VkDeviceFaultAddressInfoEXT> addresses(3);
		addresses[0] = { VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT, 0x1000, 64 };
		addresses[1] = { VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT, 0x2000, 0 };
		addresses[2] = { VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT, 0x3000, 0 }; // Not filled: past the count
		std::vector<VkDeviceFaultVendorInfoEXT> vendorInfos(2);
		std::fill(std::begin(vendorInfos[0].description), std::end(vendorInfos[0].description), 'x'); // No terminator
		vendorInfos[0].vendorFaultCode = 7;
		vendorInfos[0].vendorFaultData = 8;
		SetDescription(vendorInfos[1].description, "second");

		VkDeviceFaultInfoEXT info = { VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT };
		SetDescription(info.description, "Lost");
		info.pAddressInfos = addresses.data();
		info.pVendorInfos = vendorInfos.data();
		VkDeviceFaultCountsEXT filled = { VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
		filled.addressInfoCount = 2;
		filled.vendorInfoCount = 5; // More than the array holds: only the array is read

		const VulkanDeviceFault fault = CopyVulkanDeviceFault(filled, info, static_cast<uint32_t>(addresses.size()),
			static_cast<uint32_t>(vendorInfos.size()), 1024);
		CHECK(fault.Description == "Lost");
		CHECK(fault.VendorBinaryBytes == 1024);
		REQUIRE(fault.Addresses.size() == 2);
		CHECK(fault.Addresses[0].Type == static_cast<uint32_t>(VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT));
		CHECK(fault.Addresses[0].Address == 0x1000);
		CHECK(fault.Addresses[0].Precision == 64);
		CHECK(fault.Addresses[1].Type == static_cast<uint32_t>(VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT));
		REQUIRE(fault.VendorInfos.size() == 2);
		CHECK(fault.VendorInfos[0].Description == std::string(VK_MAX_DESCRIPTION_SIZE, 'x'));
		CHECK(fault.VendorInfos[0].Code == 7);
		CHECK(fault.VendorInfos[0].Data == 8);
		CHECK(fault.VendorInfos[1].Description == "second");
	}

	TEST_CASE("A fault without records, or with counts but no arrays, copies only its description")
	{
		VkDeviceFaultInfoEXT info = { VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT };
		VkDeviceFaultCountsEXT filled = { VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
		VulkanDeviceFault fault = CopyVulkanDeviceFault(filled, info, 0, 0, 0);
		CHECK(fault.Description.empty());
		CHECK(fault.Addresses.empty());
		CHECK(fault.VendorInfos.empty());

		// Counts the driver reported although no arrays were passed (the first call found none, the second some).
		filled.addressInfoCount = 4;
		filled.vendorInfoCount = 4;
		fault = CopyVulkanDeviceFault(filled, info, 4, 4, 0);
		CHECK(fault.Addresses.empty());
		CHECK(fault.VendorInfos.empty());
		CHECK(FormatVulkanDeviceFault(fault).front() == "Device fault: no description (0 addresses, 0 vendor records, a vendor dump of 0 bytes)");
	}
}
