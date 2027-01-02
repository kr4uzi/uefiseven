/** @file

  Sets avoidlowmemory in a copy of a BCD store. The store is untrusted input.
  No access goes beyond its length, and whatever is not understood is refused.

  Copyright (c) 2027, Markus Kraus

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include "Hive.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>


// A hive is a header of 4 KiB and bins, which hold the cells. An offset counts
// from the first bin and leads to a cell. NO_CELL stands for none.
#define HIVE_BINS      SIZE_4KB
#define NO_CELL        MAX_UINT32
#define HIVE_MAX_SIZE  SIZE_16MB

#pragma pack(1)
typedef struct {
  UINT32  Signature;
  UINT32  Sequence1;      // equal to Sequence2 unless a write was interrupted
  UINT32  Sequence2;
  UINT64  TimeStamp;
  UINT32  Major;
  UINT32  Minor;
  UINT32  Type;
  UINT32  Format;
  UINT32  RootKey;
  UINT32  Length;         // of all bins
  UINT8   Unused[464];
  UINT32  Checksum;       // of the fields above
} HIVE_HEADER;

typedef struct {
  UINT32  Signature;
  UINT32  Offset;         // of the bin itself
  UINT32  Size;
  UINT8   Unused[20];
} HIVE_BIN;

// Every cell starts with its size, which is negative if the cell is in use.
typedef struct {
  INT32  Size;
} HIVE_CELL;

typedef struct {
  INT32   Size;
  UINT16  Signature;
  UINT16  Flags;
  UINT64  TimeStamp;
  UINT32  Access;
  UINT32  Parent;
  UINT32  SubkeyCount;
  UINT32  VolatileSubkeyCount;
  UINT32  SubkeyList;
  UINT32  VolatileSubkeyList;
  UINT32  ValueCount;
  UINT32  ValueList;
  UINT32  Security;
  UINT32  Class;
  UINT32  MaxNameSize;       // the longest among the subkeys, as UTF-16
  UINT32  MaxClassSize;
  UINT32  MaxValueNameSize;  // the longest among the values, as UTF-16
  UINT32  MaxDataSize;
  UINT32  Unused;
  UINT16  NameLength;
  UINT16  ClassLength;
  CHAR8   Name[8];           // or any other length
} HIVE_KEY;

typedef struct {
  INT32   Size;
  UINT16  Signature;
  UINT16  Count;
  struct {
    UINT32  Key;
    CHAR8   Hint[4];         // the first characters of its name
  } Entry[1];                // or any other count, sorted by name
} HIVE_KEY_LIST;

typedef struct {
  INT32   Size;
  UINT32  Value;             // the first one
} HIVE_VALUE_LIST;

typedef struct {
  INT32   Size;
  UINT16  Signature;
  UINT16  NameLength;
  UINT32  DataLength;
  UINT32  Data;
  UINT32  DataType;
  UINT16  Flags;
  UINT16  Unused;
  CHAR8   Name[8];           // or any other length
} HIVE_VALUE;

typedef struct {
  INT32   Size;
  UINT64  Number;
  UINT32  Unused;
} HIVE_NUMBER;

typedef struct {
  INT32   Size;
  UINT16  Signature;
  UINT16  Unused;
  UINT32  Next;
  UINT32  Previous;
  UINT32  UseCount;          // the keys that refer to this cell
} HIVE_SECURITY;

// The bin that is added for the setting. The entries of the new list and a
// free cell follow.
typedef struct {
  HIVE_BIN         Bin;
  HIVE_KEY         Key;
  HIVE_VALUE_LIST  Values;
  HIVE_VALUE       Value;
  HIVE_NUMBER      Number;
  HIVE_KEY_LIST    List;
} SETTING_BIN;
#pragma pack()

STATIC_ASSERT (sizeof (HIVE_HEADER) == 512, "Wrong hive header");
STATIC_ASSERT (sizeof (HIVE_BIN) == 32, "Wrong hive bin");
STATIC_ASSERT (OFFSET_OF (HIVE_KEY, Name) == 80, "Wrong hive key");
STATIC_ASSERT (OFFSET_OF (HIVE_VALUE, Name) == 24, "Wrong hive value");
STATIC_ASSERT (OFFSET_OF (SETTING_BIN, List) % 8 == 0, "Cells must be aligned");

#define HIVE_SIGNATURE      SIGNATURE_32 ('r', 'e', 'g', 'f')
#define BIN_SIGNATURE       SIGNATURE_32 ('h', 'b', 'i', 'n')
#define KEY_SIGNATURE       SIGNATURE_16 ('n', 'k')
#define KEY_LIST_SIGNATURE  SIGNATURE_16 ('l', 'f')
#define VALUE_SIGNATURE     SIGNATURE_16 ('v', 'k')
#define SECURITY_SIGNATURE  SIGNATURE_16 ('s', 'k')

#define KEY_NAME_IS_ASCII    BIT5
#define VALUE_NAME_IS_ASCII  BIT0
#define TYPE_BINARY          3
#define DATA_IS_IN_VALUE     BIT31

// Where the setting is: {globalsettings}, the element avoidlowmemory.
STATIC CONST CHAR8  *CONST mElementsPath[] = {
  "Objects", "{7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e}", "Elements"
};
#define ELEMENT_NAME  "1500000e"
#define VALUE_NAME    "Element"
#define LOW_MEMORY    SIZE_4KB

// The offset of a cell in a new bin at Offset.
#define NEW_CELL(Field)  ((UINT32)(Offset + OFFSET_OF (SETTING_BIN, Field)))

// What FindSetting finds in a store.
typedef struct {
  HIVE_KEY  *Elements;      // the key that has the setting as a subkey
  UINTN     Index;          // where that subkey is or belongs
  UINT8     *Number;        // the value, or NULL
  UINTN     NumberSize;
} SETTING_PLACE;


STATIC
UINT32
HeaderChecksum (
  IN CONST HIVE_HEADER  *Header
  )
{
  UINT32  Sum = 0;
  UINTN   Offset;

  for (Offset = 0; Offset < OFFSET_OF (HIVE_HEADER, Checksum); Offset += sizeof (UINT32)) {
    Sum ^= ReadUnaligned32 ((CONST UINT32 *)((CONST UINT8 *)Header + Offset));
  }
  // These two are not used as a checksum.
  return (Sum == 0) ? 1 : ((Sum == MAX_UINT32) ? MAX_UINT32 - 1 : Sum);
}


/** Check the header, and that the bins are as long as it says. **/
STATIC
BOOLEAN
IsHive (
  IN CONST UINT8  *Store,
  IN UINTN        Size
  )
{
  CONST HIVE_HEADER  *Header = (CONST HIVE_HEADER *)Store;
  CONST HIVE_BIN     *Bin;
  UINT32             Offset;

  if ((Size < HIVE_BINS) || (Header->Signature != HIVE_SIGNATURE) || (Header->Checksum != HeaderChecksum (Header)) ||
      (Header->Sequence1 != Header->Sequence2) || (Header->Major != 1) || (Header->Minor != 3) ||
      (Header->Type != 0) || (Header->Format != 1) ||
      (Header->Length % SIZE_4KB != 0) || (Header->Length > Size - HIVE_BINS)) {
    return FALSE;
  }
  for (Offset = 0; Offset < Header->Length; Offset += Bin->Size) {
    Bin = (CONST HIVE_BIN *)(Store + HIVE_BINS + Offset);
    if ((Bin->Signature != BIN_SIGNATURE) || (Bin->Offset != Offset) ||
        (Bin->Size == 0) || (Bin->Size % SIZE_4KB != 0) || (Bin->Size > Header->Length - Offset)) {
      return FALSE;
    }
  }
  return TRUE;
}


