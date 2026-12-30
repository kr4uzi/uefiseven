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
BOOLEAN                     mLegacyVga            = FALSE;
BOOLEAN                     mLogToFile            = FALSE;
CHAR16                      *mEfiFilePath         = NULL;
EFI_FILE_HANDLE             mVolumeRoot           = NULL;
EFI_FILE_HANDLE             mLogFileHandle        = NULL;


STATIC_ASSERT (sizeof (VBE_INFO) + sizeof (VBE_MODE_INFO) == VBE_ENTRY_OFFSET, "Wrong INT 10h entry");
STATIC_ASSERT (sizeof (INT10H_HANDLER) > VBE_ENTRY_OFFSET + EDID_BLOCK_SIZE, "Missing INT 10h code");
STATIC_ASSERT (sizeof (INT10H_HANDLER) <= EFI_PAGE_SIZE, "Handler must fit in one low memory page");


STATIC
VOID
FillVbeMode (
  IN OUT VBE_INFO  *VbeInfoFull
  );


// Shared with Int10hHandler.asm. The private byte precedes the EDID block.
#define VGA_BACKEND  (sizeof (INT10H_HANDLER) - EDID_BLOCK_SIZE - 1)
#define VGA_OFF      0
#define VGA_DISPI    1
#define VGA_STANDARD 2
#define VGA_CL5446   3

// Bytes from the GOP base to the end of the matching PCI aperture.
STATIC UINT64                mLegacyVgaBytes;
STATIC EFI_PHYSICAL_ADDRESS  mVgaBase;

// Re-enabling QEMU DISPI rounds width down to eight pixels and resets
// virtual width to visible width. Only switch layouts we can restore.
STATIC
BOOLEAN
QemuVgaLayout (
  VOID
  )
{
  return ((mDisplayInfo.HorizontalResolution & 7) == 0) &&
         (mDisplayInfo.HorizontalResolution == mDisplayInfo.PixelsPerScanLine) &&
         (mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor);
}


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


/** Legacy ports are global. Require exactly one I/O decoder even if the
    second adapter is a legacy VGA device or uses a different framebuffer. **/
STATIC
UINT8
SelectVgaBackend (
  IN BOOLEAN  Writable
  )
{
  EFI_HANDLE           *Handles;
  EFI_PCI_IO_PROTOCOL  *Pci;
  PCI_TYPE00           Device;
  UINTN                Count;
  UINTN                Index;
  UINT8                Backend;
  UINT64               Bar;

  mLegacyVgaBytes = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles))) {
    return VGA_OFF;
  }
  Backend = VGA_OFF;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) ||
        EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, sizeof (Device) / sizeof (UINT32), &Device))) {
      Backend = VGA_OFF;
      break;
    }
    if ((!IS_CLASS2 (&Device, PCI_CLASS_DISPLAY, PCI_CLASS_DISPLAY_VGA) && !IS_PCI_OLD_VGA (&Device)) ||
        ((Device.Hdr.Command & EFI_PCI_COMMAND_IO_SPACE) == 0)) {
      continue;
    }
    if ((Backend != VGA_OFF) || !IS_PCI_VGA (&Device) ||
        ((Device.Hdr.HeaderType & HEADER_LAYOUT_CODE) != HEADER_TYPE_DEVICE) ||
        ((Device.Hdr.Command & EFI_PCI_COMMAND_MEMORY_SPACE) == 0)) {
      Backend = VGA_OFF;
      break;
    }

    if ((Device.Hdr.VendorId == 0x1234) && (Device.Hdr.DeviceId == 0x1111)) {
      Bar = Device.Device.Bar[0] & 0xFFFFFFF0;
      // A 64-bit memory BAR consumes the next register as its high half.
      if ((Device.Device.Bar[0] & BIT2) != 0) {
        Bar |= (UINT64)Device.Device.Bar[1] << 32;
      }
      if ((Device.Device.SubsystemVendorID == 0x1AF4) && (Device.Device.SubsystemID == 0x1100) &&
          ((Device.Device.Bar[0] & 3) == 0) && QemuVgaLayout () &&
          (Bar == mDisplayInfo.FrameBufferBase) &&
          (CanDescribeVbeMode () || (Writable && HasLegacyVgaRoute (Pci)))) {
        Backend = VGA_DISPI;
      }
    } else if (mLegacyVga && Writable && HasLegacyVgaRoute (Pci)) {
      Backend = ((Device.Hdr.VendorId == 0x1013) && (Device.Hdr.DeviceId == 0x00B8)) ?
                VGA_CL5446 : VGA_STANDARD;
    }
    if (Backend == VGA_OFF) {
      break;
    }
  }
  FreePool (Handles);
  return Backend;
}


