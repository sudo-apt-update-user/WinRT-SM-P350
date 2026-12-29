#include <Library/IoLib.h>
#include "MMCHS.h"
#include "sdhci_msm.h"

STATIC struct mmc_device* PlatformCallbackInitSlot (struct mmc_config_data *config)
{
  EFI_STATUS    Status;
  BIO_INSTANCE  *Instance;
  
  // initialize MMC device
  struct mmc_device *dev = mmc_init (config);
  if (dev == NULL) {
    return NULL;
  }

  // allocate instance
  Status = BioInstanceContructor (&Instance);
  if (EFI_ERROR(Status)) {
    return dev;
  }

  // Set data
  Instance->MmcDev               = dev;
  Instance->BlockMedia.BlockSize = dev->card.block_size;
  Instance->BlockMedia.LastBlock = dev->card.capacity/Instance->BlockMedia.BlockSize - 1;

  // Give every device a slighty different GUID
  Instance->DevicePath.Mmc.Guid.Data4[7] = config->slot;

  // Register for ExitBS event
  Status = gBS->CreateEventEx(
      EVT_NOTIFY_SIGNAL, TPL_NOTIFY, MMCHSExitBsUninit, (VOID *)Instance,
      &gEfiEventExitBootServicesGuid, &Instance->ExitBsEvent);
  ASSERT_EFI_ERROR(Status);

  // Publish BlockIO
  Status = gBS->InstallMultipleProtocolInterfaces (
              &Instance->Handle,
              &gEfiBlockIoProtocolGuid,    &Instance->BlockIo,
              &gEfiDevicePathProtocolGuid, &Instance->DevicePath,
              NULL
              );
  ASSERT_EFI_ERROR(Status);

#ifdef SM_P350_CPU1_SDCC_TRACE
  if (config != NULL && config->slot == 0x1) {
    extern VOID SmP350RecordGptForTracer (IN EFI_BLOCK_IO_PROTOCOL *BlockIo);
    SmP350RecordGptForTracer (&Instance->BlockIo);
  }
#endif

  return dev;
}

STATIC BIO_INSTANCE mBioTemplate = {
  BIO_INSTANCE_SIGNATURE,
  NULL, // Handle
  { // BlockIo
    EFI_BLOCK_IO_INTERFACE_REVISION,   // Revision
    NULL,                              // *Media
    MMCHSReset,                        // Reset
    MMCHSReadBlocks,                   // ReadBlocks
    MMCHSWriteBlocks,                  // WriteBlocks
    MMCHSFlushBlocks                   // FlushBlocks
  },
  { // BlockMedia
    BIO_INSTANCE_SIGNATURE,                   // MediaId
    FALSE,                                    // RemovableMedia
    TRUE,                                     // MediaPresent
    FALSE,                                    // LogicalPartition
    FALSE,                                    // ReadOnly
    FALSE,                                    // WriteCaching
    0,                                        // BlockSize
    4,                                        // IoAlign
    0,                                        // Pad
    0                                         // LastBlock
  },
    {
        // DevicePath
        {
            {
                HARDWARE_DEVICE_PATH,
                HW_VENDOR_DP,
                {(UINT8)(sizeof(VENDOR_DEVICE_PATH)),
                 (UINT8)((sizeof(VENDOR_DEVICE_PATH)) >> 8)},
            },
            // Hardware Device Path for Bio
            EFI_CALLER_ID_GUID // Use the driver's GUID
        },

        {
            END_DEVICE_PATH_TYPE,
            END_ENTIRE_DEVICE_PATH_SUBTYPE,
            {sizeof(EFI_DEVICE_PATH_PROTOCOL), 0},
        },
    },
    NULL, // MMCDev
    NULL, // ExitBS Event
};

/*
 * Function: mmc_write
 * Arg     : Data address on card, data length, i/p buffer
 * Return  : 0 on Success, non zero on failure
 * Flow    : Write the data from in to the card
 */
