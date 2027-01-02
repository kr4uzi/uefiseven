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
#include "BootConfiguration.h"
#include "Display.h"
#include "Util.h"
#include "Filesystem.h"
#include "Int10hHandler.h"
#include "Version.h"
#include <Guid/GlobalVariable.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Protocol/MemoryAttribute.h>
#include <Protocol/PciIo.h>


/**
  -----------------------------------------------------------------------------
  Variables.
  -----------------------------------------------------------------------------
**/


// Where messages go.
STATIC BOOLEAN          mVerboseMode    = FALSE;
STATIC BOOLEAN          mLogToFile      = FALSE;
STATIC EFI_FILE_HANDLE  mLogFileHandle  = NULL;

// The ExitBootServices notification needs these two.
DISPLAY_INFO  mDisplayInfo;
// VBE_RECORD_MODE and VBE_RECORD_VGA for the handler's record. Leaving boot
// services can only take away the first one.
UINT8         mVideoFlags;
// The card behind the GOP framebuffer and the PCI attributes that it still
// needs for its VGA registers. Valid if FindVgaRegisters has found these.
STATIC EFI_PCI_IO_PROTOCOL  *mVgaPci;
STATIC UINT64               mVgaMissing;


// Whose standard VGA registers can be used.
typedef enum {
  VgaMissing,   // nobody's, or UefiSeven cannot tell
  VgaShared,    // another card answers, perhaps besides this one
  VgaOwn        // those of the card that shows the GOP framebuffer
} VGA_REGISTERS;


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

// Places in page zero.
#define INT10H_VECTOR  ((IVT_ENTRY *)(UINTN)(IVT_ADDRESS + 0x10 * sizeof (IVT_ENTRY)))
#define VIDEO_MODE     ((UINT8 *)(UINTN)(IVT_ADDRESS + BDA_VIDEO_MODE))

// Windows runs INT 10h code on a copy of low memory that holds 0x90000 to
// 0x9FFFF, but nothing between the BIOS data area and that range.
#define HANDLER_PAGE_FIRST  0x90000
#define HANDLER_PAGE_LAST   0x9F000

// The prompts. PrintPrompt takes them as format strings, since only there does
// a line end also return the cursor to the first column. AskToContinue reads
// the key.
#define PROMPT_KEYS \
  L"\n" \
  L"  S  Shut down\n" \
  L"  C  Continue\n"

#define HOW_TO_SKIP(Setting) \
  L"\n" \
  L"To skip this prompt, set " Setting L" in UefiSeven.ini.\n"

// For UefiSeven.ini with an INVALID_LINES.
STATIC CONST CHAR16  mInvalidLines[] =
  L"Mistakes in UefiSeven.ini\n"
  L"\n"
  L"UefiSeven does not understand these lines of its settings file:\n"
  L"\n"
  L"%s"
  L"\n"
  L"Please correct the file. It is in the same folder as UefiSeven. Continuing\n"
  L"ignores these lines. A setting without a valid line has its default value.\n"
  PROMPT_KEYS;

// For a framebuffer above 4 GiB.
STATIC CONST CHAR16  mAbove4g[] =
  L"Display framebuffer above 4 GiB\n"
  L"\n"
  L"The firmware has placed the display framebuffer at a memory address above\n"
  L"4 GiB. This is about the address, not the amount of RAM or video memory.\n"
  L"The display driver built into Windows 7 cannot use such a framebuffer.\n"
  L"The firmware setting behind this is usually called \"Above 4G Decoding\" or\n"
  L"\"Above 4G MMIO\".\n"
  L"\n"
  L"Turning that setting off is the reliable fix. Otherwise Windows has at most\n"
  L"the 640x480 VGA mode, which works only on some cards. On others the screen\n"
  L"stays on the boot picture although Windows is running.\n"
  PROMPT_KEYS
  HOW_TO_SKIP (L"framebuffer_above_4g=continue");

// For a computer without VGA registers, wherever the framebuffer is.
STATIC CONST CHAR16  mNoVga[] =
  L"Graphics card without VGA registers\n"
  L"\n"
  L"UefiSeven has found no standard VGA registers, neither on this graphics card\n"
  L"nor on another one. Windows 7 will probably show no picture until a driver\n"
  L"made for this card is installed. There will be no stop screen (blue screen)\n"
  L"even then.\n"
  L"\n"
  L"UefiSeven cannot change that, and turning off \"Above 4G Decoding\" in the\n"
  L"firmware setup does not help either. The driver can be part of the Windows\n"
  L"image or be installed over the network.\n"
  PROMPT_KEYS
  HOW_TO_SKIP (L"no_vga_registers=continue");

// For firmware that keeps page zero. What Windows needs to start then is the
// matter of the next three.
STATIC CONST CHAR16  mNoPageZero[] =
  L"No video services for Windows 7\n"
  L"\n"
  L"This firmware does not let applications use the first 4 KiB of memory.\n"
  L"Windows 7 looks for its video services there, so UefiSeven cannot provide\n"
  L"them. This is typical of firmware built from EDK II stable202508 or later.\n"
  L"\n"
  L"Continuing starts Windows anyway, but probably without a picture: the screen\n"
  L"stays at \"Starting Windows\" until a display driver made for the graphics\n"
  L"card is installed, for example over the network or in a prepared Windows\n"
  L"image. If the boot configuration of Windows needs a change for this, you are\n"
  L"asked about that next.\n"
  PROMPT_KEYS
  HOW_TO_SKIP (L"page_zero_refused=continue");