/** Get a cell that is in use and has at least Size bytes, or NULL. **/
STATIC
VOID *
GetCell (
  IN UINT8   *Store,
  IN UINT32  Offset,
  IN UINTN   Size
  )
{
  UINT32     Length = ((HIVE_HEADER *)Store)->Length;
  HIVE_CELL  *Cell;
  INT64      CellSize;

  // Length is a multiple of 4 KiB, so that 8 bytes follow an aligned offset.
  if ((Offset % 8 != 0) || (Offset >= Length)) {
    return NULL;
  }
  Cell     = (HIVE_CELL *)(Store + HIVE_BINS + Offset);
  CellSize = -(INT64)Cell->Size;
  if ((CellSize < (INT64)Size) || (CellSize > (INT64)(Length - Offset))) {
    return NULL;
  }
  return Cell;
}


STATIC
HIVE_KEY *
GetKey (
  IN UINT8   *Store,
  IN UINT32  Offset
  )
{
  HIVE_KEY  *Key = GetCell (Store, Offset, OFFSET_OF (HIVE_KEY, Name));

  if ((Key == NULL) || (Key->Signature != KEY_SIGNATURE) || ((Key->Flags & KEY_NAME_IS_ASCII) == 0) ||
      (GetCell (Store, Offset, OFFSET_OF (HIVE_KEY, Name) + Key->NameLength) == NULL)) {
    return NULL;
  }
  return Key;
}