STATIC UINT32 mmc_write(BIO_INSTANCE *Instance, UINT64 data_addr, UINT32 data_len, VOID *in)
{
  UINT32 val = 0;
  UINT32 block_size = 0;
  UINT32 write_size = SDHCI_ADMA_MAX_TRANS_SZ;
  UINT8 *sptr = (UINT8 *)in;

  block_size = Instance->BlockMedia.BlockSize;

  ASSERT(!(data_addr % block_size));

  if (data_len % block_size)
    data_len = ROUNDUP(data_len, block_size);

  /*
  * Flush the cache before handing over the data to
  * storage driver
  */
  arch_clean_invalidate_cache_range((addr_t)in, data_len);

  /* TODO: This function is aware of max data that can be
  * tranferred using sdhci adma mode, need to have a cleaner
  * implementation to keep this function independent of sdhci
  * limitations
  */
  while (data_len > write_size) {
    val = mmc_sdhci_write(Instance->MmcDev, (VOID *)sptr, (data_addr / block_size), (write_size / block_size));
    if (val)
    {
      DEBUG((EFI_D_ERROR, "Failed Writing block @ %x\n",(UINTN)(data_addr / block_size)));
      return val;
    }
    sptr += write_size;
    data_addr += write_size;
    data_len -= write_size;
  }

  if (data_len)
    val = mmc_sdhci_write(Instance->MmcDev, (VOID *)sptr, (data_addr / block_size), (data_len / block_size));

  if (val)
    DEBUG((EFI_D_ERROR, "Failed Writing block @ %x\n",(UINTN)(data_addr / block_size)));

  return val;
}

/*
 * Function: mmc_read
 * Arg     : Data address on card, o/p buffer & data length
 * Return  : 0 on Success, non zero on failure
 * Flow    : Read data from the card to out
 */
STATIC UINT32 mmc_read(BIO_INSTANCE *Instance, UINT64 data_addr, UINT32 *out, UINT32 data_len)
{
  UINT32 ret = 0;
  UINT32 block_size;
  UINT32 read_size = SDHCI_ADMA_MAX_TRANS_SZ;
  UINT8 *sptr = (UINT8 *)out;

  block_size = Instance->BlockMedia.BlockSize;

  ASSERT(!(data_addr % block_size));
  ASSERT(!(data_len % block_size));

  /*
  * dma onto write back memory is unsafe/nonportable,
  * but callers to this routine normally provide
  * write back buffers. Invalidate cache
  * before read data from mmc.
  */
  arch_clean_invalidate_cache_range((addr_t)(out), data_len);

  /* TODO: This function is aware of max data that can be
  * tranferred using sdhci adma mode, need to have a cleaner
  * implementation to keep this function independent of sdhci
  * limitations
  */
  while (data_len > read_size) {
    ret = mmc_sdhci_read(Instance->MmcDev, (VOID *)sptr, (data_addr / block_size), (read_size / block_size));
    if (ret)
    {
      DEBUG((EFI_D_ERROR, "Failed Reading block @ %x\n",(UINTN) (data_addr / block_size)));
      return ret;
    }
    sptr += read_size;
    data_addr += read_size;
    data_len -= read_size;
  }

  if (data_len)
    ret = mmc_sdhci_read(Instance->MmcDev, (VOID *)sptr, (data_addr / block_size), (data_len / block_size));

  if (ret)
    DEBUG((EFI_D_ERROR, "Failed Reading block @ %x\n",(UINTN) (data_addr / block_size)));

  return ret;
}

