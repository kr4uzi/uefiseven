/** @file

  Gives the file with the boot configuration of Windows the setting that
  Windows 7 needs on firmware that keeps page zero. Hive.h has the format.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#ifndef __BOOT_CONFIGURATION_H
#define __BOOT_CONFIGURATION_H

#include "Hive.h"

#include <Protocol/SimpleFileSystem.h>


// The boot manager reads this file from the volume that it was loaded from.
#define BCD_PATH         L"\\EFI\\Microsoft\\Boot\\BCD"
#define BCD_BACKUP_PATH  BCD_PATH L".UefiSeven.bak"
// An empty file. It exists while the change of a store is under way, and only
// if the backup is a complete copy of that store.
#define BCD_UNFINISHED_PATH  BCD_PATH L".UefiSeven.unfinished"

typedef struct {
  UINT8         *Original;  // the contents of the file
  UINTN         Size;
  UINT8         *Changed;   // the same with the setting
  HIVE_CHANGES  Changes;    // none if the file has the setting already
} BOOT_CONFIGURATION;


/** Restore the backup if an earlier start was interrupted while it changed the
    file. Otherwise, or if somebody else has written the file since then,
    leave it alone. After a failure the next start tries again. **/
EFI_STATUS
RecoverBootConfiguration (
  IN EFI_FILE_HANDLE  Volume
  );

/**
  Reads the file and prepares the change. Writes nothing.

  @retval EFI_SUCCESS           If there are changes, the file can be opened
                                for writing.
  @retval EFI_NOT_FOUND         There is no such file.
  @retval EFI_VOLUME_CORRUPTED  The file is damaged or has an unknown form.
  @retval other                 The file cannot be read or opened for writing.

  The caller calls FreeBootConfiguration in each case.
**/
EFI_STATUS
ReadBootConfiguration (
  IN  EFI_FILE_HANDLE     Volume,
  OUT BOOT_CONFIGURATION  *Configuration
  );

/** Whether there is a backup that can be used. It can be of any age. **/
BOOLEAN
HasBootConfigurationBackup (
  IN EFI_FILE_HANDLE  Volume
  );

/** Write the original to the backup file, replacing an older one. After a
    failure there is no backup. **/
EFI_STATUS
BackUpBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  );

/** Write the changes to the file and check it. The backup must exist. After a
    failure the caller calls RestoreBootConfiguration. **/
EFI_STATUS
WriteBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  );

/** Give the file its original contents and size again and check it. They come
    from memory, so that a drive that has just failed has less to do. **/
EFI_STATUS
RestoreBootConfiguration (
  IN EFI_FILE_HANDLE           Volume,
  IN CONST BOOT_CONFIGURATION  *Configuration
  );

VOID
FreeBootConfiguration (
  IN OUT BOOT_CONFIGURATION  *Configuration
  );

#endif