STATIC
HIVE_KEY_LIST *
GetKeyList (
  IN UINT8           *Store,
  IN CONST HIVE_KEY  *Key
  )
{
  HIVE_KEY_LIST  *List = GetCell (Store, Key->SubkeyList, OFFSET_OF (HIVE_KEY_LIST, Entry));

  if ((List == NULL) || (List->Signature != KEY_LIST_SIGNATURE) || (List->Count != Key->SubkeyCount) ||
      (GetCell (Store, Key->SubkeyList, OFFSET_OF (HIVE_KEY_LIST, Entry) + List->Count * sizeof (List->Entry[0])) == NULL)) {
    return NULL;
  }
  return List;
}


/** Compare the name of a key in the way in which Windows sorts subkeys.
    Negative if it is lower than Name. A damaged name can contain zeros. **/
STATIC
INTN
CompareName (
  IN CONST HIVE_KEY  *Key,
  IN CONST CHAR8     *Name
  )
{
  UINTN  Length = AsciiStrLen (Name);
  UINTN  Index;
  INTN   Order;

  for (Index = 0; (Index < Key->NameLength) && (Index < Length); Index++) {
    Order = (INTN)(UINT8)AsciiCharToUpper (Key->Name[Index]) - (UINT8)AsciiCharToUpper (Name[Index]);
    if (Order != 0) {
      return Order;
    }
  }
  return (INTN)Key->NameLength - (INTN)Length;
}


/** Find a subkey, or NULL in Subkey. Index receives the number of subkeys
    with a lower name. Fails if the list is not valid or not sorted. **/
STATIC
BOOLEAN
FindSubkey (
  IN  UINT8        *Store,
  IN  HIVE_KEY     *Parent,
  IN  CONST CHAR8  *Name,
  OUT HIVE_KEY     **Subkey,
  OUT UINTN        *Index
  )
{
  HIVE_KEY_LIST  *List = GetKeyList (Store, Parent);
  HIVE_KEY       *Key;
  UINTN          Entry;
  INTN           Order;

  *Subkey = NULL;
  *Index  = 0;
  if (List == NULL) {
    return FALSE;
  }
  for (Entry = 0; Entry < List->Count; Entry++) {
    Key = GetKey (Store, List->Entry[Entry].Key);
    if (Key == NULL) {
      return FALSE;
    }
    Order = CompareName (Key, Name);
    if (Order > 0) {
      continue;
    }
    if (Entry != *Index) {
      return FALSE;
    }
    if (Order < 0) {
      ++*Index;
    } else {
      *Subkey = Key;
    }
  }
  return TRUE;
}