// For a boot configuration that lacks the setting.
STATIC CONST CHAR16  mBootConfigurationChange[] =
  L"Windows 7 needs a change to its boot configuration\n"
  L"\n"
  L"On this firmware Windows 7 starts only with a boot configuration that tells\n"
  L"it to leave the first 4 KiB of memory alone. This one does not. UefiSeven can\n"
  L"set \"avoidlowmemory\" to 0x1000 for that. It changes nothing else and makes\n"
  L"a backup first:\n"
  L"\n"
  L"  File    " BCD_PATH L"\n"
  L"  Backup  " BCD_BACKUP_PATH L"\n"
  L"\n"
  L"Windows then starts, but probably without a picture until a display driver\n"
  L"made for the graphics card is installed.\n"
  L"\n"
  L"  S  Shut down\n"
  L"  E  Edit the file and continue\n"
  L"  C  Continue without the change. Windows will not start.\n"
  L"\n"
  L"To always allow this change without a prompt, set\n"
  L"boot_configuration_change=allow in UefiSeven.ini.\n";

// For a file that UefiSeven cannot use or change, with its path, the reason and
// perhaps mOldBackup.
STATIC CONST CHAR16  mBootConfigurationProblem[] =
  L"Windows 7 will probably not start\n"
  L"\n"
  L"On this firmware Windows 7 starts only with a boot configuration that tells\n"
  L"it to leave the first 4 KiB of memory alone. UefiSeven cannot take care of\n"
  L"that because of this file:\n"
  L"\n"
  L"  %s\n"
  L"  %s\n"
  L"\n"
  L"The boot configuration is as it was before. In a running Windows that uses\n"
  L"it, an administrator can make the change with this command:\n"
  L"\n"
  L"  bcdedit /set {globalsettings} avoidlowmemory 0x1000\n"
  L"%s"
  PROMPT_KEYS;

// Not a format string, hence the complete line ends.
STATIC CONST CHAR16  mOldBackup[] =
  L"\r\n"
  L"There is a backup from an earlier change. UefiSeven does not restore it by\r\n"
  L"itself, because it lacks everything that was changed later:\r\n"
  L"\r\n"
  L"  " BCD_BACKUP_PATH L"\r\n";

// For a file that a change has left half-written, with the reason.
STATIC CONST CHAR16  mBootConfigurationDamaged[] =
  L"The boot configuration may be damaged\n"
  L"\n"
  L"UefiSeven could not complete a change of this file and could not restore it\n"
  L"from the backup either. Windows will probably not start.\n"
  L"\n"
  L"  File    " BCD_PATH L"\n"
  L"  Reason  %s\n"
  L"  Backup  " BCD_BACKUP_PATH L"\n"
  L"\n"
  L"UefiSeven tries to restore the file again at the next start. If that does\n"
  L"not help, replace the file by the backup on another computer or in a recovery\n"
  L"environment.\n"
  PROMPT_KEYS;

// Every line end becomes two characters. A text screen has 25 lines.
STATIC_ASSERT (ARRAY_SIZE (mInvalidLines) + sizeof (((INVALID_LINES *)0)->Text) / sizeof (CHAR16) + 25 <=
               DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");
STATIC_ASSERT (ARRAY_SIZE (mAbove4g) + 25 <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");
STATIC_ASSERT (ARRAY_SIZE (mNoVga) + 25 <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");
STATIC_ASSERT (ARRAY_SIZE (mNoPageZero) + 25 <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");
STATIC_ASSERT (ARRAY_SIZE (mBootConfigurationChange) + 25 <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");
// The path and the reason are at most a line each.
STATIC_ASSERT (ARRAY_SIZE (mBootConfigurationProblem) + ARRAY_SIZE (mOldBackup) + 185 <= DEBUG_MESSAGE_LENGTH,
               "Prompt would be cut off");
STATIC_ASSERT (ARRAY_SIZE (mBootConfigurationDamaged) + 105 <= DEBUG_MESSAGE_LENGTH, "Prompt would be cut off");

// The Windows boot manager then leaves the first 4 KiB of memory alone while it
// starts. The GUID is what Windows itself puts into its boot entry, and it must
// come last. Windows writes to this string.
STATIC CHAR16  mAvoidLowMemory[] = L"AVOIDLOWMEMORY=4096 BCDOBJECT={9dea862c-5cdd-4e70-acc1-f32b344d4795}";


/** Check whether the GOP framebuffer belongs to this PCI device. Firmware
    reports host addresses here, including for 64-bit BARs. GOP can start
    inside the framebuffer aperture, not necessarily at BAR 0. **/
STATIC
BOOLEAN
HasFramebuffer (
  IN EFI_PCI_IO_PROTOCOL  *Pci
  )
{
  UINT8                              Bar;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Range;
  UINT64                             Offset;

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
        FreePool (Range);
        return TRUE;
      }
    }
    FreePool (Range);
  }
  return FALSE;
}


/** Find out which PCI attributes have to be enabled before the card answers
    at the standard VGA ports and memory. Changes nothing. Fails if the card
    or a bridge above it does not support one of them. **/
STATIC
BOOLEAN
CanRouteVga (
  IN  EFI_PCI_IO_PROTOCOL  *Pci,
  IN  UINT16               Command,
  OUT UINT64               *Missing
  )
{
  UINT64  Current;
  UINT64  Supported;

  if (EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationGet, 0, &Current)) ||
      EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationSupported, 0, &Supported))) {
    return FALSE;
  }
  *Missing = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY & ~Current;
  // The two differ in the decoding of port aliases, which the handler does
  // not use. They must not be enabled together.
  if ((Current & (EFI_PCI_IO_ATTRIBUTE_VGA_IO | EFI_PCI_IO_ATTRIBUTE_VGA_IO_16)) == 0) {
    *Missing |= ((Supported & EFI_PCI_IO_ATTRIBUTE_VGA_IO_16) != 0) ?
                EFI_PCI_IO_ATTRIBUTE_VGA_IO_16 : EFI_PCI_IO_ATTRIBUTE_VGA_IO;
  }
  // Firmware can have set this bit without the protocol. It is then not ours
  // to clear.
  if ((Command & EFI_PCI_COMMAND_IO_SPACE) == 0) {
    *Missing |= EFI_PCI_IO_ATTRIBUTE_IO;
  }
  return (*Missing & ~Supported) == 0;
}


