#include "stpch.h"
#include "Platform/Vulkan/VulkanDeviceFault.h"

#include <spdlog/fmt/fmt.h>

namespace Strata
{

	std::string GetVulkanFaultAddressTypeName(uint32_t type)
	{
		// The values of VkDeviceFaultAddressTypeEXT (VK_EXT_device_fault, version 2).
		switch (type)
		{
			case 0: return "no address";
			case 1: return "read of an invalid address";
			case 2: return "write to an invalid address";
			case 3: return "execution of an invalid address";
			case 4: return "instruction pointer (fault unknown)";
			case 5: return "instruction pointer of an invalid instruction";
			case 6: return "instruction pointer of the fault";
			default: return fmt::format("type {}", type);
		}
	}

	std::vector<std::string> FormatVulkanDeviceFault(const VulkanDeviceFault& fault)
	{
		std::vector<std::string> lines;
		lines.push_back(fmt::format("Device fault: {} ({} addresses, {} vendor records, a vendor dump of {} bytes)",
			fault.Description.empty() ? std::string("no description") : fault.Description, fault.Addresses.size(), fault.VendorInfos.size(),
			fault.VendorBinaryBytes));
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