/** Find the number that an element holds as its only value. Windows writes 8
    bytes into a cell of their own. In the stores on its installation media,
    short numbers take the place of the offset instead. **/
STATIC
BOOLEAN
FindNumber (
  IN  UINT8           *Store,
  IN  CONST HIVE_KEY  *Element,
  OUT UINT8           **Number,
  OUT UINTN           *NumberSize
  )
{
  HIVE_VALUE_LIST  *List = GetCell (Store, Element->ValueList, sizeof (HIVE_VALUE_LIST));
  HIVE_VALUE       *Value;
  HIVE_NUMBER      *Cell;

  if ((List == NULL) || (Element->ValueCount != 1)) {
    return FALSE;
  }
  Value = GetCell (Store, List->Value, OFFSET_OF (HIVE_VALUE, Name) + sizeof (VALUE_NAME) - 1);
  if ((Value == NULL) || (Value->Signature != VALUE_SIGNATURE) || ((Value->Flags & VALUE_NAME_IS_ASCII) == 0) ||
      (Value->NameLength != sizeof (VALUE_NAME) - 1) ||
      (CompareMem (Value->Name, VALUE_NAME, sizeof (VALUE_NAME) - 1) != 0) || (Value->DataType != TYPE_BINARY)) {
    return FALSE;
  }
  if ((Value->DataLength & DATA_IS_IN_VALUE) != 0) {
    *Number     = (UINT8 *)Value + OFFSET_OF (HIVE_VALUE, Data);
    *NumberSize = Value->DataLength & ~DATA_IS_IN_VALUE;
    return (BOOLEAN)(*NumberSize <= sizeof (Value->Data));
  }
  Cell = GetCell (Store, Value->Data, OFFSET_OF (HIVE_NUMBER, Unused));
  if ((Cell == NULL) || (Value->DataLength != sizeof (Cell->Number))) {
    return FALSE;
  }
  *Number     = (UINT8 *)Cell + OFFSET_OF (HIVE_NUMBER, Number);
  *NumberSize = sizeof (Cell->Number);
  return TRUE;
}


/** Find the setting or the place where it belongs. **/
STATIC
BOOLEAN
FindSetting (
  IN  UINT8          *Store,
  IN  UINTN          Size,
  OUT SETTING_PLACE  *Place
  )
{
  HIVE_KEY  *Key;
  UINTN     Level;

  if (!IsHive (Store, Size)) {
    return FALSE;
  }
  Key = GetKey (Store, ((HIVE_HEADER *)Store)->RootKey);
  for (Level = 0; (Level < ARRAY_SIZE (mElementsPath)) && (Key != NULL); Level++) {
    if (!FindSubkey (Store, Key, mElementsPath[Level], &Key, &Place->Index)) {
      return FALSE;
    }
  }
  if (Key == NULL) {
    return FALSE;
  }
  Place->Elements = Key;
  Place->Number   = NULL;
  if (!FindSubkey (Store, Place->Elements, ELEMENT_NAME, &Key, &Place->Index)) {
    return FALSE;
  }
  return (BOOLEAN)((Key == NULL) || FindNumber (Store, Key, &Place->Number, &Place->NumberSize));
}


/** Add a part of the store to those that have to be written. **/
STATIC
VOID
AddPart (
  IN OUT HIVE_CHANGES  *Changes,
  IN     CONST UINT8   *Store,
  IN     CONST VOID    *Start,
  IN     UINTN         Size
  )
{
  Changes->Part[Changes->Count].Offset = (UINTN)((CONST UINT8 *)Start - Store);
  Changes->Part[Changes->Count].Size   = Size;
  Changes->Count++;
}


/** Add the setting in a new bin at the end. Of the existing bins, only the
    key that leads to it, the list that this key has had and the use count of
    its security cell change. The sequence numbers stay equal. **/
