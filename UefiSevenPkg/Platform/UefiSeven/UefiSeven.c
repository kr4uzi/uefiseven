/** @file

  Copyright (c) 2020, Seungjoo Kim
  Copyright (c) 2016, Dawid Ciecierski

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include "UefiSeven.h"
#include "Display.h"
#include "Util.h"
#include "Filesystem.h"
#include "Int10hHandler.h"
#include "Version.h"
#include <Guid/GlobalVariable.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Protocol/PciIo.h>


/**
  -----------------------------------------------------------------------------
  Variables.
  -----------------------------------------------------------------------------
**/


DISPLAY_INFO                mDisplayInfo;
EFI_HANDLE                  mUefiSevenImage       = NULL;
EFI_LOADED_IMAGE_PROTOCOL   *mUefiSevenImageInfo  = NULL;
BOOLEAN                     mVerboseMode          = FALSE;
BOOLEAN                     mSkipErrors           = FALSE;
BOOLEAN                     mForceFakeVesa        = FALSE;
FRAMEBUFFER_ABOVE_4G        mFramebufferAbove4g   = FramebufferPrompt;
BOOLEAN                     mLogToFile            = FALSE;
CHAR16                      *mEfiFilePath         = NULL;
EFI_FILE_HANDLE             mVolumeRoot           = NULL;
EFI_FILE_HANDLE             mLogFileHandle        = NULL;
// What the handler's record says. Leaving boot services can only reduce it.
VIDEO_PLAN                  mVideoPlan            = VideoNone;


STATIC_ASSERT (sizeof (VBE_INFO) + sizeof (VBE_MODE_INFO) == VBE_RECORD_OFFSET, "Wrong record offset");
STATIC_ASSERT (sizeof (INT10H_HANDLER) > VBE_ENTRY_OFFSET + EDID_BLOCK_SIZE, "Missing INT 10h code");
STATIC_ASSERT (sizeof (INT10H_HANDLER) <= EFI_PAGE_SIZE, "Handler must fit in one low memory page");
STATIC_ASSERT (sizeof (VBE_RECORD) == 16, "Record must fill the area at 0040:00F0");
STATIC_ASSERT (OFFSET_OF (VBE_RECORD, Flags) == 12, "Record differs from Int10hHandler.asm");


// The intra-application communication area of the BIOS data area,
// 0040:00F0. It holds the VBE_RECORD only if the handler is in the video
// ROM area, which is write-protected when boot services end. Page zero
// stays writable and Windows copies it together with the INT 10h vector.
// That nothing else uses these bytes is an assumption.
#define BDA_VBE_RECORD      0x4F0
#define BDA_VBE_RECORD_FAR  0x004000F0

// The current video mode of the BIOS data area, 0040:0049. The handler
// stores 12h there. Until then it holds the conventional value for a mode
// without a legacy BIOS number, such as the firmware's linear mode.
#define BDA_VIDEO_MODE   0x449
#define VIDEO_MODE_NONE  0xFF

// Windows runs INT 10h code on a copy of low memory that holds 0x90000 to
// 0x9FFFF, but nothing between the BIOS data area and that range.
#define HANDLER_PAGE_FIRST  0x90000
#define HANDLER_PAGE_LAST   0x9F000

// Bytes from the GOP base to the end of the matching PCI aperture, and
// the base that this was checked for.
STATIC UINT64                mLegacyVgaBytes;
STATIC EFI_PHYSICAL_ADDRESS  mVgaBase;

// Shown through PrintError, which formats into DEBUG_MESSAGE_LENGTH characters.
STATIC CONST CHAR16  mAbove4gPrompt[] =
  L"Display framebuffer above 4 GiB\n"
  L"\n"
  L"The firmware has placed the display framebuffer at a memory address above\n"
  L"4 GiB. This is about the address, not the amount of RAM or video memory.\n"
  L"The display support built into Windows 7 cannot use such a framebuffer.\n"
  L"\n"
  L"Recommended: turn off \"Above 4G Decoding\" (also called \"Above 4G MMIO\")\n"
  L"in the firmware setup.\n"
  L"\n"
  L"  S  Shut down, so that you can change the firmware setting\n"
  L"  C  Continue. Windows starts with no picture until a graphics driver\n"
  L"     from the GPU vendor is loaded. To skip this prompt, set\n"
  L"     framebuffer_above_4g=continue in UefiSeven.ini.\n";

STATIC_ASSERT (ARRAY_SIZE (mAbove4gPrompt) <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");


/** Check the existing route without enabling any PCI resources. Firmware
    reports host addresses here, including for 64-bit BARs. GOP can start
    inside the framebuffer aperture, not necessarily at BAR 0. **/
STATIC
BOOLEAN
HasLegacyVgaRoute (
  IN EFI_PCI_IO_PROTOCOL  *Pci
  )
{
  UINT64                             Attributes;
  UINT8                              Bar;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Range;
  UINT64                             Offset;

  if (EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationGet, 0, &Attributes)) ||
      ((Attributes & EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY) == 0) ||
      ((Attributes & (EFI_PCI_IO_ATTRIBUTE_VGA_IO | EFI_PCI_IO_ATTRIBUTE_VGA_IO_16)) == 0)) {
    return FALSE;
  }

  for (Bar = 0; Bar < PCI_MAX_BAR; Bar++) {
    if (EFI_ERROR (Pci->GetBarAttributes (Pci, Bar, NULL, (VOID **)&Range))) {
      continue;
    }
    if (Range == NULL) {
      return FALSE;
    }
    if ((Range->Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR) &&
        (Range->Len == sizeof (*Range) - 3) && (Range->ResType == ACPI_ADDRESS_SPACE_TYPE_MEM) &&
        (Range->AddrRangeMin <= mDisplayInfo.FrameBufferBase) &&
        (Range->AddrLen != 0) && (Range->AddrLen - 1 <= MAX_UINT64 - Range->AddrRangeMin)) {
      Offset = mDisplayInfo.FrameBufferBase - Range->AddrRangeMin;
      if ((Offset < Range->AddrLen) && (mDisplayInfo.FrameBufferSize <= Range->AddrLen - Offset)) {
        mLegacyVgaBytes = Range->AddrLen - Offset;
        FreePool (Range);
        return TRUE;
      }
    }
    FreePool (Range);
  }
  return FALSE;
}


