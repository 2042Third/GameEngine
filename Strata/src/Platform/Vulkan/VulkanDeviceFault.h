#pragma once

#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	// What VK_EXT_device_fault reports after the device was lost (vkGetDeviceFaultInfoEXT), copied out of the Vulkan structs
	// (CopyVulkanDeviceFault): which address the GPU accessed and how, and the vendor's own codes.
	struct VulkanFaultAddress
	{
		uint32_t Type = 0;      // VkDeviceFaultAddressTypeEXT
		uint64_t Address = 0;   // reportedAddress: the faulting access lies within Precision bytes of it, aligned down
		uint64_t Precision = 0; // addressPrecision, a power of two (0 or 1: exact)
	};

	struct VulkanFaultVendorInfo
	{
		std::string Description;
		uint64_t Code = 0; // vendorFaultCode
		uint64_t Data = 0; // vendorFaultData
	};

	struct VulkanDeviceFault
	{
		std::string Description;
		std::vector<VulkanFaultAddress> Addresses;
		std::vector<VulkanFaultVendorInfo> VendorInfos;
		uint64_t VendorBinaryBytes = 0; // The size of the vendor's binary crash dump, which is not read
	};

	// The fault the second vkGetDeviceFaultInfoEXT call wrote into `info`: `filled` is the counts that call returned, and the
	// arrays info points to hold `addressCapacity` and `vendorCapacity` records (what the first call reported), so at most
	// that many are read whatever the counts say (VK_INCOMPLETE). Descriptions are read up to their terminator or the end of
	// their fixed arrays (VK_MAX_DESCRIPTION_SIZE), whichever comes first. `vendorBinaryBytes` is the dump size the first call
	// reported.
	VulkanDeviceFault CopyVulkanDeviceFault(const VkDeviceFaultCountsEXT& filled, const VkDeviceFaultInfoEXT& info, uint32_t addressCapacity,
		uint32_t vendorCapacity, uint64_t vendorBinaryBytes);

	// The name of a VkDeviceFaultAddressTypeEXT ("read of an invalid address"...), or "type <n>" for values this engine does
	// not know.
	std::string GetVulkanFaultAddressTypeName(uint32_t type);

	// The lines a device fault is logged as: its description, then one line per address (its type and the range the access
	// lies in) and per vendor record (description, code and data in hex). A fault with nothing to say still gets its line.
	std::vector<std::string> FormatVulkanDeviceFault(const VulkanDeviceFault& fault);

}
