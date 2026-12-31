/** Interface to the optional WinPE console SSDT. **/
#ifndef UEFI7_WINPE_GOP_H
#define UEFI7_WINPE_GOP_H

#include <Protocol/AcpiTable.h>

EFI_STATUS
PrepareWinPeGopDisplay (
  VOID
  );

EFI_STATUS
LockWinPeGopMode (VOID);

VOID
UnlockWinPeGopMode (VOID);

EFI_STATUS
InstallWinPeGop (
  OUT EFI_ACPI_TABLE_PROTOCOL  **Acpi,
  OUT UINTN                    *Key
  );

#endif
