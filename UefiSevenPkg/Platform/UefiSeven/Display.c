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

#include "Display.h"
#include "Util.h"
#include <Protocol/EdidActive.h>

STATIC EFI_HANDLE  mVbeOutput;


/** Snapshot the active physical mode. GOP owns both Mode and Info. **/
BOOLEAN
ReadGopMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop
  )
{
  CONST EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE    *Mode;
  CONST EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;

  // SetMode may replace either pointer, even on an unsuccessful switch.
  ZeroMem (&mDisplayInfo, sizeof (mDisplayInfo));
  if ((Gop == NULL) || (Gop->Mode == NULL)) {
    return FALSE;
  }

  Mode = Gop->Mode;
  if ((Mode->Info == NULL) || (Mode->SizeOfInfo < sizeof (*Info)) ||
      (Mode->Mode >= Mode->MaxMode)) {
    return FALSE;
  }

  Info = Mode->Info;
  mDisplayInfo.GOP                   = Gop;
  mDisplayInfo.HorizontalResolution  = Info->HorizontalResolution;
  mDisplayInfo.VerticalResolution    = Info->VerticalResolution;
  mDisplayInfo.PixelFormat           = Info->PixelFormat;
  mDisplayInfo.PixelsPerScanLine     = Info->PixelsPerScanLine;
  mDisplayInfo.FrameBufferBase       = Mode->FrameBufferBase;
  mDisplayInfo.FrameBufferSize       = Mode->FrameBufferSize;
  return TRUE;
}


/** Validate both queried and active modes before using 16-bit VBE fields. **/
STATIC
BOOLEAN
UsableLayout (
  IN UINT32                     Width,
  IN UINT32                     Height,
  IN UINT32                     PixelsPerScanLine,
  IN EFI_GRAPHICS_PIXEL_FORMAT  Format
  )
{
  return (Width != 0) && (Height != 0) &&
         (PixelsPerScanLine >= Width) && (PixelsPerScanLine <= MAX_UINT16 / 4) &&
         (Height <= MAX_UINT16) &&
         ((Format == PixelBlueGreenRedReserved8BitPerColor) ||
          (Format == PixelRedGreenBlueReserved8BitPerColor));
}


/** Try an exact timing, or any usable mode if no timing was supplied. **/
EFI_STATUS
SwitchVideoMode (
  IN UINTN  Width,
  IN UINTN  Height
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL          *Gop;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  EFI_STATUS                            Result;
  UINTN                                 Size;
  UINT32                                Index;
  UINT32                                MaxMode;
  UINT32                                Original;
  BOOLEAN                               Match;
  BOOLEAN                               AnyMode;

  Gop = mDisplayInfo.GOP;
  if (!ReadGopMode (Gop) || (Gop->QueryMode == NULL) || (Gop->SetMode == NULL)) {
    return EFI_UNSUPPORTED;
  }
  AnyMode = (Width == 0) && (Height == 0);
  if (CanDescribeVbeMode () && (AnyMode || MatchCurrentResolution (Width, Height))) {
    return EFI_SUCCESS;
  }

  Result = EFI_UNSUPPORTED;
  MaxMode = Gop->Mode->MaxMode;
  // Restore a usable high GOP mode too if no mode fits the VBE address.
  Original = GopFrameFits (MAX_UINT64) ? Gop->Mode->Mode : MaxMode;
  for (Index = 0; Index < MaxMode; Index++) {
    Info = NULL;
    Size = 0;
    if (EFI_ERROR (Gop->QueryMode (Gop, Index, &Size, &Info)) || (Info == NULL)) {
      continue;
    }
    Match = (Size >= sizeof (*Info)) &&
            (AnyMode || ((Info->HorizontalResolution == Width) && (Info->VerticalResolution == Height))) &&
            UsableLayout (Info->HorizontalResolution, Info->VerticalResolution,
                          Info->PixelsPerScanLine, Info->PixelFormat);
    FreePool (Info);
    if (!Match) {
      continue;
    }

    // Only the active mode reports the actual framebuffer address and size.
    Result = Gop->SetMode (Gop, Index);
    if (!ReadGopMode (Gop)) {
      Result = EFI_DEVICE_ERROR;
      break;
    }
    if (!EFI_ERROR (Result)) {
      if (CanDescribeVbeMode () && (AnyMode || MatchCurrentResolution (Width, Height))) {
        return EFI_SUCCESS;
      }
      Result = EFI_UNSUPPORTED;
    }
  }
  if ((Original < MaxMode) && !CanDescribeVbeMode ()) {
    Gop->SetMode (Gop, Original);
    ReadGopMode (Gop);
  }
  return Result;
}


