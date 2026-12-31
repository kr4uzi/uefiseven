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
#ifdef UEFI7_PE_GOP
#include "WinPeGop.h"
#include <Guid/GlobalVariable.h>
#endif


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
BOOLEAN                     mLogToFile            = FALSE;
CHAR16                      *mEfiFilePath         = NULL;
EFI_FILE_HANDLE             mVolumeRoot           = NULL;
EFI_FILE_HANDLE             mLogFileHandle        = NULL;


/**
  Fills in VESA-compatible information about supported video modes
  in the space left for this purpose at the beginning of the
  generated VGA ROM assembly code.
  (See VESA BIOS EXTENSION Core Functions Standard v3.0, p26+.)

  @param[in] StartAddress Where to begin writing VESA information.
  @param[in] EndAddress   Pointer to the next byte after the end
                          of all video mode information data.

  @retval EFI_SUCCESS     The operation was successful
  @return other           The operation failed.

**/
EFI_STATUS
ShimVesaInformation (
  IN  EFI_PHYSICAL_ADDRESS  StartAddress,
  OUT EFI_PHYSICAL_ADDRESS  *EndAddress
  )
{
  VBE_INFO              *VbeInfoFull;
  VBE_INFO_BASE         *VbeInfo;
  VBE_MODE_INFO         *VbeModeInfo;
  UINT8                 *BufferPtr;
  UINT32                HorizontalOffsetPx;
  UINT32                VerticalOffsetPx;
  EFI_PHYSICAL_ADDRESS  FrameBufferBaseWithOffset;

  if ((StartAddress == 0) || (StartAddress > MAX_UINTN) || (EndAddress == NULL)) {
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
  if (!ReadGopMode (mDisplayInfo.GOP) || !CanDescribeVbeMode (1024, 768)) {
    return EFI_UNSUPPORTED;
  }

  //
  // VESA general information.
  //
  // The assembly reserves these two blocks with NOPs, not zeroes.
  VbeInfoFull = (VBE_INFO *)(UINTN)StartAddress;
  ZeroMem (VbeInfoFull, sizeof (VBE_INFO) + sizeof (VBE_MODE_INFO));
  VbeInfo   = &VbeInfoFull->Base;
  BufferPtr = VbeInfoFull->Buffer;
  CopyMem (VbeInfo->Signature, "VESA", 4);
  VbeInfo->VesaVersion                  = 0x0300;
  VbeInfo->OemNameAddress               = (UINT32)StartAddress << 12 | (UINT16)(UINTN)BufferPtr;
  CopyMem (BufferPtr, VENDOR_NAME, sizeof (VENDOR_NAME));
  BufferPtr += sizeof (VENDOR_NAME);
  VbeInfo->Capabilities                 = BIT0;     // DAC width supports 8-bit color mode
  VbeInfo->ModeListAddress              = (UINT32)StartAddress << 12 | (UINT16)(UINTN)BufferPtr;
  *(UINT16 *)BufferPtr = 0x00F1;   // mode number
  BufferPtr += 2;
  *(UINT16 *)BufferPtr = 0xFFFF;   // mode list terminator
  BufferPtr += 2;
  VbeInfo->VideoMem64K                  = (UINT16)MIN (((UINT64)mDisplayInfo.FrameBufferSize - 1) / 65536 + 1, MAX_UINT16);
  VbeInfo->OemSoftwareVersion           = 0x0000;
  VbeInfo->VendorNameAddress            = (UINT32)StartAddress << 12 | (UINT16)(UINTN)BufferPtr;
  CopyMem (BufferPtr, VENDOR_NAME, sizeof (VENDOR_NAME));
  BufferPtr += sizeof (VENDOR_NAME);
  VbeInfo->ProductNameAddress           = (UINT32)StartAddress << 12 | (UINT16)(UINTN)BufferPtr;
  CopyMem (BufferPtr, PRODUCT_NAME, sizeof (PRODUCT_NAME));
  BufferPtr += sizeof (PRODUCT_NAME);
  VbeInfo->ProductRevAddress            = (UINT32)StartAddress << 12 | (UINT16)(UINTN)BufferPtr;
  CopyMem (BufferPtr, PRODUCT_REVISION, sizeof (PRODUCT_REVISION));
  BufferPtr += sizeof (PRODUCT_REVISION);

  //
  // Basic VESA mode information.
  //
  VbeModeInfo = (VBE_MODE_INFO *)(VbeInfoFull + 1); // jump ahead by sizeof (VBE_INFO) ie. 256 bytes
  // bit0: mode supported by present hardware configuration
  // bit1: must be set for VBE v1.2+
  // bit3: color mode
  // bit4: graphics mode
  // bit5: mode not VGA-compatible (do not access VGA I/O ports and registers)
  // bit6: disable windowed memory mode = linear framebuffer only
  // bit7: linear framebuffer supported
  VbeModeInfo->ModeAttr                 = BIT7 | BIT6 | BIT5 | BIT4 | BIT3 | BIT1 | BIT0;

  //
  // Resolution.
  //
  VbeModeInfo->Width                    = 1024;   // as expected by Windows installer
  VbeModeInfo->Height                   = 768;    // as expected by Windows installer
  VbeModeInfo->CharCellWidth            = 8;      // used to calculate resolution in text modes
  VbeModeInfo->CharCellHeight           = 16;     // used to calculate resolution in text modes

  //
  // Center visible image on screen using framebuffer offset.
  //
  HorizontalOffsetPx        = (mDisplayInfo.HorizontalResolution - 1024) / 2;
  VerticalOffsetPx          = (mDisplayInfo.VerticalResolution - 768) / 2 * mDisplayInfo.PixelsPerScanLine;
  FrameBufferBaseWithOffset = mDisplayInfo.FrameBufferBase
                                + VerticalOffsetPx * 4      // 4 bytes per pixel
                                + HorizontalOffsetPx * 4;   // 4 bytes per pixel

  //
  // Memory access (banking, windowing, paging).
  //
  VbeModeInfo->NumBanks                 = 1;      // disable memory banking
  VbeModeInfo->BankSizeKB               = 0;      // disable memory banking
  VbeModeInfo->LfbAddress               = (UINT32)FrameBufferBaseWithOffset;            // 32-bit physical address
  VbeModeInfo->BytesPerScanLineLinear   = (UINT16)mDisplayInfo.PixelsPerScanLine * 4;   // logical bytes in linear modes
  VbeModeInfo->BytesPerScanLine         = VbeModeInfo->BytesPerScanLineLinear;
  VbeModeInfo->NumImagePagesLessOne     = 0;      // disable image paging
  VbeModeInfo->NumImagesLessOneLinear   = 0;      // disable image paging
  VbeModeInfo->WindowPositioningAddress = 0x0;    // force windowing to Function 5h
  VbeModeInfo->WindowAAttr              = 0x0;    // window disabled
  VbeModeInfo->WindowBAttr              = 0x0;    // window disabled
  VbeModeInfo->WindowGranularityKB      = 0x0;    // window disabled ie. not relocatable
  VbeModeInfo->WindowSizeKB             = 0x0;    // window disabled
  VbeModeInfo->WindowAStartSegment      = 0x0;    // linear framebuffer only
  VbeModeInfo->WindowBStartSegment      = 0x0;    // linear framebuffer only

  //
  // Color mode.
  //
  VbeModeInfo->NumPlanes                = 1;      // packed pixel mode
  VbeModeInfo->MemoryModel              = 6;      // Direct Color
  VbeModeInfo->DirectColorModeInfo      = BIT1;   // alpha bytes may be used by application
  VbeModeInfo->BitsPerPixel             = 32;     // 8+8+8+8 bits per channel
  VbeModeInfo->BlueMaskSizeLinear       = 8;
  VbeModeInfo->GreenMaskSizeLinear      = 8;
  VbeModeInfo->RedMaskSizeLinear        = 8;
  VbeModeInfo->ReservedMaskSizeLinear   = 8;

  if (mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
    VbeModeInfo->BlueMaskPosLinear      = 0;      // blue offset
    VbeModeInfo->GreenMaskPosLinear     = 8;      // green offset
    VbeModeInfo->RedMaskPosLinear       = 16;     // red offset
    VbeModeInfo->ReservedMaskPosLinear  = 24;     // reserved offset
  } else if (mDisplayInfo.PixelFormat == PixelRedGreenBlueReserved8BitPerColor) {
    VbeModeInfo->RedMaskPosLinear       = 0;      // red offset
    VbeModeInfo->GreenMaskPosLinear     = 8;      // green offset
    VbeModeInfo->BlueMaskPosLinear      = 16;     // blue offset
    VbeModeInfo->ReservedMaskPosLinear  = 24;     // alpha offset
  } else {
    PrintError (L"Unsupported value of PixelFormat (%d), aborting\n", mDisplayInfo.PixelFormat);
    return EFI_UNSUPPORTED;
  }

  //
  // Other.
  //
  VbeModeInfo->OffScreenAddress         = 0;      // reserved, always set to 0
  VbeModeInfo->OffScreenSizeKB          = 0;      // reserved, always set to 0
  VbeModeInfo->MaxPixelClockHz          = 0;      // maximum available refresh rate
  VbeModeInfo->Vbe3                     = 0x01;   // reserved, always set to 1

  *EndAddress = (UINTN)(VbeModeInfo + 1);         // jump ahead by sizeof (VBE_MODE_INFO) ie. 256 bytes

  return EFI_SUCCESS;
}


/**
  Checkes if an Int10h handler is already defined in the
  Interrupt Vector Table (IVT), points to somewhere
  within VGA ROM memory and this memory is not filled
  with protective opcodes.

  @retval TRUE            An Int10h handler was found in IVT.
  @retval FALSE           An Int10h handler was not found in IVT.

**/
BOOLEAN
IsInt10hHandlerDefined (
  VOID
  )
{
  CONST STATIC UINT8    PROTECTIVE_OPCODE_1 = 0xFF;
  CONST STATIC UINT8    PROTECTIVE_OPCODE_2 = 0x00;
  IVT_ENTRY             *Int10hEntry;
  UINTN                 Int10hHandler;
  UINT8                 Opcode;

  // Fetch 10h entry in IVT.
  Int10hEntry = (IVT_ENTRY *)(UINTN)IVT_ADDRESS + 0x10;
  // Convert handler address from real mode segment address to 32bit physical address.
  Int10hHandler = (Int10hEntry->Segment << 4) + Int10hEntry->Offset;

  if ((Int10hHandler >= VGA_ROM_ADDRESS) && (Int10hHandler < (VGA_ROM_ADDRESS + VGA_ROM_SIZE))) {
    PrintDebug (L"Int10h IVT entry points at location within VGA ROM memory area (%04x:%04x)\n",
      Int10hEntry->Segment, Int10hEntry->Offset);

    Opcode = *((UINT8 *)Int10hHandler);
    if ((Opcode == PROTECTIVE_OPCODE_1) || (Opcode == PROTECTIVE_OPCODE_2)) {
      PrintDebug (L"First Int10h handler instruction at %04x:%04x (%02x) not valid, rejecting handler\n",
        Int10hEntry->Segment, Int10hEntry->Offset, Opcode);
      return FALSE;
    } else {
      PrintDebug (L"First Int10h handler instruction at %04x:%04x (%02x) valid, accepting handler\n",
        Int10hEntry->Segment, Int10hEntry->Offset, Opcode);
      return TRUE;
    }
  } else {
    PrintDebug (L"Int10h IVT entry points at location (%04x:%04x) outside VGA ROM memory area (%04Lx..%04Lx), rejecting handler\n",
      Int10hEntry->Segment, Int10hEntry->Offset, VGA_ROM_ADDRESS, VGA_ROM_ADDRESS+VGA_ROM_SIZE);
    return FALSE;
  }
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
#ifdef UEFI7_PE_GOP
  EFI_ACPI_TABLE_PROTOCOL *Acpi = NULL;
  UINTN                   TableKey = 0;
  BOOLEAN                 InstalledTable = FALSE;
  EFI_GUID                Global = EFI_GLOBAL_VARIABLE;
  UINT8                   SecureBoot;
  UINTN                   Size = sizeof (SecureBoot);
#else
  EFI_PHYSICAL_ADDRESS    Int10hHandlerAddress;
  IVT_ENTRY               *IvtInt10hHandlerEntry;
  IVT_ENTRY               NewInt10hHandlerEntry;
#endif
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
  // Firmware may already own page zero and use it for its INT 10h vector.
  // Freeing that allocation can erase the very handler we want to detect.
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
  // Windows 7 prefers a 1024x768 resolution.
  //
#ifdef UEFI7_PE_GOP
  Status = PrepareWinPeGopDisplay ();
  if (EFI_ERROR (Status)) {
    PrintError (L"No usable native GOP framebuffer for ACPI (%r). Skipping the video shim.\n", Status);
    goto Exit;
  }
#else
  Status = PrepareVbeDisplay (1024, 768);
  if (EFI_ERROR (Status)) {
    PrintError (L"No usable 1024x768 linear framebuffer for VBE (%r). Skipping the video shim.\n", Status);
    goto Exit;
  }
#endif
  if (mVerboseMode || mLogToFile) {
    PrintVideoInfo ();
  }

#ifdef UEFI7_PE_GOP
  Status = gST->RuntimeServices->GetVariable (L"SecureBoot", &Global, NULL, &Size, &SecureBoot);
  if (!EFI_ERROR (Status) && (Size == sizeof (SecureBoot))) {
    PrintDebug (L"SecureBoot=%u\n", (UINT32)SecureBoot);
  }
  Status = LockWinPeGopMode ();
  if (!EFI_ERROR (Status)) {
    Status = InstallWinPeGop (&Acpi, &TableKey);
    InstalledTable = !EFI_ERROR (Status);
    if (!InstalledTable) {
      UnlockWinPeGopMode ();
    }
  }
  PrintDebug (L"WinPE GOP console SSDT: %r (INT 10h installation disabled)\n", Status);
#else
  // Only the VBE table describes a smaller view. The firmware continues
  // to own the physical resolution, scanline pitch and framebuffer size.
  if (!MatchCurrentResolution (1024, 768)) {
    PrintDebug (L"Using a centered 1024x768 VBE view on %ux%u GOP.\n",
      mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution);
  }

  //
  // Only install a handler if we own the IVT page. In particular, a
  // forced replacement must never release a firmware-owned allocation.
  //
  if ((!mForceFakeVesa || EFI_ERROR (IvtAllocationStatus)) && IsInt10hHandlerDefined ()) {
    PrintDebug (L"Preserving existing Int10h handler\n");
    goto Exit;
  }
  if (EFI_ERROR (IvtAllocationStatus)) {
    PrintError (L"Cannot claim IVT page (%r). Leaving video memory unchanged.\n", IvtAllocationStatus);
    goto Exit;
  }

  //
  // Sanity checks.
  //
  if (sizeof (INT10H_HANDLER) > VGA_ROM_SIZE) {
    PrintError (L"Shim size bigger than allowed (%u > %u), aborting\n",
      sizeof (INT10H_HANDLER), VGA_ROM_SIZE);
    goto Exit;
  }

  //
  // Unlock VGA ROM memory area for writing first.
  //
  Status = EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, UNLOCK);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to unlock VGA ROM memory at %04Lx, aborting\n", VGA_ROM_ADDRESS);
    goto Exit;
  }

  //
  // Copy ROM stub in place and fill in the missing information.
  //
  ZeroMem ((VOID *)(UINTN)VGA_ROM_ADDRESS, VGA_ROM_SIZE);
  CopyMem ((VOID *)(UINTN)VGA_ROM_ADDRESS, INT10H_HANDLER, sizeof (INT10H_HANDLER));
  Status = ShimVesaInformation (VGA_ROM_ADDRESS, &Int10hHandlerAddress);
  if (EFI_ERROR (Status)) {
    PrintError (L"VESA information could not be filled in, aborting\n");
    EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, LOCK);
    goto Exit;
  } else {
    // Convert from 32bit physical address to real mode segment address.
    NewInt10hHandlerEntry.Segment = (UINT16)((UINT32)VGA_ROM_ADDRESS >> 4);
    NewInt10hHandlerEntry.Offset  = (UINT16)(Int10hHandlerAddress - VGA_ROM_ADDRESS);
    PrintDebug (L"VESA information filled in, Int10h handler address=%Lx (%04x:%04x)\n",
      Int10hHandlerAddress, NewInt10hHandlerEntry.Segment, NewInt10hHandlerEntry.Offset);
  }

  //
  // Lock VGA ROM memory area to prevent further writes.
  //
  Status = EnsureMemoryLock (VGA_ROM_ADDRESS, (UINT32)VGA_ROM_SIZE, LOCK);
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to lock VGA ROM memory at %Lx but this is not essential\n",
      VGA_ROM_ADDRESS);
  }

  // A readable opcode is not sufficient evidence that the whole handler
  // is present. Leave the interrupt vector alone on a failed readback.
  if (CompareMem ((VOID *)(UINTN)Int10hHandlerAddress, INT10H_HANDLER + NewInt10hHandlerEntry.Offset,
                  sizeof (INT10H_HANDLER) - NewInt10hHandlerEntry.Offset) != 0) {
    PrintError (L"Int10h handler readback failed, leaving vector unchanged\n");
    goto Exit;
  }

  //
  // Try to point the Int10h vector at shim entry point.
  //
  IvtInt10hHandlerEntry = (IVT_ENTRY *)(UINTN)IVT_ADDRESS + 0x10;
  IvtInt10hHandlerEntry->Segment = NewInt10hHandlerEntry.Segment;
  IvtInt10hHandlerEntry->Offset = NewInt10hHandlerEntry.Offset;
  InstalledHandler = TRUE;
  PrintDebug (L"Int10h IVT entry modified to point at %04x:%04x\n",
    IvtInt10hHandlerEntry->Segment, IvtInt10hHandlerEntry->Offset);

  //
  // Double check if the handler has been installed properly
  //
  if (IsInt10hHandlerDefined ()) {
    PrintDebug (L"Pre-boot Int10h sanity check success\n");
  } else {
    PrintError (L"Pre-boot Int10h sanity check failed\n");
    PrintError (L"Press Enter to continue.\n");
    if (!mSkipErrors) {
      WaitForEnter (FALSE);
    }
  }
#endif

  Exit:

  //
  // Let LoadImage report the actual error. Opening the path separately
  // gives a misleading "missing" message for permission or media failures.
  //
  Status = GetBootManagerPath (mEfiFilePath, (VOID **)&LaunchPath);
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
#ifdef UEFI7_PE_GOP
  if (InstalledTable) {
    Acpi->UninstallAcpiTable (Acpi, TableKey);
    UnlockWinPeGopMode ();
  }
#endif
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