/** Decide whether the handler may program mode 12h through the standard
    VGA ports. Legacy ports are global. Require exactly one I/O decoder
    even if the second adapter is a legacy VGA device or uses a different
    framebuffer. **/
STATIC
BOOLEAN
IsVgaCompatible (
  VOID
  )
{
  EFI_HANDLE           *Handles;
  EFI_PCI_IO_PROTOCOL  *Pci;
  PCI_TYPE00           Device;
  UINTN                Count;
  UINTN                Index;
  BOOLEAN              Found;

  mVgaBase = mDisplayInfo.FrameBufferBase;
  mLegacyVgaBytes = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }
  Found = FALSE;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) ||
        EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, sizeof (Device) / sizeof (UINT32), &Device))) {
      Found = FALSE;
      break;
    }
    if ((!IS_CLASS2 (&Device, PCI_CLASS_DISPLAY, PCI_CLASS_DISPLAY_VGA) && !IS_PCI_OLD_VGA (&Device)) ||
        ((Device.Hdr.Command & EFI_PCI_COMMAND_IO_SPACE) == 0)) {
      continue;
    }
    if (Found || !IS_PCI_VGA (&Device) ||
        ((Device.Hdr.HeaderType & HEADER_LAYOUT_CODE) != HEADER_TYPE_DEVICE) ||
        ((Device.Hdr.Command & EFI_PCI_COMMAND_MEMORY_SPACE) == 0) ||
        !HasLegacyVgaRoute (Pci)) {
      Found = FALSE;
      break;
    }
    Found = TRUE;
  }
  FreePool (Handles);
  return Found;
}


/** The display policy. Mode 12h is a one-way switch, so it is armed only
    if the linear mode cannot be offered. **/
VIDEO_PLAN
DecideVideo (
  IN BOOLEAN               LinearBelow4G,
  IN BOOLEAN               VgaCompatible,
  IN FRAMEBUFFER_ABOVE_4G  Choice
  )
{
  if (LinearBelow4G) {
    return VideoLinear;
  }
  if (VgaCompatible) {
    return VideoMode12h;
  }
  switch (Choice) {
    case FramebufferContinue:
      return VideoNone;
    default:
      return VideoAsk;
  }
}


FRAMEBUFFER_ABOVE_4G
ParseFramebufferAbove4g (
  IN CONST CHAR8  *Value
  )
{
  if ((Value != NULL) && (AsciiStrCmp (Value, "continue") == 0)) {
    return FramebufferContinue;
  }
  return FramebufferPrompt;
}


STATIC
CHAR16
WaitForKey (
  VOID
  )
{
  EFI_INPUT_KEY  Key = { 0, 0 };
  UINTN          EventIndex;

  gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex);
  gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  return Key.UnicodeChar;
}


/** Explain the high framebuffer and return the user's choice. Shutting
    down does not return. **/
STATIC
FRAMEBUFFER_ABOVE_4G
AskFramebufferAbove4g (
  VOID
  )
{
  PrintError (L"%s", mAbove4gPrompt);
  gST->ConIn->Reset (gST->ConIn, FALSE);
  while (TRUE) {
    switch (WaitForKey ()) {
      case L's':
      case L'S':
        gST->RuntimeServices->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
        break;
      case L'c':
      case L'C':
        return FramebufferContinue;
    }
  }
}


/** Collect the facts for DecideVideo and ask the user if it says so. **/
EFI_STATUS
PlanVideo (
  OUT VIDEO_PLAN  *Plan
  )
{
  BOOLEAN  Linear;
  BOOLEAN  Vga;

  // Console activity since selection can have changed the physical surface.
  if (!ReadGopMode (mDisplayInfo.GOP) || !GopFrameFits (MAX_UINT64)) {
    return EFI_UNSUPPORTED;
  }
  Linear = CanDescribeVbeMode ();
  // The PCI bus is examined only if mode 12h would be armed.
  Vga    = !Linear && IsVgaCompatible ();
  *Plan  = DecideVideo (Linear, Vga, mFramebufferAbove4g);
  if (*Plan == VideoAsk) {
    *Plan = DecideVideo (Linear, Vga, AskFramebufferAbove4g ());
  }
  return EFI_SUCCESS;
}


/** Build the complete handler before touching its real-mode destination.
    Far pointers are relative to Target, independent of the staging buffer.
    The image does not describe the display. Whatever can change until
    ExitBootServices comes from the VBE_RECORD, which the handler adds to
    its answers. The record is still empty here. **/
