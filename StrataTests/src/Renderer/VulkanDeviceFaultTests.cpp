#include <doctest/doctest.h>

#include "Platform/Vulkan/VulkanDeviceFault.h"

#include <string>
#include <vector>

using namespace Strata;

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
		CHECK(lines[0] == "Device fault: Page fault (2 addresses, 1 vendor records, a vendor dump of 4096 bytes)");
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
		CHECK(lines[0] == "Device fault: no description (1 addresses, 1 vendor records, a vendor dump of 0 bytes)");
		CHECK(lines[1] == "Device fault address: type 99 at 0x0000000000000010");
		CHECK(lines[2] == "Device fault vendor record: no description (code 0x0, data 0x0)");
		CHECK(GetVulkanFaultAddressTypeName(0) == "no address");
		CHECK(GetVulkanFaultAddressTypeName(2) == "write to an invalid address");
	}
}
