/** @file
 * Virtual Memory Map builder for Samsung SM-P350 (APQ8016).
 *
 * Fixes the upstream stack-return UB (uses a static descriptor table so both
 * DEBUG and RELEASE builds work safely) and excludes HobOnlyNoCacheSetting
 * regions (Samsung TIMA/TZ/SMEM/ADSP) from the Cortex-A53 MMU map while still
 * reporting them as EfiReservedMemoryType HOBs to Windows.
 **/

#include <Library/ArmPlatformLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Configuration/DeviceMemoryMap.h>

STATIC ARM_MEMORY_REGION_DESCRIPTOR mVirtualMemoryTable[MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT];

STATIC
VOID
AddHob (
    IN PARM_MEMORY_REGION_DESCRIPTOR_EX Desc
    )
{
    BuildResourceDescriptorHob (
        Desc->ResourceType,
        Desc->ResourceAttribute,
        Desc->Address,
        Desc->Length
    );

    if (Desc->ResourceType == EFI_RESOURCE_SYSTEM_MEMORY ||
        Desc->MemoryType == EfiReservedMemoryType ||
        Desc->MemoryType == EfiBootServicesCode ||
        Desc->MemoryType == EfiRuntimeServicesData)
    {
        if (Desc->MemoryType != EfiConventionalMemory) {
            BuildMemoryAllocationHob (
                Desc->Address,
                Desc->Length,
                Desc->MemoryType
            );
        }
    }
}

VOID
ArmPlatformGetVirtualMemoryMap (
    IN ARM_MEMORY_REGION_DESCRIPTOR **VirtualMemoryMap
    )
{
    PARM_MEMORY_REGION_DESCRIPTOR_EX Desc = gDeviceMemoryDescriptorEx;
    UINTN                            Index = 0;

    ZeroMem (mVirtualMemoryTable, sizeof (mVirtualMemoryTable));

    while (Desc->Length != 0 && Desc->Address != (EFI_PHYSICAL_ADDRESS)0xFFFFFFFF) {
        switch (Desc->HobOption) {
            case AddMem:
            case AddDev:
                AddHob (Desc);
                break;

            case HobOnlyNoCacheSetting:
                /* Report to OS/UEFI memory map, but do NOT map in MMU (TZ/XPU safe). */
                AddHob (Desc);
                Desc++;
                continue;

            case NoHob:
            default:
                break;
        }

        ASSERT (Index < (MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT - 1));

        mVirtualMemoryTable[Index].PhysicalBase = Desc->Address;
        mVirtualMemoryTable[Index].VirtualBase  = Desc->Address;
        mVirtualMemoryTable[Index].Length       = Desc->Length;
        mVirtualMemoryTable[Index].Attributes   = Desc->ArmAttributes;

        Index++;
        Desc++;
    }

    /* Zero-filled terminator expected by ArmConfigureMmu() */
    ASSERT (Index < MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT);
    mVirtualMemoryTable[Index].PhysicalBase = 0;
    mVirtualMemoryTable[Index].VirtualBase  = 0;
    mVirtualMemoryTable[Index].Length       = 0;
    mVirtualMemoryTable[Index].Attributes   = (ARM_MEMORY_REGION_ATTRIBUTES)0;

    *VirtualMemoryMap = mVirtualMemoryTable;
}