EFI_STATUS
BuildVbeImage (
  OUT UINT8                 *Image,
  IN  UINTN                 Capacity,
  IN  EFI_PHYSICAL_ADDRESS  Target,
  IN  VIDEO_PLAN            Plan
  )
{
  UINT32                Segment;
  VBE_INFO              *VbeInfoFull;
  VBE_INFO_BASE         *VbeInfo;
  VBE_MODE_INFO         *Mode;
  UINT8                 *BufferPtr;

  if ((Image == NULL) || (Capacity < sizeof (INT10H_HANDLER)) ||
      (Target < EFI_PAGE_SIZE) || ((Target & 0xF) != 0) ||
      (Target > 0x100000 - sizeof (INT10H_HANDLER))) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Get basic video hardware information first.
  //
  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintError (L"No display adapters were found, unable to fill in VESA information\n");
    return EFI_NOT_FOUND;
  }

  // Never describe a surface that changed after the plan was made.
  if ((Plan == VideoLinear) && !(ReadGopMode (mDisplayInfo.GOP) && CanDescribeVbeMode ())) {
    return EFI_UNSUPPORTED;
  }

  //
  // VESA general information.
  //
  // The assembly reserves these two blocks with NOPs, not zeroes.
  Segment = (UINT32)Target << 12;
  CopyMem (Image, INT10H_HANDLER, sizeof (INT10H_HANDLER));
  CopyVbeEdid (Image + sizeof (INT10H_HANDLER) - EDID_BLOCK_SIZE);
  *(UINT32 *)(Image + VBE_RECORD_POINTER_OFFSET) =
    (Target == VGA_ROM_ADDRESS) ? BDA_VBE_RECORD_FAR : (Segment | VBE_RECORD_OFFSET);
  VbeInfoFull = (VBE_INFO *)Image;
  ZeroMem (VbeInfoFull, sizeof (*VbeInfoFull));
  VbeInfo   = &VbeInfoFull->Base;
  BufferPtr = VbeInfoFull->Buffer;
  CopyMem (VbeInfo->Signature, "VESA", 4);
  VbeInfo->VesaVersion                  = 0x0300;
  VbeInfo->OemNameAddress               = Segment | (UINT16)(BufferPtr - Image);
  CopyMem (BufferPtr, VENDOR_NAME, sizeof (VENDOR_NAME));
  BufferPtr += sizeof (VENDOR_NAME);
  VbeInfo->Capabilities                 = BIT0;     // DAC width supports 8-bit color mode
  *(UINT16 *)BufferPtr = 0x00F1;   // mode number
  BufferPtr += 2;
  // An empty list. The handler steps back to the number to offer the mode.
  VbeInfo->ModeListAddress              = Segment | (UINT16)(BufferPtr - Image);
  *(UINT16 *)BufferPtr = 0xFFFF;   // mode list terminator
  BufferPtr += 2;
  VbeInfo->OemSoftwareVersion           = 0x0000;
  VbeInfo->VendorNameAddress            = Segment | (UINT16)(BufferPtr - Image);
  CopyMem (BufferPtr, VENDOR_NAME, sizeof (VENDOR_NAME));
  BufferPtr += sizeof (VENDOR_NAME);
  VbeInfo->ProductNameAddress           = Segment | (UINT16)(BufferPtr - Image);
  CopyMem (BufferPtr, PRODUCT_NAME, sizeof (PRODUCT_NAME));
  BufferPtr += sizeof (PRODUCT_NAME);
  VbeInfo->ProductRevAddress            = Segment | (UINT16)(BufferPtr - Image);
  CopyMem (BufferPtr, PRODUCT_REVISION, sizeof (PRODUCT_REVISION));
  BufferPtr += sizeof (PRODUCT_REVISION);

  //
  // The linear mode without its geometry, framebuffer and color order.
  //
  Mode = (VBE_MODE_INFO *)(VbeInfoFull + 1);
  ZeroMem (Mode, sizeof (*Mode));
  // Supported, color, graphics, non-VGA compatible, linear framebuffer only.
  Mode->ModeAttr               = BIT7 | BIT6 | BIT5 | BIT4 | BIT3 | BIT1 | BIT0;
  Mode->CharCellWidth          = 8;
  Mode->CharCellHeight         = 16;
  Mode->NumBanks               = 1;
  Mode->NumPlanes              = 1;
  Mode->MemoryModel            = 6; // Direct color
  Mode->DirectColorModeInfo    = BIT1;
  Mode->BitsPerPixel           = 32;
  Mode->RedMaskSizeLinear      = 8;
  Mode->GreenMaskSizeLinear    = 8;
  Mode->BlueMaskSizeLinear     = 8;
  Mode->ReservedMaskSizeLinear = 8;
  Mode->GreenMaskPosLinear     = 8;
  Mode->ReservedMaskPosLinear  = 24;
  Mode->Vbe3                   = 1;

  // Legacy clients may use the original direct-color fields for linear modes.
  CopyMem (&Mode->RedMaskSize, &Mode->RedMaskSizeLinear, 8);
  return EFI_SUCCESS;
}


/** Describe mDisplayInfo for the handler as far as Plan allows. A record
    without the linear mode carries no geometry, so that no stale physical
    address is published. Also runs at ExitBootServices and must not call
    EFI services. **/
VOID
BuildVbeRecord (
  OUT VBE_RECORD  *Destination,
  IN  VIDEO_PLAN  Plan
  )
{
  VBE_RECORD  Record;
  UINTN       Index;

  ZeroMem (&Record, sizeof (Record));
  if (Plan == VideoLinear) {
    Record.Width            = (UINT16)mDisplayInfo.HorizontalResolution;
    Record.Height           = (UINT16)mDisplayInfo.VerticalResolution;
    Record.BytesPerScanLine = (UINT16)(mDisplayInfo.PixelsPerScanLine * 4);
    Record.LfbAddress       = (UINT32)mDisplayInfo.FrameBufferBase;
    Record.VideoMem64K      = (UINT16)MIN (((UINT64)mDisplayInfo.FrameBufferSize - 1) / 65536 + 1, MAX_UINT16);
    Record.Flags            = VBE_RECORD_MODE;
    if (mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
      Record.Flags |= VBE_RECORD_BGR;
    }
  } else if (Plan == VideoMode12h) {
    Record.Flags = VBE_RECORD_MODE_12H;
  }

  Record.Check = VBE_RECORD_SUM;
  for (Index = 0; Index < OFFSET_OF (VBE_RECORD, Check); Index++) {
    Record.Check -= ((UINT8 *)&Record)[Index];
  }
  CopyMem (Destination, &Record, sizeof (Record));
}


/** A loader can select a different GOP mode after StartImage, so the record
    is written again when boot services end. Context is the record that the
    handler reads. Do not call GOP methods, log or allocate memory here. **/
VOID
EFIAPI
RefreshVbeRecord (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  BOOLEAN  Linear;

  // Nobody can be asked here, so the plan made before the launch stands.
  // A mode that was not offered stays away, even if the loader has moved
  // the framebuffer below 4 GiB.
  Linear = ReadGopMode (mDisplayInfo.GOP) && CanDescribeVbeMode ();
  // VGA may still be usable after a change to a pixel mask mode, but not
  // once the surface has left the PCI range that was checked.
  if (((mVideoPlan == VideoLinear) && !Linear) ||
      ((mVideoPlan == VideoMode12h) &&
       ((mVgaBase != mDisplayInfo.FrameBufferBase) ||
        (mDisplayInfo.PixelFormat >= PixelBltOnly) || (mDisplayInfo.FrameBufferSize == 0) ||
        (mDisplayInfo.FrameBufferSize > mLegacyVgaBytes)))) {
    mVideoPlan = VideoNone;
  }
  BuildVbeRecord ((VBE_RECORD *)Context, mVideoPlan);
}


