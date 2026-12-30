/** Opt-in X64 lab build only. No firmware services run after handoff. **/
#ifdef UEFI7_PE_GOP
#include <Library/BaseLib.h>
#include <IndustryStandard/Acpi.h>
#include "Display.h"
#include "WinPeGop.h"
#include <Protocol/PciIo.h>
#include "u7gop.hex"

// QEMU standard VGA and non-VGA bochs-display share PCI ID 1234:1111 and BAR0.
// Its address must stay fixed while WinPE is using the device.
STATIC
BOOLEAN
IsQemuFrameBuffer (
  IN UINT32  Base
  )
{
  EFI_HANDLE           *Handles;
  EFI_PCI_IO_PROTOCOL  *Pci;
  UINTN                Count;
  UINTN                Index;
  UINT32               Id;
  UINT32               Bar;
  BOOLEAN              Found;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles))) {
    return FALSE;
  }
  Found = FALSE;
  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) &&
        !EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, 1, &Id)) && (Id == 0x11111234) &&
        !EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0x10, 1, &Bar)) &&
        ((Bar & BIT0) == 0) && ((Bar & 0xFFFFFFF0) == Base)) {
      Found = TRUE;
      break;
    }
  }
  FreePool (Handles);
  return Found;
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
  UINT32      Base;
  EFI_ACPI_DESCRIPTION_HEADER  *Header;

  if (!ReadGopMode (mDisplayInfo.GOP) || !CanDescribeVbeMode (1024, 768) ||
      !MatchCurrentResolution (1024, 768) || (mDisplayInfo.PixelsPerScanLine != 1024) ||
      (mDisplayInfo.PixelFormat != PixelBlueGreenRedReserved8BitPerColor) ||
      ((mDisplayInfo.FrameBufferBase & 4095) != 0)) {
    return EFI_UNSUPPORTED;
  }
  Base = (UINT32)mDisplayInfo.FrameBufferBase;
  if (!IsQemuFrameBuffer (Base)) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)Acpi);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  // Patch the unique AML DWord constant in the embedded SSDT.
  Found = 0;
  for (Offset = sizeof (EFI_ACPI_DESCRIPTION_HEADER); Offset + sizeof (UINT32) <= sizeof (u7gop_aml_code); Offset++) {
    if ((u7gop_aml_code[Offset - 1] == 0x0C) &&
        (ReadUnaligned32 ((UINT32 *)&u7gop_aml_code[Offset]) == 0xBAD0FD00)) {
      if (Found != 0) {
        return EFI_COMPROMISED_DATA;
      }
      Found = Offset;
    }
  }
  if (Found == 0) {
    return EFI_COMPROMISED_DATA;
  }
  WriteUnaligned32 ((UINT32 *)&u7gop_aml_code[Found], Base);
  Header = (EFI_ACPI_DESCRIPTION_HEADER *)u7gop_aml_code;
  Header->Checksum = 0;
  Header->Checksum = CalculateCheckSum8 (u7gop_aml_code, sizeof (u7gop_aml_code));
  return (*Acpi)->InstallAcpiTable (*Acpi, u7gop_aml_code, sizeof (u7gop_aml_code), Key);
}
#endif