/** Find out whose standard VGA registers answer. Legacy ports are global, so
    the card that shows the GOP framebuffer has them for itself only if no
    other adapter decodes I/O, not even a legacy VGA device. **/
STATIC
VGA_REGISTERS
FindVgaRegisters (
  VOID
  )
{
  EFI_HANDLE           *Handles;
  EFI_PCI_IO_PROTOCOL  *Pci;
  PCI_TYPE00           Device;
  UINTN                Count;
  UINTN                Index;
  BOOLEAN              Displays;
  BOOLEAN              Own;
  BOOLEAN              Other;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles))) {
    return VgaMissing;
  }
  Own   = FALSE;
  Other = FALSE;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) ||
        EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, sizeof (Device) / sizeof (UINT32), &Device))) {
      Own   = FALSE;
      Other = FALSE;
      break;
    }
    if (!IS_CLASS2 (&Device, PCI_CLASS_DISPLAY, PCI_CLASS_DISPLAY_VGA) && !IS_PCI_OLD_VGA (&Device)) {
      continue;
    }
    Displays = HasFramebuffer (Pci);
    if (Own || !Displays) {
      Other = (BOOLEAN)(Other || Displays || ((Device.Hdr.Command & EFI_PCI_COMMAND_IO_SPACE) != 0));
    } else if (IS_PCI_VGA (&Device) && ((Device.Hdr.HeaderType & HEADER_LAYOUT_CODE) == HEADER_TYPE_DEVICE) &&
               ((Device.Hdr.Command & EFI_PCI_COMMAND_MEMORY_SPACE) != 0) &&
               CanRouteVga (Pci, Device.Hdr.Command, &mVgaMissing)) {
      Own     = TRUE;
      mVgaPci = Pci;
    }
  }
  FreePool (Handles);
  return Other ? VgaShared : (Own ? VgaOwn : VgaMissing);
}


/** Wait for a key without a time limit. Firmware starts a boot option under
    a watchdog, which would reset the computer after 5 minutes. It is armed
    again for what comes next, like the firmware's boot manager does. **/
STATIC
CHAR16
WaitForKey (
  VOID
  )
{
  EFI_INPUT_KEY  Key = { 0, 0 };
  UINTN          EventIndex;

  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex);
  // The firmware reserves the codes up to 0xFFFF.
  gBS->SetWatchdogTimer (5 * 60, 0x10000, 0, NULL);
  gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  return Key.UnicodeChar;
}


/** Wait for the answer to one of the prompts, which is on the screen already.
    Returns FALSE if the user wants to continue and TRUE for the letter Extra,
    if the prompt offers one more. Shutting down does not return. **/
STATIC
BOOLEAN
Ask (
  IN CHAR16  Extra OPTIONAL
  )
{
  CHAR16  Key;

  gST->ConIn->Reset (gST->ConIn, FALSE);
  while (TRUE) {
    Key = CharToUpper (WaitForKey ());
    if (Key == L'C') {
      return FALSE;
    }
    if ((Key == Extra) && (Key != CHAR_NULL)) {
      return TRUE;
    }
    if (Key == L'S') {
      gST->RuntimeServices->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    }
  }
}


/** Wait until the user wants to continue. **/
STATIC
VOID
AskToContinue (
  VOID
  )
{
  Ask (CHAR_NULL);
}


/** Find out what the handler can do with the display, as flags of the
    record. If Windows probably shows no picture, the user is asked once
    whether to go on. Missing VGA registers come first, since no firmware
    setting adds them. **/
