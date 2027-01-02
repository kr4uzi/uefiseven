/** @file

  Reads UefiSeven.ini. The file is untrusted input. No access goes beyond its
  length and nothing of it is used as a format string.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include "Settings.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>


typedef struct {
  CHAR8  *Name;
  CHAR8  *Default;  // leaves the field FALSE
  CHAR8  *Other;    // makes it TRUE
  UINTN  Field;     // a BOOLEAN in SETTINGS
} SETTING;

// Every setting there is.
STATIC CONST SETTING  mSettings[] = {
  { "replace_existing_handler",  "0",      "1",        OFFSET_OF (SETTINGS, ReplaceExistingHandler)       },
  { "framebuffer_above_4g",      "prompt", "continue", OFFSET_OF (SETTINGS, ContinueAbove4g)              },
  { "no_vga_registers",          "prompt", "continue", OFFSET_OF (SETTINGS, ContinueWithoutVga)           },
  { "page_zero_refused",         "prompt", "continue", OFFSET_OF (SETTINGS, ContinueWithoutPageZero)      },
  { "boot_configuration_change", "prompt", "allow",    OFFSET_OF (SETTINGS, AllowBootConfigurationChange) },
  { "verbose",                   "0",      "1",        OFFSET_OF (SETTINGS, Verbose)                      },
  { "logfile",                   "0",      "1",        OFFSET_OF (SETTINGS, LogFile)                      }
};

// How much of an invalid line is shown.
#define LINE_LENGTH_SHOWN  56

// A part of the file. It has no terminator.
typedef struct {
  CONST CHAR8  *Start;
  UINTN        Length;
} TEXT;

// What ReadSettings knows while it goes through the file.
typedef struct {
  SETTINGS       *Settings;
  INVALID_LINES  *Invalid;
  TEXT           Line;                          // without its comment
  UINT32         Number;                        // of the line, counted from 1
  BOOLEAN        InSection;                     // [config]
  BOOLEAN        Seen[ARRAY_SIZE (mSettings)];
} READER;


/** Find the first of two characters. Returns the length if there is none. **/
STATIC
UINTN
FindEither (
  IN CONST TEXT  *Text,
  IN CHAR8       First,
  IN CHAR8       Second
  )
{
  UINTN  Index;

  for (Index = 0; Index < Text->Length; Index++) {
    if ((Text->Start[Index] == First) || (Text->Start[Index] == Second)) {
      break;
    }
  }
  return Index;
}


/** Cut the first line off Rest. It ends with CR LF, LF, CR or the text. **/
STATIC
VOID
TakeLine (
  IN OUT TEXT  *Rest,
  OUT    TEXT  *Line
  )
{
  UINTN  Length;

  Line->Start  = Rest->Start;
  Line->Length = Length = FindEither (Rest, '\r', '\n');
  if ((Rest->Length - Length >= 2) && (Rest->Start[Length] == '\r') && (Rest->Start[Length + 1] == '\n')) {
    Length++;
  }
  if (Length < Rest->Length) {
    Length++;
  }
  Rest->Start  += Length;
  Rest->Length -= Length;
}


/** Drop blanks at both ends. **/
STATIC
VOID
Trim (
  IN OUT TEXT  *Text
  )
{
  while ((Text->Length != 0) && ((Text->Start[0] == ' ') || (Text->Start[0] == '\t'))) {
    Text->Start++;
    Text->Length--;
  }
  while ((Text->Length != 0) &&
         ((Text->Start[Text->Length - 1] == ' ') || (Text->Start[Text->Length - 1] == '\t'))) {
    Text->Length--;
  }
}


STATIC
BOOLEAN
IsWord (
  IN CONST TEXT   *Text,
  IN CONST CHAR8  *Word
  )
{
  return (BOOLEAN)((Text->Length == AsciiStrLen (Word)) && (CompareMem (Text->Start, Word, Text->Length) == 0));
}