/** Validate the whole visible surface, including scanline padding. **/
BOOLEAN
GopFrameFits (
  IN UINT64  LastAddress
  )
{
  UINT32 Pitch;
  UINT32 Bytes;

  if (!UsableLayout (mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution,
                     mDisplayInfo.PixelsPerScanLine, mDisplayInfo.PixelFormat)) {
    return FALSE;
  }

  // Both factors fit in 16 bits.
  Pitch = mDisplayInfo.PixelsPerScanLine * 4;
  Bytes = Pitch * mDisplayInfo.VerticalResolution;
  return (mDisplayInfo.FrameBufferBase != 0) &&
         (mDisplayInfo.FrameBufferBase <= LastAddress) &&
         (Bytes - 1 <= LastAddress - mDisplayInfo.FrameBufferBase) &&
         (mDisplayInfo.FrameBufferSize >= Bytes);
}


BOOLEAN
CanDescribeVbeMode (
  VOID
  )
{
  return GopFrameFits (MAX_UINT32);
}


/** Only use the active EDID from the same handle as the framebuffer. **/
STATIC
CONST UINT8 *
ActiveEdid (
  IN EFI_HANDLE  Handle
  )
{
  STATIC CONST UINT8        Header[] = { 0, 255, 255, 255, 255, 255, 255, 0 };
  EFI_EDID_ACTIVE_PROTOCOL  *Edid;
  EFI_STATUS                Status;
  UINTN                     Index;
  UINT8                     Sum;

  Edid = NULL;
  Status = gBS->HandleProtocol (Handle, &gEfiEdidActiveProtocolGuid, (VOID **)&Edid);
  if (EFI_ERROR (Status) || (Edid == NULL) || (Edid->Edid == NULL) ||
      (Edid->SizeOfEdid < EDID_BLOCK_SIZE) || (Edid->Edid[18] != 1) ||
      (CompareMem (Edid->Edid, Header, sizeof (Header)) != 0)) {
    return NULL;
  }

  Sum = 0;
  for (Index = 0; Index < EDID_BLOCK_SIZE; Index++) {
    Sum += Edid->Edid[Index];
  }
  return (Sum == 0) ? Edid->Edid : NULL;
}


STATIC
EFI_GRAPHICS_OUTPUT_PROTOCOL *
OutputGop (
  IN EFI_HANDLE  Handle
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;

  Gop = NULL;
  if ((Handle == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop))) {
    return NULL;
  }
  return Gop;
}


/** Put an output back in its previous mode. Does nothing if the mode was not
    changed or has been restored already. **/
VOID
RestoreGopMode (
  IN OUT GOP_BACKUP  *Backup
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  EFI_STATUS                    Status;

  // The output can be gone when the boot manager returns.
  Gop = OutputGop (Backup->Output);
  Backup->Output = NULL;
  if (Gop == NULL) {
    return;
  }
  Status = Gop->SetMode (Gop, Backup->Mode);
  if (EFI_ERROR (Status)) {
    PrintError (L"Cannot return the display to GOP mode %u (%r)\n", Backup->Mode, Status);
  }
}