EFI_STATUS
PlanVideo (
  IN  CONST SETTINGS  *Settings,
  OUT UINT8           *Flags
  )
{
  VGA_REGISTERS  Vga;
  CONST CHAR16   *Prompt;
  BOOLEAN        Continue;

  // Console activity since selection can have changed the physical surface.
  if (!ReadGopMode (mDisplayInfo.GOP) || !GopFrameFits (MAX_UINT64)) {
    return EFI_UNSUPPORTED;
  }
  Vga    = FindVgaRegisters ();
  *Flags = (UINT8)((CanDescribeVbeMode () ? VBE_RECORD_MODE : 0) | ((Vga == VgaOwn) ? VBE_RECORD_VGA : 0));
  if (Vga == VgaMissing) {
    Prompt   = mNoVga;
    Continue = Settings->ContinueWithoutVga;
  } else if ((*Flags & VBE_RECORD_MODE) == 0) {
    Prompt   = mAbove4g;
    Continue = Settings->ContinueAbove4g;
  } else {
    // Another card's registers are enough for a picture, see
    // docs/windows-int10h-emulator.md. Only the stop screen is lost.
    return EFI_SUCCESS;
  }
  if (!Continue) {
    PrintPrompt (Prompt);
    AskToContinue ();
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
  IN  EFI_PHYSICAL_ADDRESS  Target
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


/** Tell the handler what it can do with the display. Flags are those of
    PlanVideo. A record without the linear mode carries no geometry, so that
    no stale physical address is published. Also runs at ExitBootServices and
    must not call EFI services. **/
VOID
BuildVbeRecord (
  OUT VBE_RECORD  *Destination,
  IN  UINT8       Flags
  )
{
  VBE_RECORD  Record;
  UINTN       Index;

  ZeroMem (&Record, sizeof (Record));
  Record.Flags = Flags;
  if ((Flags & VBE_RECORD_MODE) != 0) {
    Record.Width            = (UINT16)mDisplayInfo.HorizontalResolution;
    Record.Height           = (UINT16)mDisplayInfo.VerticalResolution;
    Record.BytesPerScanLine = (UINT16)(mDisplayInfo.PixelsPerScanLine * 4);
    Record.LfbAddress       = (UINT32)mDisplayInfo.FrameBufferBase;
    Record.VideoMem64K      = (UINT16)MIN (((UINT64)mDisplayInfo.FrameBufferSize - 1) / 65536 + 1, MAX_UINT16);
    if (mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
      Record.Flags |= VBE_RECORD_BGR;
    }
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
  // Nobody can be asked here. A mode that was not offered stays away, even if
  // the loader has moved the framebuffer below 4 GiB. Whatever the loader has
  // selected, the card and the way to its registers are the same.
  if (!ReadGopMode (mDisplayInfo.GOP) || !CanDescribeVbeMode ()) {
    mVideoFlags &= (UINT8)~VBE_RECORD_MODE;
  }
  BuildVbeRecord ((VBE_RECORD *)Context, mVideoFlags);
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

// Everything that UefiSeven has changed for the handler and the launch, in
// this order. Zero means unchanged. RollBack undoes it.
typedef struct {
  GOP_BACKUP            Display;
  EFI_PHYSICAL_ADDRESS  Page;             // reserved for the handler
  UINT64                VgaAttributes;    // enabled on mVgaPci
  VIDEO_ROM_BACKUP      Rom;              // used instead if no page is free
  EFI_EVENT             ModeEvent;
  BOOLEAN               PageZeroChanged;  // the next three are what it held
  VBE_RECORD            OldRecord;
  UINT8                 OldVideoMode;
  IVT_ENTRY             OldVector;
  BOOLEAN               Active;           // the vector leads to the handler
  EFI_HANDLE            LoadedImage;

  // Where the handler and its record are.
  IVT_ENTRY             Vector;
  VBE_RECORD            *Record;
} INSTALLATION;


/** Undo EnableVgaRoute. Does nothing if that has changed nothing. The PCI
    bus driver of EDK II leaves the bridges above the card as they are. **/
STATIC
VOID
RestoreVgaRoute (
  IN OUT UINT64  *Enabled
  )
{
  if ((*Enabled != 0) &&
      EFI_ERROR (mVgaPci->Attributes (mVgaPci, EfiPciIoAttributeOperationDisable, *Enabled, NULL))) {
    PrintError (L"Cannot disable the VGA registers of the card again\n");
  }
  *Enabled = 0;
}


/** Let the card answer at the standard VGA ports and memory, as far as the
    firmware has not done so. Bridges above the card are the task of the PCI
    bus driver. That of EDK II refuses if another card is routed already. **/
STATIC
BOOLEAN
EnableVgaRoute (
  OUT UINT64  *Enabled
  )
{
  EFI_STATUS  Status;
  UINT64      Current;

  PrintDebug (L"PCI attributes to enable for VGA: %Lx\n", mVgaMissing);
  if (mVgaMissing == 0) {
    return TRUE;
  }
  // Also after a failure, since part of them can be enabled then.
  *Enabled = mVgaMissing;
  Status = mVgaPci->Attributes (mVgaPci, EfiPciIoAttributeOperationEnable, mVgaMissing, NULL);
  if (!EFI_ERROR (Status)) {
    Status = mVgaPci->Attributes (mVgaPci, EfiPciIoAttributeOperationGet, 0, &Current);
    if (!EFI_ERROR (Status) && ((mVgaMissing & ~Current) != 0)) {
      Status = EFI_DEVICE_ERROR;
    }
  }
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot enable the VGA registers of the card (%r). There will be no 640x480 VGA mode.\n", Status);
    RestoreVgaRoute (Enabled);
    return FALSE;
  }
  return TRUE;
}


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


VOID
EFIAPI
PrintFuncNameMessage (
  IN        MESSAGE_KIND  Kind,
  IN CONST  CHAR8         *FuncName,
  IN CONST  CHAR16        *FormatString,
  ...
  )
{
  VA_LIST   Marker;
  CHAR16    *Buffer;
  UINTN     BufferSize;
  CHAR8     *AsciiBuffer;
  UINTN     AsciiBufferSize;
  EFI_STATUS Status;

  if ((FuncName == NULL) || (FormatString == NULL) ||
      ((Kind == MessageDebug) && !mVerboseMode && !mLogToFile)) {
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

  if (((Kind != MessageDebug) || mVerboseMode) && (gST != NULL) && (gST->ConOut != NULL)) {
    //
    // Switch to text mode if needed.
    //
    SwitchToText ();

    //
    // Output using appropriate colors. The background is black in each case.
    //
    gST->ConOut->SetAttribute (gST->ConOut, EFI_DARKGRAY);
    if (Kind == MessagePrompt) {
      // Clears the display to the background and moves the cursor to the top
      // left. EDK II's console fills every pixel, so a firmware logo goes too.
      gST->ConOut->ClearScreen (gST->ConOut);
    } else {
      AsciiPrint ("%.10a ", FuncName);
    }
    gST->ConOut->SetAttribute (gST->ConOut, (Kind == MessageDebug) ? EFI_LIGHTGRAY : EFI_YELLOW);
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


/** Find the volume that UefiSeven was started from and its path there. **/
STATIC
EFI_STATUS
LocateSelf (
  IN  EFI_HANDLE       ImageHandle,
  OUT EFI_HANDLE       *Device,
  OUT EFI_FILE_HANDLE  *Volume,
  OUT CHAR16           **Path
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *Self;
  EFI_FILE_IO_INTERFACE      *FileSystem;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Self);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to locate EFI_LOADED_IMAGE_PROTOCOL, aborting\n");
    return Status;
  }
  *Device = Self->DeviceHandle;

  Status = gBS->HandleProtocol (*Device, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to find simple file system protocol (error: %r)\n", Status);
    return Status;
  }
  Status = FileSystem->OpenVolume (FileSystem, Volume);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to open volume (error: %r)\n", Status);
    return Status;
  }

  *Path = ConvertDevicePathToText (Self->FilePath, FALSE, FALSE);
  if ((*Path == NULL) || (PathCleanUpDirectories (*Path) == NULL)) {
    PrintError (L"Unable to locate self-path, aborting\n");
    return EFI_NOT_FOUND;
  }
  return EFI_SUCCESS;
}


/** Read UefiSeven.ini from the directory that UefiSeven is in. Without the
    file every setting has its default. **/
STATIC
VOID
ReadIniFile (
  IN  EFI_FILE_HANDLE  Volume,
  IN  CHAR16           *OwnPath,
  OUT SETTINGS         *Settings,
  OUT INVALID_LINES    *Invalid
  )
{
  EFI_STATUS  Status;
  CHAR16      *FilePath;
  CHAR8       *File;
  UINTN       Length;

  ReadSettings (NULL, 0, Settings, Invalid);
  Status = GetFilenameInSameDirectory (OwnPath, L"UefiSeven.ini", (VOID **)&FilePath);
  if (!EFI_ERROR (Status)) {
    Status = FileRead (Volume, FilePath, (VOID **)&File, &Length);
    FreePool (FilePath);
  }
  if (!EFI_ERROR (Status)) {
    ReadSettings (File, Length, Settings, Invalid);
    FreePool (File);
  } else if (Status != EFI_NOT_FOUND) {
    PrintError (L"Cannot read UefiSeven.ini (%r). Every setting has its default value.\n", Status);
  }
}


/** Read the settings and prepare the log, so that every later message goes
    where the user wants it. Mistakes in the settings come first. **/
STATIC
VOID
ReadConfiguration (
  IN  EFI_FILE_HANDLE  Volume,
  IN  CHAR16           *OwnPath,
  OUT SETTINGS         *Settings
  )
{
  EFI_STATUS     Status;
  CHAR16         *LogFilePath;
  EFI_INPUT_KEY  Key;
  INVALID_LINES  Invalid;

  ReadIniFile (Volume, OwnPath, Settings, &Invalid);
  mVerboseMode = Settings->Verbose;
  if (Settings->LogFile) {
    Status = GetFilenameInSameDirectory (OwnPath, L"UefiSeven.log", (VOID **)&LogFilePath);
    if (!EFI_ERROR (Status)) {
      Status = OpenEmptyFile (Volume, LogFilePath, &mLogFileHandle);
      FreePool (LogFilePath);
    }
    if (EFI_ERROR (Status)) {
      PrintError (L"Cannot open UefiSeven.log next to the EFI loader (%r)\n", Status);
    } else {
      mLogToFile = TRUE;
    }
  }

  // Pressing 'v' also turns on verbose mode.
  if (!mVerboseMode) {
    Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    mVerboseMode = (BOOLEAN)(!EFI_ERROR (Status) && (Key.UnicodeChar == L'v'));
  }

  if (Invalid.Count != 0) {
    PrintPrompt (mInvalidLines, Invalid.Text);
    AskToContinue ();
  }
}


STATIC
VOID
PrintBanner (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_GUID    Global = EFI_GLOBAL_VARIABLE;
  UINT8       Enabled;
  UINTN       Size = sizeof (Enabled);

  PrintDebug (L"UefiSeven %s\n", VERSION);
  if (mLogToFile || mVerboseMode) {
    Status = gST->RuntimeServices->GetVariable (L"SecureBoot", &Global, NULL, &Size, &Enabled);
    if (!EFI_ERROR (Status) && (Size == sizeof (Enabled))) {
      PrintDebug (L"SecureBoot=%u\n", (UINT32)Enabled);
    }
  }
  if (mVerboseMode) {
    PrintDebug (L"You are running in verbose mode, press Enter to continue\n");
    WaitForEnter (FALSE);
  }
}


/** Whether a page zero that is not ours may be read. Firmware that catches
    null pointers leaves it unmapped, so that even a read is fatal. **/
STATIC
BOOLEAN
IsPageZeroReadable (
  VOID
  )
{
  EFI_MEMORY_ATTRIBUTE_PROTOCOL  *Memory;
  UINT64                         Attributes;

  // Firmware without the protocol can have a CSM, whose handler must be
  // found. Nothing else tells whether it has unmapped the page.
  if (EFI_ERROR (gBS->LocateProtocol (&gEfiMemoryAttributeProtocolGuid, NULL, (VOID **)&Memory))) {
    return TRUE;
  }
  // EDK II can also report unmapped memory by an error.
  return !EFI_ERROR (Memory->GetMemoryAttributes (Memory, IVT_ADDRESS, EFI_PAGE_SIZE, &Attributes)) &&
         ((Attributes & EFI_MEMORY_RP) == 0);
}


/** Whether there is an INT 10h handler already and it stays. **/
STATIC
BOOLEAN
KeepExistingHandler (
  IN EFI_STATUS      PageZeroStatus,
  IN CONST SETTINGS  *Settings
  )
{
  IVT_ENTRY  Entry;

  // A replacement can only be forced on a page that is ours.
  if (EFI_ERROR (PageZeroStatus) ? IsPageZeroReadable () : !Settings->ReplaceExistingHandler) {
    Entry = *INT10H_VECTOR;
    if (HasVideoHandler (Entry)) {
      PrintDebug (L"Preserving existing Int10h handler at %04x:%04x\n", Entry.Segment, Entry.Offset);
      return TRUE;
    }
  }
  return FALSE;
}


/** Whether the memory map lists page zero as free. The Windows boot manager
    takes the lowest free page, and fails if the firmware then refuses it. **/
STATIC
BOOLEAN
IsPageZeroListedAsFree (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  MapSize = 0;
  UINTN                  MapKey;
  UINTN                  DescriptorSize;
  UINT32                 DescriptorVersion;
  UINTN                  Offset;
  EFI_MEMORY_DESCRIPTOR  *Range;
  BOOLEAN                Free = FALSE;

  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return TRUE;
  }
  // The allocation itself can split a range.
  MapSize += 2 * DescriptorSize;
  Map      = AllocatePool (MapSize);
  if (Map == NULL) {
    return TRUE;
  }
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescriptorSize, &DescriptorVersion);
  for (Offset = 0; !EFI_ERROR (Status) && (Offset < MapSize); Offset += DescriptorSize) {
    Range = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    if ((Range->PhysicalStart == IVT_ADDRESS) && (Range->Type == EfiConventionalMemory)) {
      Free = TRUE;
    }
  }
  FreePool (Map);
  return (BOOLEAN)(Free || EFI_ERROR (Status));
}


/** Say in plain words why a file cannot be used. **/
STATIC
CONST CHAR16 *
ExplainFileError (
  IN EFI_STATUS  Status
  )
{
  switch (Status) {
    case EFI_NOT_FOUND:
      return L"The file does not exist.";
    case EFI_VOLUME_CORRUPTED:
    case EFI_BAD_BUFFER_SIZE:
      return L"The file is damaged or has a form that UefiSeven does not know.";
    case EFI_ACCESS_DENIED:
    case EFI_WRITE_PROTECTED:
      return L"The file or its drive is write-protected.";
    case EFI_VOLUME_FULL:
      return L"The drive is full.";
    default:
      return L"The firmware cannot read or write the file.";
  }
}


/** Say that the boot configuration is as it was before, and why. **/
STATIC
VOID
ReportUnchanged (
  IN CONST CHAR16  *Path,
  IN EFI_STATUS    Status,
  IN BOOLEAN       HasBackup
  )
{
  PrintDebug (L"Nothing changed, '%s' failed (%r)\n", Path, Status);
  PrintPrompt (mBootConfigurationProblem, Path, ExplainFileError (Status), HasBackup ? mOldBackup : L"");
  AskToContinue ();
}


STATIC
VOID
ReportDamaged (
  IN EFI_STATUS  Status
  )
{
  PrintPrompt (mBootConfigurationDamaged, ExplainFileError (Status));
  AskToContinue ();
}


/** Make sure that the boot configuration tells Windows to leave page zero
    alone. Only the user can allow a change, here or in the settings. What goes
    wrong is undone without asking. **/
STATIC
VOID
PrepareBootConfiguration (
  IN EFI_FILE_HANDLE  Volume,
  IN CONST SETTINGS   *Settings
  )
{
  EFI_STATUS          Status;
  EFI_STATUS          RestoreStatus;
  BOOT_CONFIGURATION  Configuration;

  Status = RecoverBootConfiguration (Volume);
  if (EFI_ERROR (Status)) {
    ReportDamaged (Status);
    return;
  }

  Status = ReadBootConfiguration (Volume, &Configuration);
  if (EFI_ERROR (Status)) {
    // A backup can only help if the file is not understood.
    ReportUnchanged (BCD_PATH, Status, (Configuration.Changes.Count == 0) && HasBootConfigurationBackup (Volume));
    goto Exit;
  }
  if (Configuration.Changes.Count == 0) {
    PrintDebug (L"The boot configuration has avoidlowmemory already\n");
    goto Exit;
  }

  if (!Settings->AllowBootConfigurationChange) {
    PrintPrompt (mBootConfigurationChange);
    if (!Ask (L'E')) {
      PrintDebug (L"The user has not allowed the change of the boot configuration\n");
      goto Exit;
    }
  }
  Status = BackUpBootConfiguration (Volume, &Configuration);
  if (EFI_ERROR (Status)) {
    ReportUnchanged (BCD_BACKUP_PATH, Status, FALSE);
    goto Exit;
  }
  Status = WriteBootConfiguration (Volume, &Configuration);
  PrintDebug (L"Set avoidlowmemory in the boot configuration (%r)\n", Status);
  if (EFI_ERROR (Status)) {
    RestoreStatus = RestoreBootConfiguration (Volume, &Configuration);
    PrintDebug (L"Restored the boot configuration (%r)\n", RestoreStatus);
    if (EFI_ERROR (RestoreStatus)) {
      ReportDamaged (RestoreStatus);
    } else {
      ReportUnchanged (BCD_PATH, Status, FALSE);
    }
  }

Exit:
  FreeBootConfiguration (&Configuration);
}


/** Prepare a start without page zero and so without a handler, if the user
    wants that. **/
STATIC
VOID
PrepareWithoutPageZero (
  IN EFI_FILE_HANDLE  Volume,
  IN CONST SETTINGS   *Settings
  )
{
  if (!Settings->ContinueWithoutPageZero) {
    PrintPrompt (mNoPageZero);
    AskToContinue ();
  }
  if (IsPageZeroListedAsFree ()) {
    PrepareBootConfiguration (Volume, Settings);
  } else {
    PrintDebug (L"Page zero is in use. Windows needs no boot configuration change.\n");
  }
}


/** Select the output that the handler describes. **/
STATIC
BOOLEAN
PrepareDisplay (
  IN OUT INSTALLATION  *State
  )
{
  EFI_STATUS  Status;

  Status = PrepareVbeDisplay (&State->Display);
  if (EFI_ERROR (Status)) {
    PrintError (L"No usable GOP framebuffer (%r). Skipping the video shim.\n", Status);
    return FALSE;
  }
  if (mVerboseMode || mLogToFile) {
    PrintVideoInfo ();
  }
  return TRUE;
}


/** Choose the place for the handler, find out what it can do with the
    display, and copy it there. Nothing leads to it yet. **/
STATIC
EFI_STATUS
PlaceHandler (
  IN     CONST SETTINGS  *Settings,
  IN OUT INSTALLATION    *State
  )
{
  EFI_STATUS            Status;
  EFI_PHYSICAL_ADDRESS  Target;
  UINT8                 Image[sizeof (INT10H_HANDLER)];

  // A reserved page leaves the video ROM untouched on systems with free
  // low RAM.
  Status = ReserveHandlerPage (&Target);
  if (!EFI_ERROR (Status)) {
    State->Page   = Target;
    State->Record = (VBE_RECORD *)(UINTN)(Target + VBE_RECORD_OFFSET);
    PrintDebug (L"Reserved a low memory page for Int10h at %Lx\n", Target);
  } else {
    Target        = VGA_ROM_ADDRESS;
    State->Record = (VBE_RECORD *)(UINTN)(IVT_ADDRESS + BDA_VBE_RECORD);
    PrintDebug (L"No low memory page (%r). Trying the fixed video ROM location.\n", Status);
  }
  State->Vector.Segment = (UINT16)(Target >> 4);
  State->Vector.Offset  = VBE_ENTRY_OFFSET;

  Status = PlanVideo (Settings, &mVideoFlags);
  if (!EFI_ERROR (Status)) {
    if (((mVideoFlags & VBE_RECORD_VGA) != 0) && !EnableVgaRoute (&State->VgaAttributes)) {
      mVideoFlags &= (UINT8)~VBE_RECORD_VGA;
    }
    Status = BuildVbeImage (Image, sizeof (Image), Target);
  }
  if (EFI_ERROR (Status)) {
    // The surface changed after selection.
    PrintError (L"Cannot build VBE image (%r), leaving vector unchanged\n", Status);
    return Status;
  }
  PrintDebug (L"Video plan: %s, %s\n",
    ((mVideoFlags & VBE_RECORD_MODE) != 0) ? L"linear VBE mode" : L"framebuffer above 4 GiB, no VBE modes",
    ((mVideoFlags & VBE_RECORD_VGA) != 0) ? L"VGA mode 12h on request" : L"no VGA registers of its own");

  if (State->Page == 0) {
    Status = OpenVideoRom (&State->Rom);
    if (EFI_ERROR (Status)) {
      PrintError (L"No low memory page or writable video ROM available\n");
      return Status;
    }
  }
  if (!WriteAndVerify ((VOID *)(UINTN)Target, Image, sizeof (Image))) {
    PrintError (L"Int10h image readback failed, leaving vector unchanged\n");
    return EFI_DEVICE_ERROR;
  }
  if ((State->Page == 0) && EFI_ERROR (EnsureMemoryLock (Target, (UINT32)VGA_ROM_SIZE, LOCK))) {
    PrintDebug (L"Unable to lock VGA ROM memory at %Lx\n", Target);
  }
  return EFI_SUCCESS;
}


/** Write the record, keep it current until boot services end and point the
    INT 10h vector to the handler. **/
STATIC
EFI_STATUS
ActivateHandler (
  IN OUT INSTALLATION  *State
  )
{
  EFI_STATUS  Status;

  // Nothing but the record changes from here on, even if the GOP mode does.
  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, RefreshVbeRecord,
                            State->Record, &State->ModeEvent);
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot track the final GOP mode (%r)\n", Status);
    return Status;
  }

  CopyMem (&State->OldRecord, State->Record, sizeof (State->OldRecord));
  State->OldVideoMode    = *VIDEO_MODE;
  State->OldVector       = *INT10H_VECTOR;
  State->PageZeroChanged = TRUE;

  BuildVbeRecord (State->Record, mVideoFlags);
  // Firmware can leave anything in the BIOS data area, including 12h.
  *VIDEO_MODE = VIDEO_MODE_NONE;
  if (!WriteAndVerify (INT10H_VECTOR, &State->Vector, sizeof (State->Vector))) {
    PrintError (L"Int10h IVT readback failed\n");
    return EFI_DEVICE_ERROR;
  }
  State->Active = TRUE;
  PrintDebug (L"Int10h IVT entry modified to point at %04x:%04x\n", State->Vector.Segment, State->Vector.Offset);
  PrintDebug (L"Pre-boot Int10h sanity check success\n");
  return EFI_SUCCESS;
}


