/** @file

  Reads, backs up, changes and restores the file with the boot configuration.
  docs/boot-configuration.md has the order of the steps and what each of them
  leaves behind if the power fails.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include "BootConfiguration.h"
#include "Filesystem.h"
#include "Util.h"


/** Write a part of a file and wait until it is on the medium. **/
STATIC
EFI_STATUS
WritePart (
  IN EFI_FILE_HANDLE  File,
  IN UINTN            Offset,
  IN UINTN            Size,
  IN UINT8            *Data
  )
{
  EFI_STATUS  Status;
  UINTN       Written = Size;

  Status = File->SetPosition (File, Offset);
  if (!EFI_ERROR (Status)) {
    Status = File->Write (File, &Written, Data);
  }
  if (!EFI_ERROR (Status) && (Written != Size)) {
    Status = EFI_VOLUME_FULL;
  }
  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
  }
  return Status;
}


/** Read a file again and compare it with what was written. **/
STATIC
EFI_STATUS
CheckFile (
  IN EFI_FILE_HANDLE  Volume,
  IN CHAR16           *Path,
  IN CONST UINT8      *Expected,
  IN UINTN            Size
  )
{
  EFI_STATUS  Status;
  VOID        *Contents;
  UINTN       ContentsSize;

  Status = FileRead (Volume, Path, &Contents, &ContentsSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((ContentsSize != Size) || (CompareMem (Contents, Expected, Size) != 0)) {
    Status = EFI_CRC_ERROR;
  }
  FreePool (Contents);
  return Status;
}


/** Look for a file. Only EFI_NOT_FOUND says that there is none. **/
STATIC
EFI_STATUS
FindFile (
  IN EFI_FILE_HANDLE  Volume,
  IN CHAR16           *Path
  )
{
  EFI_STATUS       Status;
  EFI_FILE_HANDLE  File;

  Status = Volume->Open (Volume, &File, Path, EFI_FILE_MODE_READ, 0);
  if (!EFI_ERROR (Status)) {
    File->Close (File);
  }
  return Status;
}


/** Delete a file, if there is one and it is possible. **/
STATIC
VOID
DeleteFile (
  IN EFI_FILE_HANDLE  Volume,
  IN CHAR16           *Path
  )
{
  EFI_FILE_HANDLE  File;

  if (!EFI_ERROR (Volume->Open (Volume, &File, Path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    File->Delete (File);
  }
}


/** Read a store and prepare the change. **/
STATIC
EFI_STATUS
ReadStore (
  IN  EFI_FILE_HANDLE     Volume,
  IN  CHAR16              *Path,
  OUT BOOT_CONFIGURATION  *Configuration
  )
{
  EFI_STATUS  Status;

  ZeroMem (Configuration, sizeof (*Configuration));
  Status = FileRead (Volume, Path, (VOID **)&Configuration->Original, &Configuration->Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Configuration->Changed = AllocatePool (Configuration->Size + HIVE_GROWTH);
  if (Configuration->Changed == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  CopyMem (Configuration->Changed, Configuration->Original, Configuration->Size);
  return SetAvoidLowMemory (Configuration->Changed, Configuration->Size, &Configuration->Changes);
}


/** Whether an interrupted change has to be undone. Not if it was complete, or
    if somebody else has written the file since then. **/
STATIC
BOOLEAN
IsIncomplete (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Backup
  )
{
  UINT8    *Store;
  UINTN    Size;
  BOOLEAN  Incomplete;

  // A sector can be unreadable if the power failed while it was written.
  if (EFI_ERROR (FileRead (Volume, BCD_PATH, (VOID **)&Store, &Size))) {
    return TRUE;
  }
  Incomplete = (BOOLEAN)(!IsOtherStore (Store, Size, Backup->Original) &&
                         ((Size != Backup->Changes.Size) || (CompareMem (Store, Backup->Changed, Size) != 0)));
  FreePool (Store);
  return Incomplete;
}


EFI_STATUS
RecoverBootConfiguration (
  IN EFI_FILE_HANDLE  Volume
  )
{
  EFI_STATUS          Status;
  BOOT_CONFIGURATION  Backup;

  // If this fails for another reason, BackUpBootConfiguration looks again.
  if (EFI_ERROR (FindFile (Volume, BCD_UNFINISHED_PATH))) {
    return EFI_SUCCESS;
  }

  Status = ReadStore (Volume, BCD_BACKUP_PATH, &Backup);
  if (!EFI_ERROR (Status) && IsIncomplete (Volume, &Backup)) {
    Status = RestoreBootConfiguration (Volume, &Backup);
    PrintDebug (L"A change of the boot configuration was interrupted. Restoring the backup: %r\n", Status);
  } else if (!EFI_ERROR (Status) || (Status == EFI_NOT_FOUND) || (Status == EFI_VOLUME_CORRUPTED) ||
             (Status == EFI_BAD_BUFFER_SIZE)) {
    PrintDebug (L"An interrupted change of the boot configuration needs no restoring (%r)\n", Status);
    DeleteFile (Volume, BCD_UNFINISHED_PATH);
    Status = EFI_SUCCESS;
  }
  FreeBootConfiguration (&Backup);
  return Status;
}


EFI_STATUS
ReadBootConfiguration (
  IN  EFI_FILE_HANDLE     Volume,
  OUT BOOT_CONFIGURATION  *Configuration
  )
{
  EFI_STATUS       Status;
  EFI_FILE_HANDLE  File;

  Status = ReadStore (Volume, BCD_PATH, Configuration);
  if (EFI_ERROR (Status) || (Configuration->Changes.Count == 0)) {
    return Status;
  }

  // Nobody should be asked about a change that cannot be made.
  Status = Volume->Open (Volume, &File, BCD_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (!EFI_ERROR (Status)) {
    File->Close (File);
  }
  return Status;
}


BOOLEAN
HasBootConfigurationBackup (
  IN EFI_FILE_HANDLE  Volume
  )
{
  BOOT_CONFIGURATION  Backup;
  EFI_STATUS          Status;

  Status = ReadStore (Volume, BCD_BACKUP_PATH, &Backup);
  FreeBootConfiguration (&Backup);
  return (BOOLEAN)!EFI_ERROR (Status);
}


EFI_STATUS
BackUpBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  )
{
  EFI_STATUS       Status;
  EFI_FILE_HANDLE  File;

  // The backup of an unfinished change stays. Nor must an incomplete one ever
  // look like that.
  Status = FindFile (Volume, BCD_UNFINISHED_PATH);
  if (Status != EFI_NOT_FOUND) {
    return EFI_ERROR (Status) ? Status : EFI_ACCESS_DENIED;
  }
  Status = OpenEmptyFile (Volume, BCD_BACKUP_PATH, &File);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = WritePart (File, 0, Configuration->Size, Configuration->Original);
  File->Close (File);
  if (!EFI_ERROR (Status)) {
    Status = CheckFile (Volume, BCD_BACKUP_PATH, Configuration->Original, Configuration->Size);
  }
  // Nobody should restore an incomplete backup.
  if (EFI_ERROR (Status)) {
    DeleteFile (Volume, BCD_BACKUP_PATH);
  }
  return Status;
}


EFI_STATUS
WriteBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  )
{
  CONST HIVE_CHANGES  *Changes = &Configuration->Changes;
  EFI_STATUS          Status;
  EFI_FILE_HANDLE     File;
  UINTN               Index;

  // From here on, the next start undoes the change unless it is complete.
  Status = OpenEmptyFile (Volume, BCD_UNFINISHED_PATH, &File);
  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
    File->Close (File);
  }
  if (!EFI_ERROR (Status)) {
    Status = Volume->Open (Volume, &File, BCD_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  }
  if (EFI_ERROR (Status)) {
    return Status;
  }
  // Even if nobody undoes it, Windows accepts the file after each part, see
  // HIVE_CHANGES.
  for (Index = 0; (Index < Changes->Count) && !EFI_ERROR (Status); Index++) {
    Status = WritePart (
               File,
               Changes->Part[Index].Offset,
               Changes->Part[Index].Size,
               Configuration->Changed + Changes->Part[Index].Offset
               );
  }
  File->Close (File);
  if (!EFI_ERROR (Status)) {
    Status = CheckFile (Volume, BCD_PATH, Configuration->Changed, Changes->Size);
  }
  if (!EFI_ERROR (Status)) {
    // If it stays, the next start finds that the change is complete.
    DeleteFile (Volume, BCD_UNFINISHED_PATH);
  }
  return Status;
}


EFI_STATUS
RestoreBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  )
{
  EFI_STATUS       Status;
  EFI_FILE_HANDLE  File;

  // The file is only written while the marker exists.
  Status = FindFile (Volume, BCD_UNFINISHED_PATH);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_NOT_FOUND) ? EFI_SUCCESS : Status;
  }
  // If nothing was written, perhaps nothing can be.
  Status = CheckFile (Volume, BCD_PATH, Configuration->Original, Configuration->Size);
  if (EFI_ERROR (Status)) {
    Status = Volume->Open (Volume, &File, BCD_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = WritePart (File, 0, Configuration->Size, Configuration->Original);
    if (!EFI_ERROR (Status)) {
      Status = SetFileSize (File, Configuration->Size);
    }
    if (!EFI_ERROR (Status)) {
      Status = File->Flush (File);
    }
    File->Close (File);
    if (!EFI_ERROR (Status)) {
      Status = CheckFile (Volume, BCD_PATH, Configuration->Original, Configuration->Size);
    }
  }
  if (!EFI_ERROR (Status)) {
    // If it stays, the next start finds that there is nothing to restore.
    DeleteFile (Volume, BCD_UNFINISHED_PATH);
  }
  return Status;
}


VOID
FreeBootConfiguration (
  IN OUT BOOT_CONFIGURATION  *Configuration
  )
{
  if (Configuration->Original != NULL) {
    FreePool (Configuration->Original);
  }
  if (Configuration->Changed != NULL) {
    FreePool (Configuration->Changed);
  }
  ZeroMem (Configuration, sizeof (*Configuration));
}