STATIC
BOOLEAN
AddSetting (
  IN OUT UINT8                *Store,
  IN     CONST SETTING_PLACE  *Place,
  IN OUT HIVE_CHANGES         *Changes
  )
{
  HIVE_HEADER    *Header   = (HIVE_HEADER *)Store;
  HIVE_KEY       *Elements = Place->Elements;
  HIVE_KEY_LIST  *OldList  = GetKeyList (Store, Elements);
  HIVE_SECURITY  *Security = GetCell (Store, Elements->Security, sizeof (HIVE_SECURITY));
  UINT32         Offset    = Header->Length;
  SETTING_BIN    *New      = (SETTING_BIN *)(Store + HIVE_BINS + Offset);
  UINTN          ListSize;
  UINTN          Used;
  HIVE_CELL      *Free;

  if ((OldList == NULL) || (Security == NULL) || (Security->Signature != SECURITY_SIGNATURE)) {
    return FALSE;
  }
  ListSize = OFFSET_OF (HIVE_KEY_LIST, Entry) + (OldList->Count + 1) * sizeof (OldList->Entry[0]);
  Used     = OFFSET_OF (SETTING_BIN, List) + ListSize;
  if (Used >= HIVE_GROWTH) {
    return FALSE;
  }

  ZeroMem (New, HIVE_GROWTH);
  New->Bin.Signature = BIN_SIGNATURE;
  New->Bin.Offset    = Offset;
  New->Bin.Size      = HIVE_GROWTH;

  New->Key.Size               = -(INT32)sizeof (New->Key);
  New->Key.Signature          = KEY_SIGNATURE;
  New->Key.Flags              = KEY_NAME_IS_ASCII;
  New->Key.TimeStamp          = Elements->TimeStamp;
  New->Key.Parent             = (UINT32)((UINT8 *)Elements - Store - HIVE_BINS);
  New->Key.SubkeyList         = NO_CELL;
  New->Key.VolatileSubkeyList = NO_CELL;
  New->Key.ValueCount         = 1;
  New->Key.ValueList          = NEW_CELL (Values);
  New->Key.Security           = Elements->Security;
  New->Key.Class              = NO_CELL;
  New->Key.MaxValueNameSize   = (sizeof (VALUE_NAME) - 1) * sizeof (CHAR16);
  New->Key.MaxDataSize        = sizeof (UINT64);
  New->Key.NameLength         = sizeof (ELEMENT_NAME) - 1;
  CopyMem (New->Key.Name, ELEMENT_NAME, sizeof (ELEMENT_NAME) - 1);

  New->Values.Size  = -(INT32)sizeof (New->Values);
  New->Values.Value = NEW_CELL (Value);

  New->Value.Size       = -(INT32)sizeof (New->Value);
  New->Value.Signature  = VALUE_SIGNATURE;
  New->Value.NameLength = sizeof (VALUE_NAME) - 1;
  New->Value.DataLength = sizeof (UINT64);
  New->Value.Data       = NEW_CELL (Number);
  New->Value.DataType   = TYPE_BINARY;
  New->Value.Flags      = VALUE_NAME_IS_ASCII;
  CopyMem (New->Value.Name, VALUE_NAME, sizeof (VALUE_NAME) - 1);

  New->Number.Size   = -(INT32)sizeof (New->Number);
  New->Number.Number = LOW_MEMORY;

  New->List.Size      = -(INT32)ListSize;
  New->List.Signature = KEY_LIST_SIGNATURE;
  New->List.Count     = OldList->Count + 1;
  CopyMem (New->List.Entry, OldList->Entry, Place->Index * sizeof (OldList->Entry[0]));
  New->List.Entry[Place->Index].Key = NEW_CELL (Key);
  CopyMem (New->List.Entry[Place->Index].Hint, ELEMENT_NAME, sizeof (New->List.Entry[0].Hint));
  CopyMem (
    &New->List.Entry[Place->Index + 1],
    &OldList->Entry[Place->Index],
    (OldList->Count - Place->Index) * sizeof (OldList->Entry[0])
    );

  Free       = (HIVE_CELL *)((UINT8 *)New + Used);
  Free->Size = (INT32)(HIVE_GROWTH - Used);
  AddPart (Changes, Store, New, HIVE_GROWTH);
  Changes->Size = MAX (Changes->Size, HIVE_BINS + Offset + HIVE_GROWTH);

  // Nothing leads to the new cells yet.
  Header->Length  += HIVE_GROWTH;
  Header->Checksum = HeaderChecksum (Header);
  AddPart (Changes, Store, Header, sizeof (*Header));

  // Too high a count only keeps the cell, too low a one could free it.
  Security->UseCount++;
  AddPart (Changes, Store, &Security->UseCount, sizeof (Security->UseCount));

  Elements->SubkeyCount = New->List.Count;
  Elements->SubkeyList  = NEW_CELL (List);
  AddPart (
    Changes,
    Store,
    &Elements->SubkeyCount,
    OFFSET_OF (HIVE_KEY, VolatileSubkeyList) - OFFSET_OF (HIVE_KEY, SubkeyCount)
    );

  OldList->Size = -OldList->Size;
  AddPart (Changes, Store, &OldList->Size, sizeof (OldList->Size));
  return TRUE;
}