EFI_STATUS
EFIAPI
MMCHSReset (
  IN EFI_BLOCK_IO_PROTOCOL          *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MMCHSReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL          *This,
  IN UINT32                         MediaId,
  IN EFI_LBA                        Lba,
  IN UINTN                          BufferSize,
  OUT VOID                          *Buffer
  )
{
  BIO_INSTANCE              *Instance;
  EFI_BLOCK_IO_MEDIA        *Media;
  EFI_TPL                   OldTpl;
  UINTN                     BlockSize;
  UINTN                     RC;

  Instance  = BIO_INSTANCE_FROM_BLOCKIO_THIS(This);
  Media     = &Instance->BlockMedia;
  BlockSize = Media->BlockSize;

  if (MediaId != Media->MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if (Lba > Media->LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Lba + (BufferSize / BlockSize) - 1) > Media->LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  if (BufferSize % BlockSize != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  OldTpl = gBS->RaiseTPL(TPL_NOTIFY);
  RC     = mmc_read(Instance, (UINT64)Lba * BlockSize, Buffer, BufferSize);
  gBS->RestoreTPL(OldTpl);

  if (RC == 0)
    return EFI_SUCCESS;
  else
    return EFI_DEVICE_ERROR;
}

EFI_STATUS
EFIAPI
MMCHSWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL          *This,
  IN UINT32                         MediaId,
  IN EFI_LBA                        Lba,
  IN UINTN                          BufferSize,
  IN VOID                           *Buffer
  )
{
  BIO_INSTANCE              *Instance;
  EFI_BLOCK_IO_MEDIA        *Media;
  UINTN                     BlockSize;
  UINTN                     RC;
  EFI_TPL                   OldTpl;

  Instance  = BIO_INSTANCE_FROM_BLOCKIO_THIS(This);
  Media     = &Instance->BlockMedia;
  BlockSize = Media->BlockSize;

  if (MediaId != Media->MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if (Lba > Media->LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Lba + (BufferSize / BlockSize) - 1) > Media->LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  if (BufferSize % BlockSize != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  OldTpl = gBS->RaiseTPL(TPL_NOTIFY);
  RC     = mmc_write(Instance, (UINT64)Lba * BlockSize, BufferSize, Buffer);
  gBS->RestoreTPL(OldTpl);

  if (RC == 0)
    return EFI_SUCCESS;
  else
    return EFI_DEVICE_ERROR;
}

EFI_STATUS
EFIAPI
MMCHSFlushBlocks(IN EFI_BLOCK_IO_PROTOCOL *This)
{
  // Nothing required
  return EFI_SUCCESS;
}

VOID EFIAPI MMCHSExitBsUninit(IN EFI_EVENT Event, IN VOID *Context)
{
  BIO_INSTANCE  *Instance;
  UINTN          GicDistBase;
  UINT32         NumIrq;
  UINT32         i;

  (VOID)Event;

  /*
   * IMPORTANT for Windows 8.1 RT (inbox sdbus.sys / PNP0D40):
   * 1. Do NOT call mmc_put_card_to_sleep() here! Leaving eMMC awake lets
   *    inbox sdbus.sys reset it cleanly with CMD0/CMD1 without a PMIC driver.
   * 2. Reset Qualcomm SDCC4 into clean PWRCTL-disabled generic SDHCI mode
   *    (matching U-Boot msm_sdhci.c) so sdbus.sys writes to RESET_ALL /
   *    POWER_CONTROL never deadlock waiting for a PWRCTL_CTL ack.
   * 3. EarlyQGic.c sets all GICv2 SPIs (32..NumIrq) to Edge-Triggered
   *    (GICD_ICFGR = 0xFFFFFFFF), which breaks Level-Triggered SPIs like
   *    SDC1 GSIV 155. Disable SPIs, clear pending/active SPIs, and restore
   *    SPI GICD_ICFGR to 0x00000000 (Level-Triggered) before OS handover.
   */
  Instance = (BIO_INSTANCE *)Context;
  if (Instance != NULL && Instance->MmcDev != NULL) {
    sdhci_msm_exit_bs_prepare(&Instance->MmcDev->host);
  }

  GicDistBase = (UINTN)PcdGet64(PcdGicDistributorBase);
  if (GicDistBase != 0) {
    NumIrq = ((MmioRead32(GicDistBase + 0x004) & 0x1FU) + 1U) * 32U;
    if (NumIrq > 1020U) {
      NumIrq = 1020U;
    }

    /* Disable SPIs 32..NumIrq before modifying GICD_ICFGR (ARM GICv2 requirement) */
    for (i = 32; i < NumIrq; i += 32) {
      MmioWrite32(GicDistBase + 0x180 + (i / 32U) * 4U, 0xFFFFFFFFU);
      MmioWrite32(GicDistBase + 0x280 + (i / 32U) * 4U, 0xFFFFFFFFU);
      MmioWrite32(GicDistBase + 0x380 + (i / 32U) * 4U, 0xFFFFFFFFU);
    }

    /* Restore all SPIs 32..NumIrq to Level-Triggered (0b00) */
    for (i = 32; i < NumIrq; i += 16) {
      MmioWrite32(GicDistBase + 0xC00 + (i / 16U) * 4U, 0x00000000U);
    }

    MemoryFence();
  }

#ifdef SM_P350_CPU1_SDCC_TRACE
  {
    extern VOID SmP350LaunchCpu1SdccTracer (VOID);
    SmP350LaunchCpu1SdccTracer ();
  }
#endif
}

EFI_STATUS
BioInstanceContructor (
  OUT BIO_INSTANCE** NewInstance
  )
{
  BIO_INSTANCE* Instance;

  Instance = AllocateCopyPool (sizeof(BIO_INSTANCE), &mBioTemplate);
  if (Instance == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Instance->BlockIo.Media = &Instance->BlockMedia;

  *NewInstance = Instance;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MMCHSInitialize (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_SYSTEM_TABLE   *SystemTable
  )
{
  // let the target register MMC devices
  LibQcomTargetMmcSdhciInit (PlatformCallbackInitSlot);

  return EFI_SUCCESS;
}
