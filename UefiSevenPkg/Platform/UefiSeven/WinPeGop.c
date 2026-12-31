/** Opt-in X64 lab build only. No firmware services run after handoff. **/
#ifdef UEFI7_PE_GOP
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Guid/Acpi.h>
#include "Display.h"
#include "WinPeGop.h"
#include <Protocol/PciIo.h>
#include "u7gop.hex"

#define GOP_WIDTH          1024U
#define GOP_HEIGHT         768U
#define GOP_BYTES          (GOP_WIDTH * GOP_HEIGHT * 4U)
#define FB_TEMPLATE_BASE   0xBAD0FD0000000000ULL

// Use host physical ranges reported by PCI I/O, independent of BAR number,
// PCI ID, and address width. Only an enabled display controller may own
// the entire visible surface. Do not assign or modify its BARs.
STATIC
BOOLEAN
HasFrameBufferBar (
  IN EFI_PHYSICAL_ADDRESS Base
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
          (Range->AddrLen >= GOP_BYTES) &&
          (Range->AddrRangeMin <= MAX_UINT64 - (Range->AddrLen - 1)) &&
          (Base >= Range->AddrRangeMin)) {
        Offset = Base - Range->AddrRangeMin;
        if (Offset <= Range->AddrLen - GOP_BYTES) {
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

STATIC
BOOLEAN
CanMapCurrentMode (
  VOID
  )
{
  return (mDisplayInfo.Protocol == GOP) &&
         (mDisplayInfo.HorizontalResolution == GOP_WIDTH) &&
         (mDisplayInfo.VerticalResolution == GOP_HEIGHT) &&
         (mDisplayInfo.PixelsPerScanLine == GOP_WIDTH) &&
         (mDisplayInfo.PixelFormat == PixelBlueGreenRedReserved8BitPerColor) &&
         (mDisplayInfo.FrameBufferSize >= GOP_BYTES) &&
         (mDisplayInfo.FrameBufferBase != 0) &&
         ((mDisplayInfo.FrameBufferBase & 4095) == 0) &&
         (mDisplayInfo.FrameBufferBase <= MAX_UINT64 - (GOP_BYTES - 1)) &&
         ((mDisplayInfo.FrameBufferBase <= MAX_UINT32 - (GOP_BYTES - 1)) || Has64BitAml ()) &&
         HasFrameBufferBar (mDisplayInfo.FrameBufferBase);
}

// The helper still uses a fixed scanline ABI. Select this exact mode using
// GOP, without the VBE path's 32-bit address check.
STATIC
BOOLEAN
TryGop (
  IN EFI_HANDLE Handle
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL                  *Gop;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION         *Info;
  UINT32                                       Index;
  UINT32                                       MaxMode;
  UINTN                                        Size;
  BOOLEAN                                      Match;
  EFI_STATUS                                   Status;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) ||
      !ReadGopMode (Gop)) {
    return FALSE;
  }
  if (CanMapCurrentMode ()) {
    return TRUE;
  }
  if ((Gop->QueryMode == NULL) || (Gop->SetMode == NULL)) {
    return FALSE;
  }
  MaxMode = Gop->Mode->MaxMode;
  for (Index = 0; Index < MaxMode; Index++) {
    Info = NULL;
    Size = 0;
    Status = Gop->QueryMode (Gop, Index, &Size, &Info);
    if (EFI_ERROR (Status) || (Info == NULL)) {
      continue;
    }
    Match = (Size >= sizeof (*Info)) &&
            (Info->HorizontalResolution == GOP_WIDTH) &&
            (Info->VerticalResolution == GOP_HEIGHT) &&
            (Info->PixelsPerScanLine == GOP_WIDTH) &&
            (Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor);
    FreePool (Info);
    if (!Match) {
      continue;
    }
    Status = Gop->SetMode (Gop, Index);
    if (!ReadGopMode (Gop)) {
      return FALSE;
    }
    if (!EFI_ERROR (Status) && CanMapCurrentMode ()) {
      return TRUE;
    }
  }
  return FALSE;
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
  UINT8       Table[sizeof (u7gop_aml_code)];
  EFI_ACPI_DESCRIPTION_HEADER        *Header;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Range;

  if (!ReadGopMode (mDisplayInfo.GOP) || !CanMapCurrentMode ()) {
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
        (ReadUnaligned64 (&Range->AddrRangeMax) == FB_TEMPLATE_BASE + GOP_BYTES - 1) &&
        (ReadUnaligned64 (&Range->AddrLen) == GOP_BYTES)) {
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
  WriteUnaligned64 (&Range->AddrRangeMax, Base + GOP_BYTES - 1);
  Header = (EFI_ACPI_DESCRIPTION_HEADER *)Table;
  Header->Checksum = 0;
  Header->Checksum = CalculateCheckSum8 (Table, sizeof (Table));
  return (*Acpi)->InstallAcpiTable (*Acpi, Table, sizeof (Table), Key);
}
#endif