/** Whether the setting is there and keeps Windows away from page zero. **/
STATIC
BOOLEAN
IsSettingEnough (
  IN CONST SETTING_PLACE  *Place
  )
{
  UINT64  Number = 0;

  if (Place->Number == NULL) {
    return FALSE;
  }
  CopyMem (&Number, Place->Number, Place->NumberSize);
  return (BOOLEAN)(Number >= LOW_MEMORY);
}


EFI_STATUS
SetAvoidLowMemory (
  IN OUT UINT8         *Store,
  IN     UINTN         Size,
  OUT    HIVE_CHANGES  *Changes
  )
{
  SETTING_PLACE  Place;
  UINT64         Number = LOW_MEMORY;

  ZeroMem (Changes, sizeof (*Changes));
  Changes->Size = Size;
  if ((Size > HIVE_MAX_SIZE) || !FindSetting (Store, Size, &Place)) {
    return EFI_VOLUME_CORRUPTED;
  }
  if (IsSettingEnough (&Place)) {
    return EFI_SUCCESS;
  }

  if (Place.Number != NULL) {
    CopyMem (Place.Number, &Number, Place.NumberSize);
    AddPart (Changes, Store, Place.Number, Place.NumberSize);
  } else if (!AddSetting (Store, &Place, Changes)) {
    return EFI_VOLUME_CORRUPTED;
  }

  // Cells of a damaged store can overlap, so that a change hits another cell.
  // A number of a single byte is too short for the new value.
  if (!FindSetting (Store, Changes->Size, &Place) || !IsSettingEnough (&Place)) {
    Changes->Count = 0;
    return EFI_VOLUME_CORRUPTED;
  }
  return EFI_SUCCESS;
}


BOOLEAN
IsOtherStore (
  IN CONST UINT8  *Store,
  IN UINTN        Size,
  IN CONST UINT8  *Original
  )
{
  CONST HIVE_HEADER  *Header = (CONST HIVE_HEADER *)Store;
  CONST HIVE_HEADER  *Before = (CONST HIVE_HEADER *)Original;

  if ((Size < sizeof (*Header)) || (Header->Signature != HIVE_SIGNATURE) ||
      (Header->Checksum != HeaderChecksum (Header))) {
    return FALSE;
  }
  return (BOOLEAN)((Header->Sequence1 != Before->Sequence1) || (Header->Sequence2 != Before->Sequence2) ||
                   (Header->TimeStamp != Before->TimeStamp));
}
