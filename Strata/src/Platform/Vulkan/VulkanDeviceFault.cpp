#include "stpch.h"
#include "Platform/Vulkan/VulkanDeviceFault.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata
{

	namespace
	{
		std::string CopyDescription(const char (&characters)[VK_MAX_DESCRIPTION_SIZE])
		{
			return std::string(characters, std::find(characters, characters + VK_MAX_DESCRIPTION_SIZE, '\0'));
		}

		std::string CountOf(size_t count, const char* singular, const char* plural)
		{
			return fmt::format("{} {}", count, count == 1 ? singular : plural);
		}
	}

	VulkanDeviceFault CopyVulkanDeviceFault(const VkDeviceFaultCountsEXT& filled, const VkDeviceFaultInfoEXT& info, uint32_t addressCapacity,
		uint32_t vendorCapacity, uint64_t vendorBinaryBytes)
	{
		VulkanDeviceFault fault;
		fault.Description = CopyDescription(info.description);
		fault.VendorBinaryBytes = vendorBinaryBytes;
		const uint32_t addressCount = info.pAddressInfos ? std::min(filled.addressInfoCount, addressCapacity) : 0;
		for (uint32_t index = 0; index < addressCount; index++)
		{
			const VkDeviceFaultAddressInfoEXT& address = info.pAddressInfos[index];
			fault.Addresses.push_back({ static_cast<uint32_t>(address.addressType), address.reportedAddress, address.addressPrecision });
		}
		const uint32_t vendorCount = info.pVendorInfos ? std::min(filled.vendorInfoCount, vendorCapacity) : 0;
		for (uint32_t index = 0; index < vendorCount; index++)
		{
			const VkDeviceFaultVendorInfoEXT& vendor = info.pVendorInfos[index];
			fault.VendorInfos.push_back({ CopyDescription(vendor.description), vendor.vendorFaultCode, vendor.vendorFaultData });
		}
		return fault;
	}

	std::string GetVulkanFaultAddressTypeName(uint32_t type)
	{
		switch (type)
		{
			case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return "no address";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "read of an invalid address";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "write to an invalid address";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "execution of an invalid address";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "instruction pointer (fault unknown)";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "instruction pointer of an invalid instruction";
			case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "instruction pointer of the fault";
			default: return fmt::format("type {}", type);
		}
	}

	std::vector<std::string> FormatVulkanDeviceFault(const VulkanDeviceFault& fault)
	{
		std::vector<std::string> lines;
		lines.push_back(fmt::format("Device fault: {} ({}, {}, a vendor dump of {} bytes)",
			fault.Description.empty() ? std::string("no description") : fault.Description, CountOf(fault.Addresses.size(), "address", "addresses"),
			CountOf(fault.VendorInfos.size(), "vendor record", "vendor records"), fault.VendorBinaryBytes));
		for (const VulkanFaultAddress& address : fault.Addresses)
		{
			// The access lies in [address aligned down to the precision, + precision) (VkDeviceFaultAddressInfoEXT).
			const uint64_t precision = address.Precision > 1 ? address.Precision : 1;
			const uint64_t first = address.Address & ~(precision - 1);
			if (precision == 1)
				lines.push_back(fmt::format("Device fault address: {} at 0x{:016x}", GetVulkanFaultAddressTypeName(address.Type), first));
			else
				lines.push_back(fmt::format("Device fault address: {} in 0x{:016x} to 0x{:016x} (reported 0x{:016x})", GetVulkanFaultAddressTypeName(address.Type),
					first, first + (precision - 1), address.Address));
		}
		for (const VulkanFaultVendorInfo& vendor : fault.VendorInfos)
		{
			lines.push_back(fmt::format("Device fault vendor record: {} (code 0x{:x}, data 0x{:x})",
				vendor.Description.empty() ? std::string("no description") : vendor.Description, vendor.Code, vendor.Data));
		}
		return lines;
	}

}