/** Build the complete handler before touching its real-mode destination.
    Far pointers are relative to Target, independent of the staging buffer. **/
EFI_STATUS
BuildVbeImage (
  OUT UINT8                 *Image,
  IN  UINTN                 Capacity,
  IN  EFI_PHYSICAL_ADDRESS  Target
  )
{
  UINT32                Segment;
  VBE_INFO              *VbeInfoFull;
  VBE_INFO_BASE         *VbeInfo;
  UINT8                 *BufferPtr;
  UINT8                 Backend;
  BOOLEAN               Linear;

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

  // Console activity since selection can have changed the physical surface.
  if (!ReadGopMode (mDisplayInfo.GOP) || !GopFrameFits (MAX_UINT64)) {
    return EFI_UNSUPPORTED;
  }
  Linear = CanDescribeVbeMode ();
  Backend = SelectVgaBackend (Target < 0xA0000);
  if (!Linear && (Backend == VGA_OFF)) {
    return EFI_UNSUPPORTED;
  }

  //
  // VESA general information.
  //
  // The assembly reserves these two blocks with NOPs, not zeroes.
  Segment = (UINT32)Target << 12;
  CopyMem (Image, INT10H_HANDLER, sizeof (INT10H_HANDLER));
  mVgaBase = mDisplayInfo.FrameBufferBase;
  Image[VGA_BACKEND] = Backend;
  if (!Linear) {
    // A high address cannot be passed to vga.sys. Fail every VBE call,
    // retaining INT 10h mode 12h through the independent VGA aperture.
    ZeroMem (Image, VBE_ENTRY_OFFSET);
    return EFI_SUCCESS;
  }
  CopyVbeEdid (Image + sizeof (INT10H_HANDLER) - EDID_BLOCK_SIZE);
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
  VbeInfo->ModeListAddress              = Segment | (UINT16)(BufferPtr - Image);
  *(UINT16 *)BufferPtr = 0x00F1;   // mode number
  BufferPtr += 2;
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

  FillVbeMode (VbeInfoFull);
  return EFI_SUCCESS;
}


/** Format only the fields that can change when a loader switches GOP mode.
    This path also runs at ExitBootServices and must not call EFI services. **/
STATIC
VOID
FillVbeMode (
  IN OUT VBE_INFO  *VbeInfoFull
  )
{
  VBE_MODE_INFO  *Mode;
  BOOLEAN        Bgr;

  VbeInfoFull->Base.VideoMem64K = (UINT16)MIN (((UINT64)mDisplayInfo.FrameBufferSize - 1) / 65536 + 1, MAX_UINT16);
  Mode = (VBE_MODE_INFO *)(VbeInfoFull + 1);
  ZeroMem (Mode, sizeof (*Mode));

  // Supported, color, graphics, non-VGA compatible, linear framebuffer only.
  Mode->ModeAttr               = BIT7 | BIT6 | BIT5 | BIT4 | BIT3 | BIT1 | BIT0;
  Mode->Width                  = (UINT16)mDisplayInfo.HorizontalResolution;
  Mode->Height                 = (UINT16)mDisplayInfo.VerticalResolution;
  Mode->CharCellWidth          = 8;
  Mode->CharCellHeight         = 16;
  Mode->NumBanks               = 1;
  Mode->LfbAddress             = (UINT32)mDisplayInfo.FrameBufferBase;
  Mode->BytesPerScanLineLinear = (UINT16)(mDisplayInfo.PixelsPerScanLine * 4);
  Mode->BytesPerScanLine       = Mode->BytesPerScanLineLinear;

  Bgr = mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor;
  Mode->NumPlanes              = 1;
  Mode->MemoryModel            = 6; // Direct color
  Mode->DirectColorModeInfo    = BIT1;
  Mode->BitsPerPixel           = 32;
  Mode->RedMaskSizeLinear      = 8;
  Mode->GreenMaskSizeLinear    = 8;
  Mode->BlueMaskSizeLinear     = 8;
  Mode->ReservedMaskSizeLinear = 8;
  Mode->RedMaskPosLinear       = Bgr ? 16 : 0;
  Mode->GreenMaskPosLinear     = 8;
  Mode->BlueMaskPosLinear      = Bgr ? 0 : 16;
  Mode->ReservedMaskPosLinear  = 24;
  Mode->Vbe3                   = 1;

  // Legacy clients may use the original direct-color fields for linear modes.
  CopyMem (&Mode->RedMaskSize, &Mode->RedMaskSizeLinear, 8);
}