/** Undo what State records, last change first, unless Windows has taken
    over. Runs after a failed step and again when the boot manager returns,
    so everything is undone only once. **/
STATIC
VOID
RollBack (
  IN OUT INSTALLATION  *State
  )
{
  if (State->LoadedImage != NULL) {
    // An image that did run is gone, and firmware rejects its handle.
    gBS->UnloadImage (State->LoadedImage);
    State->LoadedImage = NULL;
  }
  if (State->ModeEvent != NULL) {
    gBS->CloseEvent (State->ModeEvent);
    State->ModeEvent = NULL;
  }
  // Do not leave a dangling vector, or take the handler away if the child
  // installed another one. The GOP mode that it describes stays as well.
  if (State->Active && (CompareMem (INT10H_VECTOR, &State->Vector, sizeof (State->Vector)) != 0)) {
    return;
  }
  State->Active = FALSE;
  if (State->PageZeroChanged) {
    *INT10H_VECTOR = State->OldVector;
    *VIDEO_MODE    = State->OldVideoMode;
    CopyMem (State->Record, &State->OldRecord, sizeof (State->OldRecord));
    State->PageZeroChanged = FALSE;
  }
  RestoreVideoRom (&State->Rom);
  RestoreVgaRoute (&State->VgaAttributes);
  if (State->Page != 0) {
    gBS->FreePages (State->Page, 1);
    State->Page = 0;
  }
  // Also if the child has selected another mode, since firmware goes on.
  RestoreGopMode (&State->Display);
}


