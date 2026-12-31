/** Opt-in X64 lab build only. No firmware services run after handoff. **/
#ifdef UEFI7_PE_GOP
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Guid/Acpi.h>
#include "Display.h"
#include "WinPeGop.h"
#include "Util.h"
#include <Protocol/PciIo.h>
#include "u7gop.hex"

#define FB_TEMPLATE_BASE   0xBAD0FD0000000000ULL
#define FB_TEMPLATE_BYTES  0x300000U
// The geometry buffer is also returned to WMI clients to identify the ABI.
STATIC CONST UINT8 GeometryTemplate[] = {
  'U', '7', 'F', 'B', 'v', '2', 0, 0,
  0xAA, 0xAA, 0xAA, 0xAA, 0xBB, 0xBB, 0xBB, 0xBB,
  0xCC, 0xCC, 0xCC, 0xCC, 0xDD, 0xDD, 0xDD, 0xDD
};

// Use host physical ranges reported by PCI I/O, independent of BAR number,
// PCI ID, and address width. Only an enabled display controller may own
// the entire visible surface. Do not assign or modify its BARs.
STATIC
BOOLEAN
HasFrameBufferBar (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINT32 Bytes
  )
{
  EFI_HANDLE                         *Handles;
  EFI_PCI_IO_PROTOCOL                *Pci;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Range;
  PCI_TYPE00                         Config;
  UINTN                              Count;
  UINTN                              Index;
  UINTN                              Matches;
  UINT8                              Bar;
  UINT64                             Offset;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }
  Matches = 0;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) ||
        EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, sizeof (Config) / sizeof (UINT32), &Config)) ||
        (!IS_PCI_DISPLAY (&Config) && !IS_PCI_OLD_VGA (&Config)) ||
        ((Config.Hdr.Command & EFI_PCI_COMMAND_MEMORY_SPACE) == 0)) {
      continue;
    }
    for (Bar = 0; Bar < 6; Bar++) {
      Range = NULL;
      if (EFI_ERROR (Pci->GetBarAttributes (Pci, Bar, NULL, (VOID **)&Range)) || (Range == NULL)) {
        continue;
      }
      if ((Range->Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR) &&
          (Range->Len == sizeof (*Range) - 3) &&
          (Range->ResType == ACPI_ADDRESS_SPACE_TYPE_MEM) &&
          (Range->AddrLen >= Bytes) &&
          (Range->AddrRangeMin <= MAX_UINT64 - (Range->AddrLen - 1)) &&
          (Base >= Range->AddrRangeMin)) {
        Offset = Base - Range->AddrRangeMin;
        if (Offset <= Range->AddrLen - Bytes) {
          Matches++;
        }
      }
      FreePool (Range);
    }
  }
  FreePool (Handles);
  return (Matches == 1);
}

// ACPI 2.0+ uses the DSDT revision to determine the global AML integer
// width. A revision-1 DSDT would truncate an address above 4 GiB even
// when our SSDT contains QWordMemory. Never change the firmware's DSDT.
STATIC
BOOLEAN
Has64BitAml (
  VOID
  )
{
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *Rsdp;
  EFI_ACPI_DESCRIPTION_HEADER *Root;
  EFI_ACPI_DESCRIPTION_HEADER *Dsdt;
  EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *Fadt;
  UINTN Offset;
  UINTN EntrySize;
  UINT64 Address;

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiAcpi20TableGuid, (VOID **)&Rsdp)) ||
      (Rsdp == NULL) || (Rsdp->Signature != EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER_SIGNATURE) ||
      (Rsdp->Revision < 2) || (Rsdp->Length < sizeof (*Rsdp))) {
    return FALSE;
  }
  Address = Rsdp->XsdtAddress;
  EntrySize = sizeof (UINT64);
  if (Address == 0) {
    Address = Rsdp->RsdtAddress;
    EntrySize = sizeof (UINT32);
  }
  if (Address == 0) {
    return FALSE;
  }
  Root = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Address;
  if ((Root->Signature != (EntrySize == sizeof (UINT64) ?
         EFI_ACPI_2_0_EXTENDED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE :
         EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_TABLE_SIGNATURE)) ||
      (Root->Length < sizeof (*Root)) ||
      ((Root->Length - sizeof (*Root)) % EntrySize != 0)) {
    return FALSE;
  }
  for (Offset = sizeof (*Root); Offset < Root->Length; Offset += EntrySize) {
    Address = (EntrySize == sizeof (UINT64)) ?
      ReadUnaligned64 ((UINT64 *)((UINT8 *)Root + Offset)) :
      ReadUnaligned32 ((UINT32 *)((UINT8 *)Root + Offset));
    if (Address == 0) {
      continue;
    }
    Fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *)(UINTN)Address;
    if (Fadt->Header.Signature != EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
      continue;
    }
    if (Fadt->Header.Length < OFFSET_OF (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE, Dsdt) + sizeof (Fadt->Dsdt)) {
      return FALSE;
    }
    Address = 0;
    if (Fadt->Header.Length >= OFFSET_OF (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE, XDsdt) + sizeof (Fadt->XDsdt)) {
      Address = ReadUnaligned64 (&Fadt->XDsdt);
    }
    if (Address == 0) {
      Address = Fadt->Dsdt;
    }
    if (Address == 0) {
      return FALSE;
    }
    Dsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Address;
    return (Dsdt->Signature == EFI_ACPI_2_0_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) &&
           (Dsdt->Length >= sizeof (*Dsdt)) && (Dsdt->Revision >= 2);
  }
  return FALSE;
}

