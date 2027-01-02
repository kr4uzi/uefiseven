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

#ifndef __UEFI_SEVEN_H
#define __UEFI_SEVEN_H


/**
  -----------------------------------------------------------------------------
  Includes.
  -----------------------------------------------------------------------------
**/

#include <Uefi.h>

#include <IndustryStandard/LegacyVgaBios.h>

#include <Protocol/LegacyRegion.h>
#include <Protocol/LegacyRegion2.h>
#include <Protocol/LoadedImage.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include "Settings.h"


/**
  -----------------------------------------------------------------------------
  Type definitions and enums.
  -----------------------------------------------------------------------------
**/

#pragma pack(1)
typedef struct {
  UINT16  Offset;
  UINT16  Segment;
} IVT_ENTRY;

// What the INT 10h handler is told about the display. It reads these 16
// bytes through the far pointer in its image on every call. The layout is
// shared with Int10hHandler.asm. Unused bytes are zero.
typedef struct {
  UINT16  Width;
  UINT16  Height;
  UINT16  BytesPerScanLine;
  UINT32  LfbAddress;
  UINT16  VideoMem64K;
  UINT8   Flags;
  UINT8   Reserved[2];
  UINT8   Check;        // brings the sum of all bytes to VBE_RECORD_SUM
} VBE_RECORD;
#pragma pack()

#define VBE_RECORD_MODE  BIT0   // the linear mode is offered
#define VBE_RECORD_BGR   BIT1   // blue is the lowest byte of a pixel
#define VBE_RECORD_VGA   BIT2   // the card's VGA registers can be reached

// Not a multiple of 16, so 16 equal bytes never pass for a record.
#define VBE_RECORD_SUM  0x5A

typedef enum {
  LOCK,
  UNLOCK
} MEMORY_LOCK_OPERATION;


/**
  -----------------------------------------------------------------------------
  Local method signatures.
  -----------------------------------------------------------------------------
**/

BOOLEAN
CanWriteAtAddress (
  IN  EFI_PHYSICAL_ADDRESS    Address
  );

EFI_STATUS
EnsureMemoryLock (
  IN  EFI_PHYSICAL_ADDRESS    Address,
  IN  UINT32                  Length,
  IN  MEMORY_LOCK_OPERATION   Operation
  );

// Fixed places in the handler image, shared with Int10hHandler.asm.
#define VBE_RECORD_OFFSET          0x200   // the VBE_RECORD, unused in the video ROM area
#define VBE_RECORD_POINTER_OFFSET  0x210   // far pointer to the VBE_RECORD in use
#define VBE_ENTRY_OFFSET           0x214

EFI_STATUS
PlanVideo (
  IN  CONST SETTINGS  *Settings,
  OUT UINT8           *Flags
  );

EFI_STATUS
ReserveHandlerPage (
  OUT EFI_PHYSICAL_ADDRESS  *Page
  );

EFI_STATUS
BuildVbeImage (
  OUT UINT8                 *Image,
  IN  UINTN                 Capacity,
  IN  EFI_PHYSICAL_ADDRESS  Target
  );

VOID
BuildVbeRecord (
  OUT VBE_RECORD  *Destination,
  IN  UINT8       Flags
  );

VOID
EFIAPI
RefreshVbeRecord (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  );

VOID
WaitForEnter (
  IN  BOOLEAN   PrintMessage
  );

VOID
WaitForEnterAndStall (
  IN  BOOLEAN   PrintMessage
  );

/**
  -----------------------------------------------------------------------------
  Constants.
  -----------------------------------------------------------------------------
**/

STATIC CONST  CHAR8                 VENDOR_NAME[]       = "UefiSeven";
STATIC CONST  CHAR8                 PRODUCT_NAME[]      = "Emulated VGA";
STATIC CONST  CHAR8                 PRODUCT_REVISION[]  = "OVMF Int10h (fake)";
STATIC CONST  EFI_PHYSICAL_ADDRESS  VGA_ROM_ADDRESS     = 0xC0000;
STATIC CONST  EFI_PHYSICAL_ADDRESS  IVT_ADDRESS         = 0x00000;
STATIC CONST  UINTN                 VGA_ROM_SIZE        = 0x10000;


#endif