/** Start <own name>.original.efi. Returns only if that returns or fails. **/
STATIC
EFI_STATUS
LaunchBootManager (
  IN  EFI_HANDLE  Device,
  IN  CHAR16      *OwnPath,
  IN  CHAR16      *LoadOptions OPTIONAL,
  OUT EFI_HANDLE  *Image
  )
{
  EFI_STATUS     Status;
  CHAR16         *LaunchPath;
  EFI_INPUT_KEY  Key;

  //
  // Let LoadImage report the actual error. Opening the path separately
  // gives a misleading "missing" message for permission or media failures.
  //
  Status = ChangeExtension (OwnPath, L"original.efi", (VOID **)&LaunchPath);
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot determine the original boot manager path (%r)\n", Status);
    return Status;
  }

  //
  // Make it possible to enter Windows Boot Manager. In verbose mode, Launch
  // waits and leaves the time to press F8.
  //
  if (!mVerboseMode) {
    Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    if (!EFI_ERROR (Status) && (Key.ScanCode == SCAN_F8)) {
      PrintPrompt (
        L"F8 keypress detected, switching to text mode\n"
        L"Press Enter to continue and then immediately press F8 again\n"
        );
      WaitForEnterAndStall (FALSE);
    }
  }

  Status = Launch (Device, LaunchPath, LoadOptions, mVerboseMode ? &WaitForEnterAndStall : NULL, Image);
  FreePool (LaunchPath);
  return Status;
}