/** Add the current line to those that are shown to the user. **/
STATIC
VOID
Reject (
  IN OUT READER        *Reader,
  IN     CONST CHAR16  *Reason
  )
{
  INVALID_LINES  *Invalid = Reader->Invalid;
  CHAR8          Copy[LINE_LENGTH_SHOWN + 1];
  UINTN          Shown;
  UINTN          Index;

  Invalid->Count++;
  if (Invalid->Count > INVALID_LINES_SHOWN) {
    return;
  }

  // Not every byte is a character that a console shows.
  Shown = MIN (Reader->Line.Length, LINE_LENGTH_SHOWN);
  for (Index = 0; Index < Shown; Index++) {
    Copy[Index] = Reader->Line.Start[Index];
    if ((Copy[Index] < ' ') || (Copy[Index] > '~')) {
      Copy[Index] = '?';
    }
  }
  Copy[Shown] = '\0';
  Invalid->Length += UnicodeSPrint (
                       Invalid->Text + Invalid->Length,
                       sizeof (Invalid->Text) - Invalid->Length * sizeof (CHAR16),
                       L"  Line %u: %a%a\n    %s\n",
                       Reader->Number, Copy, (Shown < Reader->Line.Length) ? "..." : "", Reason
                       );
}


/** Read the current line, which is not blank. **/
STATIC
VOID
ReadLine (
  IN OUT READER  *Reader
  )
{
  CONST TEXT     *Line = &Reader->Line;
  TEXT           Name;
  TEXT           Value;
  UINTN          Index;
  CONST SETTING  *Setting;
  CHAR16         Reason[80];

  if (Line->Start[0] == '[') {
    Reader->InSection = IsWord (Line, "[config]");
    if (!Reader->InSection) {
      Reject (Reader, L"The only section is [config].");
    }
    return;
  }
  if (!Reader->InSection) {
    Reject (Reader, L"This line is not in the section [config].");
    return;
  }

  Name.Start  = Line->Start;
  Name.Length = FindEither (Line, '=', '=');
  if (Name.Length == Line->Length) {
    Reject (Reader, L"A setting has the form name=value.");
    return;
  }
  Value.Start  = Name.Start + Name.Length + 1;
  Value.Length = Line->Length - Name.Length - 1;
  Trim (&Name);
  Trim (&Value);

  for (Index = 0; Index < ARRAY_SIZE (mSettings); Index++) {
    if (IsWord (&Name, mSettings[Index].Name)) {
      break;
    }
  }
  if (Index == ARRAY_SIZE (mSettings)) {
    Reject (Reader, IsWord (&Name, "force_fakevesa") ?
                    L"This setting is now called replace_existing_handler." :
                    L"There is no setting with this name.");
    return;
  }
  if (Reader->Seen[Index]) {
    Reject (Reader, L"This setting is already set above. The first line counts.");
    return;
  }
  Reader->Seen[Index] = TRUE;

  Setting = &mSettings[Index];
  if (IsWord (&Value, Setting->Other)) {
    *(BOOLEAN *)((UINT8 *)Reader->Settings + Setting->Field) = TRUE;
  } else if (!IsWord (&Value, Setting->Default)) {
    UnicodeSPrint (Reason, sizeof (Reason), L"Allowed: %a or %a. UefiSeven uses %a.",
                   Setting->Default, Setting->Other, Setting->Default);
    Reject (Reader, Reason);
  }
}


VOID
ReadSettings (
  IN  CONST CHAR8    *File,
  IN  UINTN          Length,
  OUT SETTINGS       *Settings,
  OUT INVALID_LINES  *Invalid
  )
{
  TEXT    Rest;
  READER  Reader;

  ZeroMem (Settings, sizeof (*Settings));
  ZeroMem (Invalid, sizeof (*Invalid));
  ZeroMem (&Reader, sizeof (Reader));
  Reader.Settings = Settings;
  Reader.Invalid  = Invalid;

  Rest.Start  = File;
  Rest.Length = Length;
  // Editors can put a byte order mark in front of UTF-8 text.
  if ((Rest.Length >= 3) && (CompareMem (Rest.Start, "\xEF\xBB\xBF", 3) == 0)) {
    Rest.Start  += 3;
    Rest.Length -= 3;
  }
  while (Rest.Length != 0) {
    TakeLine (&Rest, &Reader.Line);
    Reader.Number++;
    Reader.Line.Length = FindEither (&Reader.Line, ';', '#');
    Trim (&Reader.Line);
    if (Reader.Line.Length != 0) {
      ReadLine (&Reader);
    }
  }

  if (Invalid->Count > INVALID_LINES_SHOWN) {
    UnicodeSPrint (
      Invalid->Text + Invalid->Length,
      sizeof (Invalid->Text) - Invalid->Length * sizeof (CHAR16),
      L"  ... and %u more\n",
      Invalid->Count - INVALID_LINES_SHOWN
      );
  }
}