/** Reserve the handler's page across ExitBootServices, where the INT 10h
    emulator of Windows can see it. **/
EFI_STATUS
ReserveHandlerPage (
  OUT EFI_PHYSICAL_ADDRESS  *Page
  )
{
  EFI_PHYSICAL_ADDRESS  Address;

  // AllocateMaxAddress need not return the highest free page, so each page
  // is requested by its address. Firmware has placed the page at the top
  // so far, hence that order.
  for (Address = HANDLER_PAGE_LAST; Address >= HANDLER_PAGE_FIRST; Address -= EFI_PAGE_SIZE) {
    *Page = Address;
    if (!EFI_ERROR (gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, 1, Page))) {
      return EFI_SUCCESS;
    }
  }
  return EFI_NOT_FOUND;
}


/** Leave firmware vectors alone unless the known video ROM location
    contains a placeholder. Never dereference an unknown destination. **/
STATIC
BOOLEAN
HasVideoHandler (
  IN IVT_ENTRY  Entry
  )
{
  UINTN  Address;
  UINT8  Opcode;

  Address = (Entry.Segment << 4) + Entry.Offset;
  if ((Address < VGA_ROM_ADDRESS) || (Address >= VGA_ROM_ADDRESS + VGA_ROM_SIZE)) {
    return Address != 0;
  }
  Opcode = *(UINT8 *)Address;
  return (Opcode != 0) && (Opcode != 0xFF);
}


/** Write, then compare with what memory holds afterwards. Firmware can
    leave a write-protected range cached. The processor would then answer
    the read from its own copy of a write that never reached memory, so
    the cache lines are written back and dropped before the comparison. **/
STATIC
BOOLEAN
WriteAndVerify (
  OUT VOID        *Destination,
  IN  CONST VOID  *Source,
  IN  UINTN       Length
  )
{
  CopyMem (Destination, Source, Length);
  WriteBackInvalidateDataCacheRange (Destination, Length);
  return (BOOLEAN)(CompareMem (Destination, Source, Length) == 0);
}


/**
  Makes a legacy memory area writable or protects it against writes.

  Only the firmware knows how the chipset protects the area, so only its
  legacy region protocols are used. Their status is not relied upon. The
  outcome is probed at StartAddress instead.

  @param[in] StartAddress   Where the memory area begins.
  @param[in] Length         Number of bytes from StartAddress.
  @param[in] Operation      Whether the area is to be locked or unlocked.

  @retval EFI_SUCCESS             The area is in the requested state.
  @retval EFI_INVALID_PARAMETER   No area or no known operation was given.
  @retval EFI_UNSUPPORTED         No legacy region protocol brought the
                                  area into the requested state.

**/
EFI_STATUS
EnsureMemoryLock (
  IN  EFI_PHYSICAL_ADDRESS    StartAddress,
  IN  UINT32                  Length,
  IN  MEMORY_LOCK_OPERATION   Operation
  )
{
  BOOLEAN                       Writable;
  UINT32                        Granularity;
  EFI_LEGACY_REGION_PROTOCOL    *LegacyRegion;
  EFI_LEGACY_REGION2_PROTOCOL   *LegacyRegion2;

  if ((StartAddress == 0) || (Length == 0) || ((Operation != LOCK) && (Operation != UNLOCK))) {
    return EFI_INVALID_PARAMETER;
  }

  Writable = (BOOLEAN)(Operation == UNLOCK);
  if (CanWriteAtAddress (StartAddress) == Writable) {
    return EFI_SUCCESS;
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiLegacyRegionProtocolGuid, NULL, (VOID **)&LegacyRegion))) {
    PrintDebug (L"Using EfiLegacyRegionProtocol to %s %Lx\n", Writable ? L"unlock" : L"lock", StartAddress);
    if (Writable) {
      LegacyRegion->UnLock (LegacyRegion, (UINT32)StartAddress, Length, &Granularity);
    } else {
      LegacyRegion->Lock (LegacyRegion, (UINT32)StartAddress, Length, &Granularity);
    }
    if (CanWriteAtAddress (StartAddress) == Writable) {
      return EFI_SUCCESS;
    }
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiLegacyRegion2ProtocolGuid, NULL, (VOID **)&LegacyRegion2))) {
    PrintDebug (L"Using EfiLegacyRegion2Protocol to %s %Lx\n", Writable ? L"unlock" : L"lock", StartAddress);
    if (Writable) {
      LegacyRegion2->UnLock (LegacyRegion2, (UINT32)StartAddress, Length, &Granularity);
    } else {
      LegacyRegion2->Lock (LegacyRegion2, (UINT32)StartAddress, Length, &Granularity);
    }
    if (CanWriteAtAddress (StartAddress) == Writable) {
      return EFI_SUCCESS;
    }
  }

  PrintDebug (L"Unable to %s memory at %Lx\n", Writable ? L"unlock" : L"lock", StartAddress);
  return EFI_UNSUPPORTED;
}


/**
  Checks whether a write to a memory location changes memory.

  One byte is changed and put back. Both writes are verified against
  memory and not against the processor cache, see WriteAndVerify.

  @param[in] Address      The memory location to be checked.

  @retval TRUE            A write to the location reaches memory.
  @retval FALSE           A write to the location is ignored, or the
                          address cannot be used.

**/
BOOLEAN
CanWriteAtAddress (
  IN  EFI_PHYSICAL_ADDRESS  Address
  )
{
  UINT8    *Byte;
  UINT8    OldValue;
  UINT8    Probe;
  BOOLEAN  Written;
  BOOLEAN  Restored;

  if ((Address == 0) || (Address > MAX_UINTN)) {
    return FALSE;
  }

  Byte = (UINT8 *)(UINTN)Address;
  CopyMem (&OldValue, Byte, sizeof (OldValue));
  Probe = (UINT8)(OldValue ^ 1);
  Written = WriteAndVerify (Byte, &Probe, sizeof (Probe));
  Restored = WriteAndVerify (Byte, &OldValue, sizeof (OldValue));
  PrintDebug (L"Video region %Lx: write of %02x %a, previous %02x %a\n",
    Address, Probe, Written ? "kept" : "ignored", OldValue, Restored ? "in place" : "lost");
  return (BOOLEAN)(Written && Restored);
}