/** Cache the base block for INT 10h without advertising unavailable extensions. **/
VOID
CopyVbeEdid (
  OUT UINT8  *Block
  )
{
  CONST UINT8  *Data;

  if ((mVbeOutput == NULL) || (OutputGop (mVbeOutput) != mDisplayInfo.GOP)) {
    return;
  }
  Data = ActiveEdid (mVbeOutput);
  if (Data != NULL) {
    CopyMem (Block, Data, EDID_BLOCK_SIZE);
    Block[127] += Block[126];
    Block[126] = 0;
  }
}


/** Use the preferred timing if the monitor supplies a progressive one. Only
    the output that is selected so far stays in another mode, and Backup
    belongs to it. **/
STATIC
BOOLEAN
TryVbeOutput (
  IN     EFI_HANDLE  Handle,
  IN OUT GOP_BACKUP  *Backup
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
  GOP_BACKUP                    Previous;
  CONST UINT8                   *Data;
  UINTN                         Width;
  UINTN                         Height;

  Gop = OutputGop (Handle);
  if (!ReadGopMode (Gop)) {
    return FALSE;
  }
  Previous.Output = Handle;
  Previous.Mode   = Gop->Mode->Mode;

  Width = Height = 0;
  Data = ActiveEdid (Handle);
  // EDID 1.x, preferred timing flag, nonzero pixel clock and no interlace.
  if ((Data != NULL) && ((Data[24] & BIT1) != 0) && ((Data[54] | Data[55]) != 0) &&
      ((Data[71] & BIT7) == 0)) {
    Width  = Data[56] | ((Data[58] & 0xF0) << 4);
    Height = Data[59] | ((Data[61] & 0xF0) << 4);
  }
  if ((Width != 0) && (Height != 0)) {
    SwitchVideoMode (Width, Height);
  }
  if (!CanDescribeVbeMode ()) {
    SwitchVideoMode (0, 0);
  }
  if ((Gop->Mode != NULL) && (Gop->Mode->Mode == Previous.Mode)) {
    Previous.Output = NULL;
  }

  // Remember the first high output but prefer any usable linear VBE
  // mode. Only the PCI checks in PlanVideo can enable planar VGA.
  if (!CanDescribeVbeMode () && ((mVbeOutput != NULL) || !GopFrameFits (MAX_UINT64))) {
    RestoreGopMode (&Previous);
    return FALSE;
  }
  // This output replaces a high one.
  RestoreGopMode (Backup);
  *Backup    = Previous;
  mVbeOutput = Handle;
  return CanDescribeVbeMode ();
}


/** Prefer the console. A console splitter may be BLT-only, so also check
    physical outputs, trying those with active EDID before the others. Backup
    receives the previous mode of the selected output if it was changed. **/
EFI_STATUS
PrepareVbeDisplay (
  OUT GOP_BACKUP  *Backup
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Output;
  EFI_PHYSICAL_ADDRESS          ConsoleBase;
  BOOLEAN                       Splitter = FALSE;
  EFI_HANDLE                    *Handles;
  EFI_STATUS                    Status;
  UINTN                         Count;
  UINTN                         Index;
  UINTN                         Pass;

  mVbeOutput = NULL;
  Backup->Output = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    TryVbeOutput (gST->ConsoleOutHandle, Backup);
    return (mVbeOutput != NULL) ? EFI_SUCCESS : Status;
  }

  // The console splitter can retain a stale mode when a loader programs
  // the physical display directly. Prefer the GOP backing that console.
  ConsoleBase = ReadGopMode (OutputGop (gST->ConsoleOutHandle)) ? mDisplayInfo.FrameBufferBase : 0;
  for (Index = 0; (ConsoleBase != 0) && (Index < Count); Index++) {
    Output = OutputGop (Handles[Index]);
    if ((Handles[Index] != gST->ConsoleOutHandle) && (Output != NULL) && (Output->Mode != NULL) &&
        (Output->Mode->FrameBufferBase == ConsoleBase)) {
      Splitter = TRUE;
      if (TryVbeOutput (Handles[Index], Backup)) {
        goto Found;
      }
    }
  }
  if (!Splitter && TryVbeOutput (gST->ConsoleOutHandle, Backup)) {
    goto Found;
  }
  for (Pass = 0; Pass < 2; Pass++) {
    for (Index = 0; Index < Count; Index++) {
      if ((Handles[Index] != gST->ConsoleOutHandle) && (Handles[Index] != mVbeOutput) &&
          ((ActiveEdid (Handles[Index]) != NULL) == (Pass == 0)) &&
          TryVbeOutput (Handles[Index], Backup)) {
        goto Found;
      }
    }
  }
  FreePool (Handles);
  if ((mVbeOutput != NULL) && ReadGopMode (OutputGop (mVbeOutput)) && GopFrameFits (MAX_UINT64)) {
    return EFI_SUCCESS;
  }
  return EFI_UNSUPPORTED;

