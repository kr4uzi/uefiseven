/** @file

  The settings in UefiSeven.ini.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#ifndef __SETTINGS_H
#define __SETTINGS_H

#include <Uefi.h>


// What the user has configured. All zero is the default of every setting.
typedef struct {
  BOOLEAN  ReplaceExistingHandler;
  BOOLEAN  ContinueAbove4g;           // the next three skip a prompt
  BOOLEAN  ContinueWithoutVga;
  BOOLEAN  ContinueWithoutPageZero;
  BOOLEAN  AllowBootConfigurationChange;
  BOOLEAN  Verbose;
  BOOLEAN  LogFile;
} SETTINGS;

// A text screen can have 25 lines. Each invalid line takes two of them, and
// none of these is longer than 80 characters including the line end.
#define INVALID_LINES_SHOWN  5

// The invalid lines of the file, ready to be shown to the user.
typedef struct {
  UINT32  Count;
  UINTN   Length;  // of Text
  CHAR16  Text[INVALID_LINES_SHOWN * 2 * 80 + 40];
} INVALID_LINES;


/**
  Reads the contents of UefiSeven.ini, which can be anything.

  @param[in]  File      The contents, which need no terminator.
  @param[in]  Length    The size of File in bytes.
  @param[out] Settings  The values of the valid lines and the defaults of all
                        other settings.
  @param[out] Invalid   The lines that are not valid, each with the reason.

**/
VOID
ReadSettings (
  IN  CONST CHAR8    *File,
  IN  UINTN          Length,
  OUT SETTINGS       *Settings,
  OUT INVALID_LINES  *Invalid
  );

#endif