// What the video ROM area held before the handler was copied there.
typedef struct {
  BOOLEAN  Changed;
  BOOLEAN  WasWritable;
  UINT8    Bytes[sizeof (INT10H_HANDLER)];
} VIDEO_ROM_BACKUP;


/** Keep the bytes that the handler will replace and make the video ROM
    area writable. **/
STATIC
EFI_STATUS
OpenVideoRom (
  OUT VIDEO_ROM_BACKUP  *Backup
  )
{
  EFI_STATUS  Status;

  Backup->WasWritable = CanWriteAtAddress (VGA_ROM_ADDRESS);
  CopyMem (Backup->Bytes, (VOID *)(UINTN)VGA_ROM_ADDRESS, sizeof (Backup->Bytes));
  Status = EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, UNLOCK);
  Backup->Changed = (BOOLEAN)!EFI_ERROR (Status);
  return Status;
}


/** Put the video ROM area back as OpenVideoRom found it. Does nothing if
    the area was not opened or has been restored already. **/
STATIC
VOID
RestoreVideoRom (
  IN OUT VIDEO_ROM_BACKUP  *Backup
  )
{
  if (!Backup->Changed) {
    return;
  }
  Backup->Changed = FALSE;
  if (EFI_ERROR (EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, UNLOCK)) ||
      !WriteAndVerify ((VOID *)(UINTN)VGA_ROM_ADDRESS, Backup->Bytes, sizeof (Backup->Bytes))) {
    PrintError (L"Cannot restore the previous content of the video ROM area at %Lx\n", VGA_ROM_ADDRESS);
  }
  if (!Backup->WasWritable && EFI_ERROR (EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, LOCK))) {
    PrintError (L"Cannot write-protect the video ROM area at %Lx again\n", VGA_ROM_ADDRESS);
  }
}


/**
  Displays an animated logo. It has to be stored in a .bmp file
  whose filename (sans extension) has to match the runtime filename
  of UefiSeven. It must also reside in the same folder as UefiSeven.
  The image will be split into rectangular frames whose side
  is assumed to be equal to the shorter side of the image.

  Eg. if you run UefiSeven.efi and have UefiSeven.bmp in the same
  folder, and UefiSeven.bmp is a valid, 24bpp bmp image file of
  size 200x10000, 50 frames will be shown (top to bottom).

  @retval TRUE              Static logo was successfully retrieved
                            and displayed on screen.
  @retval FALSE             Either the required resource was not found
                            or was unable to switch to graphical output.

**/
BOOLEAN
ShowAnimatedLogo (
  VOID
  )
{
  EFI_STATUS  Status;
  CHAR16      *BmpFilePath = NULL;
  UINT8       *BmpFileContents;
  UINTN       BmpFileBytes;
  IMAGE       *WindowsFlag = NULL;

  if (mEfiFilePath == NULL) {
    return FALSE;
  }

  // Check if <MyName>.bmp exists
  Status = ChangeExtension (mEfiFilePath, L"bmp", (VOID **)&BmpFilePath);
  if (EFI_ERROR (Status) || (BmpFilePath == NULL) || !FileExists (mVolumeRoot, BmpFilePath)) {
    if (BmpFilePath != NULL) {
      FreePool (BmpFilePath);
    }
    return FALSE;
  }

  // Read file contents.
  Status = FileRead (mVolumeRoot, BmpFilePath, (VOID **)&BmpFileContents, &BmpFileBytes);
  FreePool (BmpFilePath);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }
  Status = BmpFileToImage (BmpFileContents, BmpFileBytes, (VOID **)&WindowsFlag);
  FreePool (BmpFileContents);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  // All fine, let's do some drawing.
  SwitchToGraphics (FALSE);
  ClearScreen ();
  AnimateImage (WindowsFlag);

  // Cleanup & return.
  DestroyImage (WindowsFlag);

  return TRUE;
}


VOID
EFIAPI
PrintFuncNameMessage (
  IN CONST  BOOLEAN   IsError,
  IN CONST  CHAR8     *FuncName,
  IN CONST  CHAR16    *FormatString,
  ...
  )
{
  VA_LIST   Marker;
  CHAR16    *Buffer;
  UINTN     BufferSize;
  CHAR8     *AsciiBuffer;
  UINTN     AsciiBufferSize;
  EFI_STATUS Status;

  if ((FuncName == NULL) || (FormatString == NULL) || !(IsError || mVerboseMode || mLogToFile)) {
    return;
  }

  //
  // Generate the main message.
  //
  BufferSize = DEBUG_MESSAGE_LENGTH * sizeof (CHAR16);
  Buffer = (CHAR16 *)AllocatePool (BufferSize);
  if (Buffer == NULL) {
    return;
  }
  VA_START (Marker, FormatString);
  UnicodeVSPrint (Buffer, BufferSize, FormatString, Marker);
  VA_END (Marker);

  if ((IsError || mVerboseMode) && (gST != NULL) && (gST->ConOut != NULL)) {
    //
    // Switch to text mode if needed.
    //
    SwitchToText (FALSE);

    //
    // Output using apropriate colors.
    //
    gST->ConOut->SetAttribute (gST->ConOut, EFI_DARKGRAY);
    AsciiPrint ("%.10a ", FuncName);
    gST->ConOut->SetAttribute (gST->ConOut, IsError ? EFI_YELLOW : EFI_LIGHTGRAY);
    gST->ConOut->OutputString (gST->ConOut, Buffer);

    //
    // Cleanup.
    //
    gST->ConOut->SetAttribute (gST->ConOut, EFI_LIGHTGRAY);
  }

  if (mLogToFile && (mLogFileHandle != NULL)) {
    AsciiBufferSize = AsciiStrLen (FuncName) + 2 + StrLen (Buffer) + 1;
    AsciiBuffer = AllocatePool (AsciiBufferSize);
    if (AsciiBuffer != NULL) {
      AsciiSPrint (AsciiBuffer, AsciiBufferSize, "%a: %s", FuncName, Buffer);
      Status = WriteLogEntry (mLogFileHandle, AsciiBuffer);
      FreePool (AsciiBuffer);
    } else {
      Status = EFI_OUT_OF_RESOURCES;
    }
    if (EFI_ERROR (Status)) {
      // Disable logging before reporting the problem to avoid recursion.
      mLogToFile = FALSE;
      if ((gST != NULL) && (gST->ConOut != NULL)) {
        Print (L"UefiSeven.log write failed (%r). Logging disabled.\n", Status);
      }
    }
  }

  FreePool (Buffer);
}