// Preserve the mode already selected by the firmware. The WMI wire
// format uses DWORD offsets and a GDI bitmap; reject sizes outside both
// representable ranges before multiplying. Both standard 32-bit GOP
// channel orders are supported, including stride padding.
STATIC
UINT32
CurrentSurfaceBytes (
  VOID
  )
{
  UINT32 Stride;
  UINT32 Bytes;

  if ((mDisplayInfo.Protocol != GOP) ||
      (mDisplayInfo.HorizontalResolution == 0) ||
      (mDisplayInfo.VerticalResolution == 0) ||
      (mDisplayInfo.PixelsPerScanLine < mDisplayInfo.HorizontalResolution) ||
      (mDisplayInfo.PixelsPerScanLine > MAX_INT32 / 4) ||
      ((mDisplayInfo.PixelFormat != PixelBlueGreenRedReserved8BitPerColor) &&
       (mDisplayInfo.PixelFormat != PixelRedGreenBlueReserved8BitPerColor))) {
    return 0;
  }
  Stride = mDisplayInfo.PixelsPerScanLine * 4;
  if (mDisplayInfo.VerticalResolution > MAX_INT32 / Stride) {
    return 0;
  }
  Bytes = Stride * mDisplayInfo.VerticalResolution;
  if ((mDisplayInfo.FrameBufferSize < Bytes) ||
      (mDisplayInfo.FrameBufferBase == 0) ||
      ((mDisplayInfo.FrameBufferBase & 4095) != 0) ||
      (mDisplayInfo.FrameBufferBase > MAX_UINT64 - (Bytes - 1)) ||
      ((mDisplayInfo.FrameBufferBase > MAX_UINT32 - (Bytes - 1)) && !Has64BitAml ()) ||
      !HasFrameBufferBar (mDisplayInfo.FrameBufferBase, Bytes)) {
    return 0;
  }
  return Bytes;
}

STATIC
BOOLEAN
TryGop (
  IN EFI_HANDLE Handle
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  return !EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) &&
         ReadGopMode (Gop) && (CurrentSurfaceBytes () != 0);
}

EFI_STATUS
PrepareWinPeGopDisplay (
  VOID
  )
{
  EFI_HANDLE *Handles;
  UINTN Count;
  UINTN Index;
  EFI_STATUS Status;
  if ((gST->ConsoleOutHandle != NULL) && TryGop (gST->ConsoleOutHandle)) {
    return EFI_SUCCESS;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = EFI_UNSUPPORTED;
  for (Index = 0; Index < Count; Index++) {
    if ((Handles[Index] != gST->ConsoleOutHandle) && TryGop (Handles[Index])) {
      Status = EFI_SUCCESS;
      break;
    }
  }
  FreePool (Handles);
  return Status;
}

// Protect a validated framebuffer through the boot-services handoff.
// Windows Boot Manager may request a different GOP mode after the SSDT
// has been installed. Reject that request; do not falsely report success.
typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_SET_MODE Original;
} GOP_LOCK;

STATIC GOP_LOCK *mLocks;
STATIC UINTN mLockCount;

STATIC
EFI_STATUS
EFIAPI
PreserveMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
  IN UINT32 ModeNumber
  )
{
  if ((Gop->Mode == NULL) || (ModeNumber != Gop->Mode->Mode)) {
    PrintDebug (L"WinPE GOP: rejected boot-time mode switch to %u\n", ModeNumber);
    return EFI_UNSUPPORTED;
  }
  // SetMode for the active mode must clear the visible screen.
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Black = {0, 0, 0, 0};
  if ((Gop->Blt == NULL) || (Gop->Mode->Info == NULL)) {
    return EFI_UNSUPPORTED;
  }
  return Gop->Blt (Gop, &Black, EfiBltVideoFill, 0, 0, 0, 0,
                   Gop->Mode->Info->HorizontalResolution,
                   Gop->Mode->Info->VerticalResolution, 0);
}

VOID
UnlockWinPeGopMode (
  VOID
  )
{
  for (UINTN Index = 0; Index < mLockCount; Index++) {
    if (mLocks[Index].Gop->SetMode == PreserveMode) {
      mLocks[Index].Gop->SetMode = mLocks[Index].Original;
    }
  }
  if (mLocks != NULL) {
    FreePool (mLocks);
  }
  mLocks = NULL;
  mLockCount = 0;
}

