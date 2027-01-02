/** @file

  Sets avoidlowmemory in a copy of a BCD store, the boot configuration of
  Windows. The store is a registry hive. docs/boot-configuration.md describes
  the parts of that format that are used here.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#ifndef __HIVE_H
#define __HIVE_H

#include <Uefi.h>


// A store can grow by this many bytes.
#define HIVE_GROWTH  SIZE_4KB

// The parts of the store that have changed, in the order in which they must
// be written. After each of them the file is a store that Windows accepts.
typedef struct {
  UINTN  Size;    // of the store with the changes
  UINTN  Count;   // 0 if nothing had to be changed
  struct {
    UINTN  Offset;
    UINTN  Size;
  } Part[5];
} HIVE_CHANGES;


/**
  Makes sure that Windows does not use the first 4 KiB of memory, by the
  setting avoidlowmemory of {globalsettings}. A higher value is kept.

  @param[in, out] Store    The contents of the file, which can be anything.
                           HIVE_GROWTH more bytes must follow.
  @param[in]      Size     The size of the file in bytes.
  @param[out]     Changes  What has to be written to the file.

  @retval EFI_SUCCESS           The setting is in Store.
  @retval EFI_VOLUME_CORRUPTED  Store is damaged or has a form that is not
                                known here. Its contents are undefined, and
                                there are no changes.

**/
EFI_STATUS
SetAvoidLowMemory (
  IN OUT UINT8         *Store,
  IN     UINTN         Size,
  OUT    HIVE_CHANGES  *Changes
  );

/**
  Checks whether somebody else has written Store since Original was copied from
  it. Windows counts its writes in the header and adds the time.
  SetAvoidLowMemory changes neither.

  @param[in] Store     The contents of the file, which can be anything.
  @param[in] Size      The size of the file in bytes.
  @param[in] Original  A store that SetAvoidLowMemory understands.

  @retval TRUE   Store has the intact header of another write.
  @retval FALSE  Store has the header of Original, or a damaged one.

**/
BOOLEAN
IsOtherStore (
  IN CONST UINT8  *Store,
  IN UINTN        Size,
  IN CONST UINT8  *Original
  );

#endif