Found:
  FreePool (Handles);
  return EFI_SUCCESS;
}


/** Log the mode and the alternatives of the output that PrepareVbeDisplay
    has selected. **/
VOID
PrintVideoInfo (
  VOID
  )
{
  UINT32                                MaxMode;
  UINT32                                i;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *ModeInfo;
  UINTN                                 SizeOfInfo;
  EFI_STATUS                            Status;

  PrintDebug (L"Current mode:\n");
  PrintDebug (L"  HorizontalResolution = %u\n", mDisplayInfo.HorizontalResolution);
  PrintDebug (L"  VerticalResolution = %u\n", mDisplayInfo.VerticalResolution);
  PrintDebug (L"  PixelFormat = %u\n", mDisplayInfo.PixelFormat);
  PrintDebug (L"  PixelsPerScanLine = %u\n", mDisplayInfo.PixelsPerScanLine);
  PrintDebug (L"  FrameBufferBase = %Lx\n", mDisplayInfo.FrameBufferBase);
  PrintDebug (L"  FrameBufferSize = %u\n", mDisplayInfo.FrameBufferSize);

  // Query available modes.
  if (mDisplayInfo.GOP->QueryMode != NULL) {
    MaxMode = mDisplayInfo.GOP->Mode->MaxMode;
    PrintDebug (L"Available modes (MaxMode = %u):\n", MaxMode);
    for (i = 0; i < MaxMode; i++) {
      Status = mDisplayInfo.GOP->QueryMode (mDisplayInfo.GOP, i, &SizeOfInfo, &ModeInfo);
      if (!EFI_ERROR (Status) && (ModeInfo != NULL)) {
        if (SizeOfInfo >= sizeof (*ModeInfo)) {
          PrintDebug (L"  Mode%u: %ux%u\n", i, ModeInfo->HorizontalResolution, ModeInfo->VerticalResolution);
        }
        FreePool (ModeInfo);
      }
    }
  }
}

/** Compare the requested timing with the current GOP snapshot. **/
BOOLEAN
MatchCurrentResolution (
  IN UINTN  Width,
  IN UINTN  Height
  )
{
  return (mDisplayInfo.HorizontalResolution == Width) && (mDisplayInfo.VerticalResolution == Height);
}


VOID
SwitchToText (
  VOID
  )
{
  EFI_CONSOLE_CONTROL_SCREEN_MODE   CurrentMode;
  EFI_STATUS                        Status;
  EFI_CONSOLE_CONTROL_PROTOCOL      *ConsoleControl;

  Status = gBS->LocateProtocol (&gEfiConsoleControlProtocolGuid, NULL, (VOID **)&ConsoleControl);
  if (!EFI_ERROR (Status)) {
    Status = ConsoleControl->GetMode (ConsoleControl, &CurrentMode, NULL, NULL);
    if (!EFI_ERROR (Status) && (CurrentMode != EfiConsoleControlScreenText)) {
      ConsoleControl->SetMode (ConsoleControl, EfiConsoleControlScreenText);
    }
  }
}