/** A loader can select a different GOP mode after StartImage. Only refresh
    our reserved page. Do not call GOP methods, log or allocate memory here. **/
VOID
EFIAPI
RefreshVbeMode (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VBE_INFO  *Info;
  UINT8     *Backend;
  BOOLEAN   Linear;

  Info = (VBE_INFO *)Context;
  Backend = (UINT8 *)Context + VGA_BACKEND;
  // A planar-only image has no controller table to refresh, even if the
  // loader moves the framebuffer below 4 GiB later.
  Linear = ReadGopMode (mDisplayInfo.GOP) && (Info->Base.Signature[0] != 0) && CanDescribeVbeMode ();
  // Keep the original 64-bit address separate from the optional VBE table.
  // Generic VGA may still be usable after a change to a pixel mask mode.
  if ((mVgaBase != mDisplayInfo.FrameBufferBase) ||
      ((*Backend == VGA_DISPI) && (!GopFrameFits (MAX_UINT64) || !QemuVgaLayout ())) ||
      (((*Backend >= VGA_STANDARD) || !Linear) &&
       ((mDisplayInfo.PixelFormat >= PixelBltOnly) || (mDisplayInfo.FrameBufferSize == 0) ||
        (mDisplayInfo.FrameBufferSize > mLegacyVgaBytes)))) {
    *Backend = VGA_OFF;
  }
  if (!Linear) {
    // Withdraw the mode rather than publish a stale physical address.
    ZeroMem (Info, VBE_ENTRY_OFFSET);
    return;
  }
  FillVbeMode (Info);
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


/**
  Attempts to either unlock a memory area for writing or
  lock it to prevent writes. Makes use of a number of approaches
  to achieve the desired result.

  @param[in] StartAddress   Where the desired memory area begins.
  @param[in] Length         Number of bytes from StartAddress that
                            need to be locked or unlocked.
  @param[in] Operation      Whether the area is to be locked or unlocked.

  @retval TRUE              An Int10h handler was found in IVT.
  @retval FALSE             An Int10h handler was not found in IVT.

**/
EFI_STATUS
EnsureMemoryLock (
  IN  EFI_PHYSICAL_ADDRESS    StartAddress,
  IN  UINT32                  Length,
  IN  MEMORY_LOCK_OPERATION   Operation
  )
{
  EFI_STATUS                    Status = EFI_NOT_READY;
  UINT32                        Granularity;
  EFI_LEGACY_REGION_PROTOCOL    *LegacyRegion;
  EFI_LEGACY_REGION2_PROTOCOL   *LegacyRegion2;
  CONST CHAR16                  *OperationStr;

  if ((StartAddress == 0) || (Length == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  switch (Operation) {
    case UNLOCK:
      OperationStr = L"unlock";
      break;
    case LOCK:
      OperationStr = L"lock";
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }

  //
  // Check if we need to perform any operation.
  //
  if ((Operation == UNLOCK) && CanWriteAtAddress (StartAddress)) {
    PrintDebug (L"Memory at %Lx already %sed\n", StartAddress, OperationStr);
    Status = EFI_SUCCESS;
  } else if ((Operation == LOCK) && !CanWriteAtAddress (StartAddress)) {
    PrintDebug (L"Memory at %Lx already %sed\n", StartAddress, OperationStr);
    Status = EFI_SUCCESS;
  }

  //
  // Try to lock/unlock with EfiLegacyRegionProtocol.
  //
  if (EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiLegacyRegionProtocolGuid, NULL, (VOID **)&LegacyRegion);
    if (!EFI_ERROR (Status)) {
      if (Operation == UNLOCK) {
        /*Status =*/ LegacyRegion->UnLock (LegacyRegion, (UINT32)StartAddress, Length, &Granularity);
        Status = CanWriteAtAddress (StartAddress) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
      } else {
        /*Status =*/ LegacyRegion->Lock (LegacyRegion, (UINT32)StartAddress, Length, &Granularity);
        Status = CanWriteAtAddress (StartAddress) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
      }

      PrintDebug (L"%s %sing memory at %Lx with EfiLegacyRegionProtocol\n",
        EFI_ERROR (Status) ? L"Failure" : L"Success",
        OperationStr,
        StartAddress);
    }
  }

  //
  // Try to lock/unlock with EfiLegacyRegion2Protocol.
  //
  if (EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiLegacyRegion2ProtocolGuid, NULL, (VOID **)&LegacyRegion2);
    if (!EFI_ERROR (Status)) {
      if (Operation == UNLOCK) {
        /*Status =*/ LegacyRegion2->UnLock (LegacyRegion2, (UINT32)StartAddress, Length, &Granularity);
        Status = CanWriteAtAddress (StartAddress) ? EFI_SUCCESS : EFI_DEVICE_ERROR;;
      } else {
        /*Status =*/ LegacyRegion2->Lock (LegacyRegion2, (UINT32)StartAddress, Length, &Granularity);
        Status = CanWriteAtAddress (StartAddress) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
      }

      PrintDebug (L"%s %sing memory at %Lx with EfiLegacyRegion2Protocol\n",
        EFI_ERROR (Status) ? L"Failure" : L"Success",
        OperationStr,
        StartAddress);
    }
  }

  //
  // Try to lock/unlock via an MTRR.
  //
  if (EFI_ERROR (Status) && IsMtrrSupported () && (FIXED_MTRR_SIZE >= Length)) {
    if (Operation == UNLOCK) {
      MtrrSetMemoryAttribute (StartAddress, FIXED_MTRR_SIZE, CacheUncacheable);
      Status = CanWriteAtAddress (StartAddress) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
    } else {
      MtrrSetMemoryAttribute (StartAddress, FIXED_MTRR_SIZE, CacheWriteProtected);
      Status = CanWriteAtAddress (StartAddress) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    }

    PrintDebug (L"%s %sing memory at %Lx with MTRRs\n",
      EFI_ERROR (Status) ? L"Failure" : L"Success",
      OperationStr,
      StartAddress);
  }

  //
  // None of the methods worked?
  //
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to find a way to %s memory at %Lx\n", OperationStr, StartAddress);
  }

  return Status;
}