VOID
WaitForEnter (
  IN  BOOLEAN   PrintMessage
  )
{
  if (PrintMessage) {
    PrintDebug (L"Press Enter to continue\n");
  }

  gST->ConIn->Reset (gST->ConIn, FALSE);
  while (WaitForKey () != CHAR_CARRIAGE_RETURN) {
  }
}


VOID
WaitForEnterAndStall (
  IN  BOOLEAN   PrintMessage
  )
{
  WaitForEnter (PrintMessage);
  gBS->Stall (1000 * 1000); // 1 second
}


BOOLEAN
ReadConfig (
  VOID
  )
{
  EFI_STATUS  Status;
  CHAR16      *FilePath = NULL;
  UINT8       *FileContents;
  UINTN       FileBytes;
  VOID        *Context;
  UINTN       Num;
  CHAR8       *Value;

  if (mEfiFilePath == NULL) {
    return FALSE;
  }

  //
  // Preferred UefiSeven.ini, instead of bootx64.ini / bootmgfw.ini.
  //
  // Check if <MyName>.ini exists
  //Status = ChangeExtension (mEfiFilePath, L"ini", (VOID **)&FilePath);
  // Check if UefiSeven.ini exists
  Status = GetFilenameInSameDirectory (mEfiFilePath, L"UefiSeven.ini", (VOID **)&FilePath);

  if (EFI_ERROR (Status) || (FilePath == NULL) || !FileExists (mVolumeRoot, FilePath)) {
    if (FilePath != NULL) {
      FreePool (FilePath);
    }
    return FALSE;
  }

  // Read file contents.
  Status = FileRead (mVolumeRoot, FilePath, (VOID **)&FileContents, &FileBytes);
  FreePool (FilePath);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  Context = OpenIniFile (FileContents, FileBytes);
  if (Context == NULL) {
    FreePool (FileContents);
    return FALSE;
  }

  //
  // Check if we should skip warnings and prompts
  //
  Status          = GetDecimalUintnFromDataFile (Context, "config", "skiperrors", &Num);
  mSkipErrors     = (!EFI_ERROR (Status) && (Num == 1));

  //
  // Check if we should force fakevesa
  //
  Status          = GetDecimalUintnFromDataFile (Context, "config", "force_fakevesa", &Num);
  mForceFakeVesa  = (!EFI_ERROR (Status) && (Num == 1));

  //
  // Check what to do with a framebuffer above 4 GiB and no VGA
  //
  Status              = GetStringFromDataFile (Context, "config", "framebuffer_above_4g", &Value);
  mFramebufferAbove4g = ParseFramebufferAbove4g (EFI_ERROR (Status) ? NULL : Value);

  //
  // Check if we should run in verbose mode
  //
  Status          = GetDecimalUintnFromDataFile (Context, "config", "verbose", &Num);
  mVerboseMode    = (!EFI_ERROR (Status) && (Num == 1));

  //
  // Check if we should log to file
  //
  Status          = GetDecimalUintnFromDataFile (Context, "config", "logfile", &Num);
  mLogToFile      = (!EFI_ERROR (Status) && (Num == 1));

  CloseIniFile (Context);

  FreePool (FileContents);

  return TRUE;
}