/**
  The entry point for the application.

  @param[in] ImageHandle    The firmware allocated handle for the EFI image.
  @param[in] SystemTable    A pointer to the EFI System Table.

  @retval EFI_SUCCESS       The boot manager was started and has returned
                            without an error.
  @retval other             Some error occured during execution.

**/
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_SYSTEM_TABLE   *SystemTable
  )
{
  EFI_STATUS            Status;
  EFI_STATUS            PageZeroStatus;
  EFI_PHYSICAL_ADDRESS  PageZero = IVT_ADDRESS;
  EFI_HANDLE            Device;
  EFI_FILE_HANDLE       Volume   = NULL;
  CHAR16                *OwnPath = NULL;
  CHAR16                *LoadOptions = NULL;
  SETTINGS              Settings;
  INSTALLATION          State;

  //
  // Windows reads the INT 10h vector and the BIOS data area after
  // ExitBootServices, hence reserved memory.
  // Hold an acquired page zero through Launch even if video setup fails.
  // Nobody else can change the vector then. Never free a firmware-owned page.
  //
  PageZeroStatus = gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, 1, &PageZero);
  ZeroMem (&State, sizeof (State));

  Status = LocateSelf (ImageHandle, &Device, &Volume, &OwnPath);
  if (!EFI_ERROR (Status)) {
    ReadConfiguration (Volume, OwnPath, &Settings);
    PrintBanner ();

    if (KeepExistingHandler (PageZeroStatus, &Settings)) {
      // Windows has what it needs.
    } else if (EFI_ERROR (PageZeroStatus)) {
      PrintDebug (L"Cannot allocate page zero (%r), installing no Int10h handler\n", PageZeroStatus);
      PrepareWithoutPageZero (Volume, &Settings);
      LoadOptions = mAvoidLowMemory;
    } else if (!PrepareDisplay (&State) ||
               EFI_ERROR (PlaceHandler (&Settings, &State)) ||
               EFI_ERROR (ActivateHandler (&State))) {
      // Windows is also started if the display does not allow a handler.
      RollBack (&State);
    }

    Status = LaunchBootManager (Device, OwnPath, LoadOptions, &State.LoadedImage);
    RollBack (&State);
    if (EFI_ERROR (Status)) {
      // Restoring the GOP mode has cleared the earlier message, if any.
      PrintError (L"The original boot manager for '%s' failed (%r)\n", OwnPath, Status);
    }
  }

  // A handler that is still active is found through page zero.
  if (!EFI_ERROR (PageZeroStatus) && !State.Active) {
    gBS->FreePages (PageZero, 1);
  }
  if (OwnPath != NULL) {
    FreePool (OwnPath);
  }
  if (mLogFileHandle != NULL) {
    mLogFileHandle->Close (mLogFileHandle);
  }
  if (Volume != NULL) {
    Volume->Close (Volume);
  }
  // The caller can be a UEFI shell, which does not expect a watchdog.
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  return Status;
}