EFI_STATUS
LockWinPeGopMode (
  VOID
  )
{
  EFI_HANDLE *Handles;
  UINTN Count;
  EFI_STATUS Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  UINTN Index;
  BOOLEAN Found = FALSE;

  if (mLocks != NULL) {
    return EFI_ALREADY_STARTED;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((Count == 0) || (Count > MAX_UINTN / sizeof (*mLocks))) {
    FreePool (Handles);
    return EFI_UNSUPPORTED;
  }
  mLocks = AllocatePool (Count * sizeof (*mLocks));
  if (mLocks == NULL) {
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) ||
        (Gop->Mode == NULL) || (Gop->Mode->FrameBufferBase != mDisplayInfo.FrameBufferBase) ||
        (Gop->SetMode == NULL) || (Gop->SetMode == PreserveMode)) {
      continue;
    }
    mLocks[mLockCount].Gop = Gop;
    mLocks[mLockCount].Original = Gop->SetMode;
    Gop->SetMode = PreserveMode;
    mLockCount++;
    if (Gop == mDisplayInfo.GOP) {
      Found = TRUE;
    }
  }
  FreePool (Handles);
  if (!Found) {
    UnlockWinPeGopMode ();
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
InstallWinPeGop (
  OUT EFI_ACPI_TABLE_PROTOCOL  **Acpi,
  OUT UINTN                    *Key
  )
{
  EFI_STATUS  Status;
  UINTN       Offset;
  UINTN       Found;
  EFI_PHYSICAL_ADDRESS Base;
  UINT32      Bytes;
  UINTN       Geometry;
  UINT8       Table[sizeof (u7gop_aml_code)];
  EFI_ACPI_DESCRIPTION_HEADER        *Header;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Range;

  if (!ReadGopMode (mDisplayInfo.GOP) || ((Bytes = CurrentSurfaceBytes ()) == 0)) {
    return EFI_UNSUPPORTED;
  }
  Base = mDisplayInfo.FrameBufferBase;
  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)Acpi);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Patch exactly one QWordMemory resource descriptor in a fresh table copy.
  // FBRS is private to the AML, not _CRS (the PCI device owns the resource).
  CopyMem (Table, u7gop_aml_code, sizeof (Table));
  Found = 0;
  for (Offset = sizeof (EFI_ACPI_DESCRIPTION_HEADER);
       Offset + sizeof (*Range) <= sizeof (Table); Offset++) {
    Range = (EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR *)&Table[Offset];
    if ((Range->Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR) &&
        (ReadUnaligned16 (&Range->Len) == sizeof (*Range) - 3) &&
        (Range->ResType == ACPI_ADDRESS_SPACE_TYPE_MEM) &&
        (ReadUnaligned64 (&Range->AddrRangeMin) == FB_TEMPLATE_BASE) &&
        (ReadUnaligned64 (&Range->AddrRangeMax) == FB_TEMPLATE_BASE + FB_TEMPLATE_BYTES - 1) &&
        (ReadUnaligned64 (&Range->AddrLen) == FB_TEMPLATE_BYTES)) {
      if (Found != 0) {
        return EFI_COMPROMISED_DATA;
      }
      Found = Offset;
    }
  }
  if (Found == 0) {
    return EFI_COMPROMISED_DATA;
  }
  Range = (EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR *)&Table[Found];
  WriteUnaligned64 (&Range->AddrRangeMin, Base);
  WriteUnaligned64 (&Range->AddrRangeMax, Base + Bytes - 1);
  WriteUnaligned64 (&Range->AddrLen, Bytes);

  // Patch the unique, versioned geometry buffer in the same table.
  Geometry = 0;
  for (Offset = sizeof (EFI_ACPI_DESCRIPTION_HEADER);
       Offset + sizeof (GeometryTemplate) <= sizeof (Table); Offset++) {
    if (CompareMem (&Table[Offset], GeometryTemplate, sizeof (GeometryTemplate)) == 0) {
      if (Geometry != 0) {
        return EFI_COMPROMISED_DATA;
      }
      Geometry = Offset;
    }
  }
  if (Geometry == 0) {
    return EFI_COMPROMISED_DATA;
  }
  WriteUnaligned32 ((UINT32 *)&Table[Geometry + 8], mDisplayInfo.HorizontalResolution);
  WriteUnaligned32 ((UINT32 *)&Table[Geometry + 12], mDisplayInfo.VerticalResolution);
  WriteUnaligned32 ((UINT32 *)&Table[Geometry + 16], mDisplayInfo.PixelsPerScanLine);
  WriteUnaligned32 ((UINT32 *)&Table[Geometry + 20], mDisplayInfo.PixelFormat);
  Header = (EFI_ACPI_DESCRIPTION_HEADER *)Table;
  Header->Checksum = 0;
  Header->Checksum = CalculateCheckSum8 (Table, sizeof (Table));
  return (*Acpi)->InstallAcpiTable (*Acpi, Table, sizeof (Table), Key);
}
#endif