/**
  The entry point for the application.

  @param[in] ImageHandle    The firmware allocated handle for the EFI image.
  @param[in] SystemTable    A pointer to the EFI System Table.

  @retval EFI_SUCCESS       VGA ROM shim has been installed successfully
                            or it was found not to be required.
  @retval other             Some error occured during execution.

**/
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_SYSTEM_TABLE   *SystemTable
  )
{
  EFI_PHYSICAL_ADDRESS    Target;
  UINT8                   Image[sizeof (INT10H_HANDLER)];
  IVT_ENTRY               OriginalEntry = { 0, 0 };
  BOOLEAN                 ReservedPage = FALSE;
  VIDEO_ROM_BACKUP        Rom;
  EFI_EVENT               ModeEvent = NULL;
  IVT_ENTRY               *IvtInt10hHandlerEntry;
  IVT_ENTRY               NewInt10hHandlerEntry;
  UINT8                   *VideoMode;
  UINT8                   OriginalVideoMode = 0;
  VBE_RECORD              *Record;
  VBE_RECORD              OriginalRecord;
  EFI_PHYSICAL_ADDRESS    IvtAddress;
  EFI_STATUS              Status;
  EFI_STATUS              IvtAllocationStatus;
  BOOLEAN                 InstalledHandler = FALSE;
  EFI_INPUT_KEY           Key;
  CHAR16                  *LaunchPath = NULL;
  CHAR16                  *LogFilePath = NULL;
  CHAR16                  *VerboseFilePath = NULL;
  CHAR16                  *SkipFilePath = NULL;
  CHAR16                  *FFVFilePath = NULL;
  EFI_FILE_IO_INTERFACE   *Volume;

  //
  // Hold an acquired page zero through Launch even if video setup fails.
  // On OVMF 2025.02, releasing it early can cause bootmgfw error 0xc000000d
  // with an empty INT 10h vector. Never free a firmware-owned page.
  //
  IvtAddress = IVT_ADDRESS;
  Rom.Changed = FALSE;
  IvtAllocationStatus = gBS->AllocatePages (AllocateAddress, EfiBootServicesCode, 1, &IvtAddress);

  //
  // Initialization.
  //
  mUefiSevenImage = ImageHandle;
  Status = gBS->HandleProtocol (mUefiSevenImage, &gEfiLoadedImageProtocolGuid, (VOID **)&mUefiSevenImageInfo);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to locate EFI_LOADED_IMAGE_PROTOCOL, aborting\n");
    goto Cleanup;
  }

  // Open volume where UefiSeven resides.
  Status = gBS->HandleProtocol (mUefiSevenImageInfo->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Volume);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to find simple file system protocol (error: %r)\n", Status);
    goto Cleanup;
  } else {
    PrintDebug (L"Found simple file system protocol\n");
  }
  Status = Volume->OpenVolume (Volume, &mVolumeRoot);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to open volume (error: %r)\n", Status);
    goto Cleanup;
  }

  mEfiFilePath = ConvertDevicePathToText (mUefiSevenImageInfo->FilePath, FALSE, FALSE);
  if ((mEfiFilePath == NULL) || (PathCleanUpDirectories (mEfiFilePath) == NULL)) {
    Status = EFI_NOT_FOUND;
    PrintError (L"Unable to locate self-path, aborting\n");
    goto Cleanup;
  }

  //
  // Read <config>.ini, fallback to check existence of old UefiSeven.* files.
  //
  if (!ReadConfig ()) {
    //
    // Check if we should skip warnings and prompts
    //
    Status = GetFilenameInSameDirectory (mEfiFilePath, L"UefiSeven.skiperrors", (VOID **)&SkipFilePath);
    if (!EFI_ERROR (Status)) {
      mSkipErrors = FileExists (mVolumeRoot, SkipFilePath);
      FreePool (SkipFilePath);
    }

    //
    // Check if we should force fakevesa
    //
    Status = GetFilenameInSameDirectory (mEfiFilePath, L"UefiSeven.force_fakevesa", (VOID **)&FFVFilePath);
    if (!EFI_ERROR (Status)) {
      mForceFakeVesa = FileExists (mVolumeRoot, FFVFilePath);
      FreePool (FFVFilePath);
    }

    //
    // Check if we should run in verbose mode
    //
    Status = GetFilenameInSameDirectory (mEfiFilePath, L"UefiSeven.verbose", (VOID **)&VerboseFilePath);
    if (!EFI_ERROR (Status)) {
      mVerboseMode = FileExists (mVolumeRoot, VerboseFilePath);
      FreePool (VerboseFilePath);
    }
  }

  if (mLogToFile) {
    mLogToFile = FALSE;
    Status = GetFilenameInSameDirectory (mEfiFilePath, L"UefiSeven.log", (VOID **)&LogFilePath);
    if (!EFI_ERROR (Status)) {
      Status = OpenLogFile (mVolumeRoot, LogFilePath, &mLogFileHandle);
      FreePool (LogFilePath);
    }
    if (EFI_ERROR (Status)) {
      PrintError (L"Cannot open UefiSeven.log next to the EFI loader (%r)\n", Status);
    } else {
      mLogToFile = TRUE;
    }
  }

  //
  // Check if we should run in verbose mode ('v' is pressed).
  //
  if (!mVerboseMode) {
    Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    if (!EFI_ERROR (Status) && (Key.UnicodeChar == L'v')) {
      mVerboseMode = TRUE;
    }
  }

  PrintDebug (L"UefiSeven %s\n", VERSION);
  if (mLogToFile || mVerboseMode) {
    EFI_GUID  Global = EFI_GLOBAL_VARIABLE;
    UINT8     Enabled;
    UINTN     Size = sizeof (Enabled);

    Status = gST->RuntimeServices->GetVariable (L"SecureBoot", &Global, NULL, &Size, &Enabled);
    if (!EFI_ERROR (Status) && (Size == sizeof (Enabled))) {
      PrintDebug (L"SecureBoot=%u\n", (UINT32)Enabled);
    }
  }

  if (mVerboseMode) {
    PrintDebug (L"You are running in verbose mode, press Enter to continue\n");
    WaitForEnter (FALSE);
  }

  //
  // Show animated logo.
  //
  //if (!mVerboseMode) {
  //  ShowAnimatedLogo ();
  //}

  //
  // Only install a handler if we own the IVT page. In particular, a
  // forced replacement must never release a firmware-owned allocation.
  //
  IvtInt10hHandlerEntry = (IVT_ENTRY *)(UINTN)IVT_ADDRESS + 0x10;
  OriginalEntry = *IvtInt10hHandlerEntry;
  VideoMode = (UINT8 *)(UINTN)IVT_ADDRESS + BDA_VIDEO_MODE;
  if ((!mForceFakeVesa || EFI_ERROR (IvtAllocationStatus)) && HasVideoHandler (OriginalEntry)) {
    PrintDebug (L"Preserving existing Int10h handler at %04x:%04x\n", OriginalEntry.Segment, OriginalEntry.Offset);
    goto Exit;
  }
  if (EFI_ERROR (IvtAllocationStatus)) {
    PrintError (L"Cannot claim IVT page (%r). Leaving video memory unchanged.\n", IvtAllocationStatus);
    goto Exit;
  }

  Status = PrepareVbeDisplay ();
  if (EFI_ERROR (Status)) {
    PrintError (L"No usable GOP framebuffer (%r). Skipping the video shim.\n", Status);
    goto Exit;
  }
  if (mVerboseMode || mLogToFile) {
    PrintVideoInfo ();
  }

  // A reserved page leaves the video ROM untouched on systems with free
  // low RAM.
  Status = ReserveHandlerPage (&Target);
  if (!EFI_ERROR (Status)) {
    ReservedPage = TRUE;
    Record = (VBE_RECORD *)(UINTN)(Target + VBE_RECORD_OFFSET);
    PrintDebug (L"Reserved a low memory page for Int10h at %Lx\n", Target);
  } else {
    Target = VGA_ROM_ADDRESS;
    Record = (VBE_RECORD *)((UINT8 *)(UINTN)IVT_ADDRESS + BDA_VBE_RECORD);
    PrintDebug (L"No low memory page (%r). Trying the fixed video ROM location.\n", Status);
  }
  Status = PlanVideo (&mVideoPlan);
  if (!EFI_ERROR (Status)) {
    Status = BuildVbeImage (Image, sizeof (Image), Target, mVideoPlan);
  }
  if (EFI_ERROR (Status)) {
    // The surface changed after selection. Release only the unused
    // handler page. The IVT allocation still has to survive Launch().
    if (ReservedPage) {
      gBS->FreePages (Target, 1);
      ReservedPage = FALSE;
    }
    PrintError (L"Cannot build VBE image (%r), leaving vector unchanged\n", Status);
    goto Exit;
  }
  PrintDebug (L"Video plan: %s\n",
    (mVideoPlan == VideoLinear) ? L"linear VBE mode" :
    (mVideoPlan == VideoMode12h) ? L"framebuffer above 4 GiB, no VBE modes, VGA mode 12h armed" :
    L"framebuffer above 4 GiB, no video modes");
  if (!ReservedPage && EFI_ERROR (OpenVideoRom (&Rom))) {
    PrintError (L"No low memory page or writable video ROM available\n");
    goto Exit;
  }

  // A launch that succeeds never returns here, so a failed installation
  // puts the video ROM area back at once.
  if (!WriteAndVerify ((VOID *)(UINTN)Target, Image, sizeof (Image))) {
    PrintError (L"Int10h image readback failed, leaving vector unchanged\n");
    RestoreVideoRom (&Rom);
    goto Exit;
  }
  if (!ReservedPage && EFI_ERROR (EnsureMemoryLock (Target, (UINT32)VGA_ROM_SIZE, LOCK))) {
    PrintDebug (L"Unable to lock VGA ROM memory at %Lx\n", Target);
  }

  // Nothing but the record changes from here on, even if the GOP mode does.
  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, RefreshVbeRecord,
                            Record, &ModeEvent);
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot track the final GOP mode (%r)\n", Status);
    RestoreVideoRom (&Rom);
    goto Exit;
  }

  NewInt10hHandlerEntry.Segment = (UINT16)(Target >> 4);
  NewInt10hHandlerEntry.Offset  = VBE_ENTRY_OFFSET;
  *IvtInt10hHandlerEntry = NewInt10hHandlerEntry;
  if (CompareMem (IvtInt10hHandlerEntry, &NewInt10hHandlerEntry, sizeof (IVT_ENTRY)) != 0) {
    *IvtInt10hHandlerEntry = OriginalEntry;
    PrintError (L"Int10h IVT readback failed\n");
    RestoreVideoRom (&Rom);
    // Without a handler, the record must not be written at ExitBootServices.
    gBS->CloseEvent (ModeEvent);
    ModeEvent = NULL;
    goto Exit;
  }
  InstalledHandler = TRUE;
  // Firmware can leave anything in the BIOS data area, including 12h.
  OriginalVideoMode = *VideoMode;
  *VideoMode = VIDEO_MODE_NONE;
  if (!ReservedPage) {
    OriginalRecord = *Record;
  }
  BuildVbeRecord (Record, mVideoPlan);
  PrintDebug (L"Int10h IVT entry modified to point at %04x:%04x\n",
    IvtInt10hHandlerEntry->Segment, IvtInt10hHandlerEntry->Offset);
  PrintDebug (L"Pre-boot Int10h sanity check success\n");

  Exit:

  //
  // Let LoadImage report the actual error. Opening the path separately
  // gives a misleading "missing" message for permission or media failures.
  //
  Status = ChangeExtension (mEfiFilePath, L"original.efi", (VOID **)&LaunchPath);
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot determine the original boot manager path (%r)\n", Status);
    goto Cleanup;
  }

  //
  // Make it possible to enter Windows Boot Manager.
  //
  if (!mVerboseMode) {
    Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    if (!EFI_ERROR (Status) && Key.ScanCode == SCAN_F8) {
      PrintError (L"F8 keypress detected, switching to text mode\n");
      PrintError (L"Press Enter to continue and then immediately press F8 again\n");
      WaitForEnterAndStall (FALSE);
    }
  } else {
    // For debug mode we should also detect F8 and then wait a little
    // to allow user to fill key buffer with F8 in time but this
    // waiting will be done by the Lauch method.
  }

  Status = Launch (LaunchPath, mVerboseMode ? &WaitForEnterAndStall : NULL);
  FreePool (LaunchPath);

  Cleanup:
  if (ModeEvent != NULL) {
    gBS->CloseEvent (ModeEvent);
  }
  // A returning loader did not take ownership. Do not leave a dangling
  // vector, or take the handler away if the child installed another one.
  if (InstalledHandler &&
      (CompareMem (IvtInt10hHandlerEntry, &NewInt10hHandlerEntry, sizeof (IVT_ENTRY)) == 0)) {
    *IvtInt10hHandlerEntry = OriginalEntry;
    *VideoMode = OriginalVideoMode;
    if (!ReservedPage) {
      *Record = OriginalRecord;
    }
    InstalledHandler = FALSE;
  }
  if (!InstalledHandler) {
    if (ReservedPage) {
      gBS->FreePages (Target, 1);
    }
    RestoreVideoRom (&Rom);
  }
  if (!EFI_ERROR (IvtAllocationStatus) && !InstalledHandler) {
    gBS->FreePages (IvtAddress, 1);
  }
  if (mEfiFilePath != NULL) {
    FreePool (mEfiFilePath);
  }

  if (mLogFileHandle != NULL) {
    mLogFileHandle->Close (mLogFileHandle);
  }

  if (mVolumeRoot != NULL) {
    mVolumeRoot->Close (mVolumeRoot);
  }

  return Status;
}
