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

#ifndef __UTIL_H
#define __UTIL_H


/**
  -----------------------------------------------------------------------------
  Constants.
  -----------------------------------------------------------------------------
**/

// A full text screen of 80 by 25 characters fits.
#define DEBUG_MESSAGE_LENGTH  2048


/**
  -----------------------------------------------------------------------------
  Includes.
  -----------------------------------------------------------------------------
**/

#include <Uefi.h>


/**
  -----------------------------------------------------------------------------
  Type definitions.
  -----------------------------------------------------------------------------
**/

typedef enum {
  MessageDebug,   // for the log and verbose mode
  MessageError,   // always on the screen
  MessagePrompt   // likewise, but alone there and without the function name
} MESSAGE_KIND;


/**
  -----------------------------------------------------------------------------
  Exported method signatures.
  -----------------------------------------------------------------------------
**/

VOID
EFIAPI
PrintFuncNameMessage (
  IN        MESSAGE_KIND  Kind,
  IN CONST  CHAR8         *FuncName,
  IN CONST  CHAR16        *FormatString,
  ...
  );

#define PrintDebug(Format, ...) \
  PrintFuncNameMessage (MessageDebug, __FUNCTION__, Format, ##__VA_ARGS__)

#define PrintError(Format, ...) \
  PrintFuncNameMessage (MessageError, __FUNCTION__, Format, ##__VA_ARGS__)

#define PrintPrompt(Format, ...) \
  PrintFuncNameMessage (MessagePrompt, __FUNCTION__, Format, ##__VA_ARGS__)


#endif