/**
  Checks if writes are possible in a particular memory area.

  @param[in] Address      The memory location to be checked.

  @retval TRUE            Writes to the specified location are
                          allowed changes are persisted.
  @retval FALSE           Writes to the specified location are
                          not allowed or have no effect.

**/
BOOLEAN
CanWriteAtAddress (
  IN  EFI_PHYSICAL_ADDRESS  Address
  )
{
  volatile UINT8  *TestPtr;
  UINT8           OldValue;
  UINT8           Probe;
  UINT8           ReadBack;
  UINT8           Restored;

  if ((Address == 0) || (Address > MAX_UINTN)) {
    return FALSE;
  }

  // Firmware may ignore a write. Ordinary C memory semantics let the
  // optimizer fold the comparison to TRUE and omit both accesses.
  TestPtr = (volatile UINT8 *)(UINTN)Address;
  OldValue = *TestPtr;
  Probe = (UINT8)(OldValue ^ 1);
  *TestPtr = Probe;
  ReadBack = *TestPtr;
  *TestPtr = OldValue;
  Restored = *TestPtr;
  PrintDebug (L"Video region %Lx: wrote %02x, read %02x, restored %a\n",
    Address, Probe, ReadBack, (Restored == OldValue) ? "yes" : "no");
  return (ReadBack == Probe) && (Restored == OldValue);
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
  EFI_INPUT_KEY   Key;
  UINTN           EventIndex;

  if (PrintMessage) {
    PrintDebug (L"Press Enter to continue\n");
  }

  gST->ConIn->Reset (gST->ConIn, FALSE);
  do {
    gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex);
    gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  } while (Key.UnicodeChar != CHAR_CARRIAGE_RETURN);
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

  Status          = GetDecimalUintnFromDataFile (Context, "config", "legacy_vga", &Num);
  mLegacyVga      = (!EFI_ERROR (Status) && (Num == 1));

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
  EFI_EVENT               ModeEvent = NULL;
  IVT_ENTRY               *IvtInt10hHandlerEntry;
  IVT_ENTRY               NewInt10hHandlerEntry;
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

  // Reserve one page across ExitBootServices. This keeps the mode table
  // writable without touching the video ROM on systems with free low RAM.
  Target = 0x9FFFF;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, 1, &Target);
  if (!EFI_ERROR (Status)) {
    ReservedPage = TRUE;
    PrintDebug (L"Reserved a low memory page for Int10h at %Lx\n", Target);
  } else {
    Target = VGA_ROM_ADDRESS;
    PrintDebug (L"No low memory page (%r). Trying the fixed video ROM location.\n", Status);
  }
  Status = BuildVbeImage (Image, sizeof (Image), Target);
  if (EFI_ERROR (Status)) {
    // A high framebuffer may have no VGA route. Release only the unused
    // handler page. The IVT allocation still has to survive Launch().
    if (ReservedPage) {
      gBS->FreePages (Target, 1);
      ReservedPage = FALSE;
    }
    PrintError (L"Cannot build VBE image (%r), leaving vector unchanged\n", Status);
    goto Exit;
  }
  if (!CanDescribeVbeMode ()) {
    PrintDebug (L"Framebuffer exceeds 32-bit VBE range. Offering planar VGA only.\n");
  }
  PrintDebug (L"Mode 12h candidate: %s\n",
    (Image[VGA_BACKEND] == VGA_DISPI) ? L"QEMU DISPI" :
    (Image[VGA_BACKEND] == VGA_CL5446) ? L"Cirrus CL-GD5446" :
    (Image[VGA_BACKEND] == VGA_STANDARD) ? L"standard VGA" : L"disabled");
  if (!ReservedPage && EFI_ERROR (EnsureMemoryLock (Target, (UINT32)VGA_ROM_SIZE, UNLOCK))) {
    PrintError (L"No low memory page or writable video ROM available\n");
    goto Exit;
  }

  CopyMem ((VOID *)(UINTN)Target, Image, sizeof (Image));
  if (!ReservedPage && EFI_ERROR (EnsureMemoryLock (Target, (UINT32)VGA_ROM_SIZE, LOCK))) {
    PrintDebug (L"Unable to lock VGA ROM memory at %Lx\n", Target);
  }
  if (CompareMem ((VOID *)(UINTN)Target, Image, sizeof (Image)) != 0) {
    PrintError (L"Int10h image readback failed, leaving vector unchanged\n");
    goto Exit;
  }

  if (ReservedPage) {
    Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, RefreshVbeMode,
                              (VOID *)(UINTN)Target, &ModeEvent);
    if (EFI_ERROR (Status)) {
      PrintError (L"Cannot track the final GOP mode (%r)\n", Status);
      goto Exit;
    }
  }

  NewInt10hHandlerEntry.Segment = (UINT16)(Target >> 4);
  NewInt10hHandlerEntry.Offset  = VBE_ENTRY_OFFSET;
  *IvtInt10hHandlerEntry = NewInt10hHandlerEntry;
  if (CompareMem (IvtInt10hHandlerEntry, &NewInt10hHandlerEntry, sizeof (IVT_ENTRY)) != 0) {
    *IvtInt10hHandlerEntry = OriginalEntry;
    PrintError (L"Int10h IVT readback failed\n");
    goto Exit;
  }
  InstalledHandler = TRUE;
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
  // vector, or release memory if the child installed another handler.
  if (ReservedPage && InstalledHandler &&
      (CompareMem (IvtInt10hHandlerEntry, &NewInt10hHandlerEntry, sizeof (IVT_ENTRY)) == 0)) {
    *IvtInt10hHandlerEntry = OriginalEntry;
    InstalledHandler = FALSE;
  }
  if (ReservedPage && !InstalledHandler) {
    gBS->FreePages (Target, 1);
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
