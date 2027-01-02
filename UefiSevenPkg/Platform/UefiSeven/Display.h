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

#ifndef __DISPLAY_H
#define __DISPLAY_H


/**
  -----------------------------------------------------------------------------
  Includes.
  -----------------------------------------------------------------------------
**/

#include <Uefi.h>

#include <Protocol/GraphicsOutput.h>
#include <Protocol/ConsoleControl.h>

#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>


/**
  -----------------------------------------------------------------------------
  Type definitions.
  -----------------------------------------------------------------------------
**/

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *GOP;
  UINT32                        HorizontalResolution;
  UINT32                        VerticalResolution;
  EFI_GRAPHICS_PIXEL_FORMAT     PixelFormat;
  UINT32                        PixelsPerScanLine;
  EFI_PHYSICAL_ADDRESS          FrameBufferBase;
  UINTN                         FrameBufferSize;
} DISPLAY_INFO;

// An output whose GOP mode was changed, and the mode it had before. No
// output means unchanged.
typedef struct {
  EFI_HANDLE  Output;
  UINT32      Mode;
} GOP_BACKUP;


/**
  -----------------------------------------------------------------------------
  Exported method signatures.
  -----------------------------------------------------------------------------
**/

VOID
PrintVideoInfo (
  VOID
  );

VOID
SwitchToText (
  VOID
  );

EFI_STATUS
SwitchVideoMode (
  IN UINTN  Width,
  IN UINTN  Height
  );

BOOLEAN
ReadGopMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop
  );

BOOLEAN
GopFrameFits (
  IN UINT64  LastAddress
  );

BOOLEAN
CanDescribeVbeMode (
  VOID
  );

#define EDID_BLOCK_SIZE  128

VOID
CopyVbeEdid (
  OUT UINT8  *Block
  );

VOID
RestoreGopMode (
  IN OUT GOP_BACKUP  *Backup
  );

EFI_STATUS
PrepareVbeDisplay (
  OUT GOP_BACKUP  *Backup
  );

BOOLEAN
MatchCurrentResolution (
  IN UINTN  Width,
  IN UINTN  Height
  );


/**
  -----------------------------------------------------------------------------
  Imported global variables.
  -----------------------------------------------------------------------------
**/

extern DISPLAY_INFO  mDisplayInfo;


#endif
