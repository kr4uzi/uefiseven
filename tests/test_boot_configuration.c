// Host tests for the change of the boot configuration: the registry hive
// format in Hive.c and the file access in BootConfiguration.c.
//
// The stores are built here, with the structure of those that Windows 7 makes.
// Paths of real BCD stores can be given as arguments. They are checked in the
// same way and never written to.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "BootConfiguration.h"
#include "Filesystem.h"
#include "Util.h"

EFI_GUID gEfiFileInfoGuid;

static int allocations;
VOID *EFIAPI AllocatePool(UINTN n) { allocations++; return malloc(n); }
VOID EFIAPI FreePool(VOID *p) { allocations--; free(p); }
VOID *EFIAPI ZeroMem(VOID *p, UINTN n) { return memset(p, 0, n); }
VOID *EFIAPI CopyMem(VOID *to, CONST VOID *from, UINTN n) { return memmove(to, from, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *s) { return strlen(s); }
CHAR8 EFIAPI AsciiCharToUpper(CHAR8 c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
VOID EFIAPI PrintFuncNameMessage(MESSAGE_KIND kind, CONST CHAR8 *name, CONST CHAR16 *format, ...) {}

// ---------------------------------------------------------------------------
// The format, written down a second time on purpose: as offsets into bytes.

#define BINS 4096
#define GLOBAL_SETTINGS "{7ea2e1ac-2e61-4728-aaa3-896d9d0a9f0e}"
#define ELEMENT "1500000e"

static UINT16 get16(const UINT8 *p) { return (UINT16)(p[0] | p[1] << 8); }
static UINT32 get32(const UINT8 *p) { return get16(p) | (UINT32)get16(p + 2) << 16; }
static void put16(UINT8 *p, UINT32 v) { p[0] = (UINT8)v; p[1] = (UINT8)(v >> 8); }
static void put32(UINT8 *p, UINT32 v) { put16(p, v); put16(p + 2, v >> 16); }

static UINT32 checksum(const UINT8 *b) {
  UINT32 sum = 0;
  for (unsigned i = 0; i < 508; i += 4) sum ^= get32(b + i);
  return sum == 0 ? 1 : sum == 0xffffffff ? 0xfffffffe : sum;
}

// A store under construction or test, with the room that UefiSeven asks for.
static UINT8 *b;
static UINTN size;
static UINT32 next_cell, key_count, security;
static UINT8 *at(UINT32 cell) { return b + BINS + cell; }

static void finish_bin(void) {
  if (next_cell % 4096) put32(at(next_cell), 4096 - next_cell % 4096); // A free cell.
  next_cell = ALIGN_VALUE(next_cell, 4096);
}

static UINT32 new_cell(UINT32 n, const char *signature) {
  n = ALIGN_VALUE(n, 8);
  if (next_cell % 4096 + n > 4096) finish_bin();
  if (next_cell % 4096 == 0) {
    memcpy(at(next_cell), "hbin", 4);
    put32(at(next_cell) + 4, next_cell);
    put32(at(next_cell) + 8, 4096);
    next_cell += 32;
  }
  UINT32 cell = next_cell;
  put32(at(cell), -n);
  if (signature) memcpy(at(cell) + 4, signature, 2);
  next_cell += n;
  return cell;
}

static UINT32 new_key(const char *name, UINT32 parent) {
  UINT32 key = new_cell(80 + (UINT32)strlen(name), "nk");
  put16(at(key) + 6, 0x20);
  put32(at(key) + 0x14, parent);
  put32(at(key) + 0x20, 0xffffffff);
  put32(at(key) + 0x24, 0xffffffff);
  put32(at(key) + 0x2c, 0xffffffff);
  put32(at(key) + 0x30, security);
  put32(at(key) + 0x34, 0xffffffff);
  put16(at(key) + 0x4c, (UINT32)strlen(name));
  memcpy(at(key) + 0x50, name, strlen(name));
  key_count++;
  return key;
}

static void set_subkeys(UINT32 key, const UINT32 *subkeys, UINT32 count) {
  UINT32 list = new_cell(8 + 8 * count, "lf");
  put16(at(list) + 6, count);
  for (UINT32 i = 0; i < count; i++) {
    put32(at(list) + 8 + 8 * i, subkeys[i]);
    memcpy(at(list) + 12 + 8 * i, at(subkeys[i]) + 0x50, 4);
  }
  put32(at(key) + 0x18, count);
  put32(at(key) + 0x20, list);
}

static void set_number(UINT32 key, UINT64 number) {
  UINT32 list = new_cell(8, NULL), value = new_cell(31, "vk"), data = new_cell(12, NULL);
  put32(at(key) + 0x28, 1);
  put32(at(key) + 0x2c, list);
  put32(at(list) + 4, value);
  put16(at(value) + 6, 7);
  put32(at(value) + 8, 8);
  put32(at(value) + 12, data);
  put32(at(value) + 16, 3);
  put16(at(value) + 20, 1);
  memcpy(at(value) + 24, "Element", 7);
  memcpy(at(data) + 4, &number, 8);
}

// Cells that the refusals below damage.
static UINT32 root, objects, settings, elements, element;

// A store whose {globalsettings} has these elements, each with this number.
// Slack is what the file has behind the last bin.
static void build(const char *const *names, UINT32 count, UINT64 number, UINTN slack) {
  static const char *const guids[] = {
    "{0ce4991b-e6b3-4b16-b23c-5e0d9250e5d9}", GLOBAL_SETTINGS, "{9dea862c-5cdd-4e70-acc1-f32b344d4795}"
  };
  UINT32 keys[3], pair[2], *list = malloc(count * sizeof(*list) + 1);
  free(b);
  b = calloc(1, 1 << 20);
  next_cell = key_count = 0;
  security = new_cell(44, "sk");
  put32(at(security) + 8, security);
  put32(at(security) + 12, security);
  root = new_key("System", 0);
  for (unsigned i = 0; i < 3; i++) {
    keys[i] = new_key(guids[i], 0);
    pair[0] = new_key("Description", keys[i]);
    pair[1] = new_key("Elements", keys[i]);
    set_subkeys(keys[i], pair, 2);
    if (i == 1) {
      settings = keys[i];
      elements = pair[1];
    }
  }
  finish_bin(); // So that there are at least two.
  element = 0;
  for (UINT32 i = 0; i < count; i++) {
    list[i] = new_key(names[i], elements);
    set_number(list[i], number);
    if (!strcmp(names[i], ELEMENT)) element = list[i];
  }
  if (count) set_subkeys(elements, list, count);
  pair[0] = new_key("Description", root);
  pair[1] = objects = new_key("Objects", root);
  set_subkeys(root, pair, 2);
  set_subkeys(objects, keys, 3);
  for (unsigned i = 0; i < 3; i++) put32(at(keys[i]) + 0x14, objects);
  put32(at(security) + 16, key_count);
  finish_bin();

  memcpy(b, "regf", 4);
  put32(b + 4, 243);
  put32(b + 8, 243);
  put32(b + 20, 1);
  put32(b + 24, 3);
  put32(b + 32, 1);
  put32(b + 36, root);
  put32(b + 40, next_cell);
  put32(b + 508, checksum(b));
  size = BINS + next_cell + slack;
  memset(b + BINS + next_cell, 0x6b, slack);
  // From here on, ASan notices every access behind the room for the new bin.
  b = realloc(b, size + HIVE_GROWTH);
  memset(b + size, 0xa5, HIVE_GROWTH);
  free(list);
}

// What a complete walk through a store finds. Nothing of it comes from Hive.c.
typedef struct {
  UINT32 leaks;        // cells in use that nothing leads to
  INT32 extra_uses;    // in all security cells, compared with the keys
  BOOLEAN found;
  UINT64 number;
} CONTENTS;

static UINT8 *cells;   // for each 8 bytes: 0 inside a cell, 1 free, 2 in use, 3 in use and reached
static UINT8 *v;       // the store
static UINT32 v_length;
static CONTENTS contents;

static BOOLEAN reach(UINT32 cell, UINT32 need, const char *signature, BOOLEAN again) {
  if (cell % 8 || cell >= v_length || (cells[cell / 8] != 2 && !(again && cells[cell / 8] == 3))) return FALSE;
  cells[cell / 8] = 3;
  const UINT8 *p = v + BINS + cell;
  return (UINT32)-get32(p) >= need && (!signature || !memcmp(p + 4, signature, 2));
}

static BOOLEAN walk_key(UINT32 key, UINT32 parent, unsigned depth, const char *path) {
  if (depth > 6 || !reach(key, 80, "nk", FALSE)) return FALSE;
  const UINT8 *k = v + BINS + key;
  UINT32 n = get16(k + 0x4c), sk = get32(k + 0x30);
  char name[64], full[256], last[64] = "";
  if (n > 63 || (UINT32)-get32(k) < 80 + n || !(get16(k + 6) & 0x20)) return FALSE;
  if (depth && get32(k + 0x14) != parent) return FALSE;
  memcpy(name, k + 0x50, n);
  name[n] = 0;
  snprintf(full, sizeof(full), "%s\\%s", path, name);
  if (!reach(sk, 24, "sk", TRUE)) return FALSE;
  contents.extra_uses--;

  for (UINT32 i = 0, values = get32(k + 0x28), list = get32(k + 0x2c); i < values; i++) {
    if (!i && !reach(list, 4 + 4 * values, NULL, FALSE)) return FALSE;
    UINT32 value = get32(v + BINS + list + 4 + 4 * i);
    const UINT8 *p = v + BINS + value;
    if (!reach(value, 24, "vk", FALSE) || (UINT32)-get32(p) < 24u + get16(p + 6)) return FALSE;
    UINT32 length = get32(p + 8), data = get32(p + 12);
    BOOLEAN number = !strcasecmp(full, "\\System\\Objects\\" GLOBAL_SETTINGS "\\Elements\\" ELEMENT);
    if (!(length >> 31) && length && !reach(data, 4 + length, NULL, FALSE)) return FALSE;
    if (number) {
      UINT32 inside = length >> 31 ? length & 0x7fffffff : 0;
      if (values != 1 || (length != 8 && (inside < 2 || inside > 4)) || get32(p + 16) != 3 || get16(p + 20) != 1 ||
          get16(p + 6) != 7 || memcmp(p + 24, "Element", 7)) return FALSE;
      contents.found = TRUE;
      memcpy(&contents.number, inside ? p + 12 : v + BINS + data + 4, inside ? inside : 8);
    }
  }
  UINT32 count = get32(k + 0x18), list = get32(k + 0x20);
  if (!count) return TRUE;
  if (!reach(list, 8 + 8 * count, "lf", FALSE) || get16(v + BINS + list + 6) != count) return FALSE;
  for (UINT32 i = 0; i < count; i++) {
    const UINT8 *entry = v + BINS + list + 8 + 8 * i;
    if (!walk_key(get32(entry), key, depth + 1, depth ? full : "\\System")) return FALSE;
    const UINT8 *child = v + BINS + get32(entry);
    n = get16(child + 0x4c);
    memcpy(name, child + 0x50, n);
    name[n] = 0;
    if (memcmp(entry + 4, name, 4) || strcasecmp(last, name) >= 0) return FALSE;
    strcpy(last, name);
  }
  return TRUE;
}

// Whether a file is a store without any flaw but lost cells. The name of the
// root key differs between stores, so that "\System" stands for it.
static BOOLEAN is_sound(UINT8 *store, UINTN n) {
  v = store;
  contents = (CONTENTS){0};
  if (n < BINS || memcmp(v, "regf", 4) || get32(v + 4) != get32(v + 8) || get32(v + 508) != checksum(v)) return FALSE;
  v_length = get32(v + 40);
  if (v_length % 4096 || v_length > n - BINS) return FALSE;
  cells = calloc(1, v_length / 8 + 1);
  BOOLEAN ok = TRUE;
  for (UINT32 bin = 0; ok && bin < v_length;) {
    UINT32 n = get32(v + BINS + bin + 8);
    ok = !memcmp(v + BINS + bin, "hbin", 4) && get32(v + BINS + bin + 4) == bin && n && n % 4096 == 0 && n <= v_length - bin;
    for (UINT32 cell = bin + 32; ok && cell < bin + n;) {
      INT32 s = (INT32)get32(v + BINS + cell);
      cells[cell / 8] = s < 0 ? 2 : 1;
      s = s < 0 ? -s : s;
      ok = s && s % 8 == 0 && (UINT32)s <= bin + n - cell;
      cell += s;
    }
    bin += n;
  }
  ok = ok && walk_key(get32(v + 36), 0, 0, "");
  for (UINT32 i = 0; ok && i < v_length / 8; i++) {
    contents.leaks += cells[i] == 2;
    // Security cells are only reached through keys.
    if (cells[i] == 3 && !memcmp(v + BINS + 8 * i + 4, "sk", 2)) contents.extra_uses += get32(v + BINS + 8 * i + 16);
  }
  free(cells);
  return ok;
}

// ---------------------------------------------------------------------------
// The change in memory.

static HIVE_CHANGES changes;

// Change the store in b. Every step on the way must be a sound store, which
// has the setting after the key is written and not before.
static void check_change(void) {
  UINT8 *file = malloc(size + HIVE_GROWTH);
  UINTN file_size = size;
  memcpy(file, b, size);
  assert(is_sound(file, size));
  CONTENTS before = contents;
  assert(SetAvoidLowMemory(b, size, &changes) == EFI_SUCCESS);
  assert(changes.Count == (before.found ? 1 : 5));
  for (UINTN i = 0; i < changes.Count; i++) {
    UINTN start = changes.Part[i].Offset, n = changes.Part[i].Size;
    assert(n && start <= file_size && start + n <= size + HIVE_GROWTH);
    memcpy(file + start, b + start, n);
    file_size = MAX(file_size, start + n);
    assert(is_sound(file, file_size));
    BOOLEAN done = before.found || i >= 3;
    assert(contents.found == done && (!done || contents.number == 0x1000));
    // Windows may free a security cell when its last known use ends.
    assert(contents.extra_uses >= before.extra_uses);
  }
  assert(contents.leaks == before.leaks && contents.extra_uses == before.extra_uses);
  // Nothing else has changed, and nothing again the second time.
  assert(file_size == changes.Size && !memcmp(file, b, file_size));
  size = changes.Size;
  b = realloc(b, size + HIVE_GROWTH);
  assert(SetAvoidLowMemory(b, size, &changes) == EFI_SUCCESS);
  assert(!changes.Count && changes.Size == size && !memcmp(file, b, size));
  free(file);
}

#define NAMES(...) (const char *const[]){ __VA_ARGS__ }, ARRAY_SIZE(((const char *const[]){ __VA_ARGS__ }))

static void test_change(void) {
  // Before, between and behind the other elements. Case does not count.
  build(NAMES("14000006"), 0, 0);
  check_change();
  build(NAMES("16000048"), 0, 0);
  check_change();
  build(NAMES("11000001", "1500000D", "1500000F", "25000004"), 0, 0);
  check_change();
  // In a file that is longer than the store, as on Microsoft's media.
  build(NAMES("14000006"), 0, 1000);
  check_change();
  assert(changes.Size == size);
  build(NAMES("14000006"), 0, 9000);
  UINTN old = size;
  check_change();
  assert(size == old);

  // The setting is there, but does not protect page zero.
  for (UINT64 number = 0; number < 0x1000; number += 0xfff) {
    build(NAMES("14000006", ELEMENT, "16000048"), number, 0);
    check_change();
    assert(size == changes.Size);
  }
  // It is there and does.
  for (UINT64 number = 0x1000; number; number <<= 1) {
    build(NAMES(ELEMENT, "16000048"), number, 0);
    assert(SetAvoidLowMemory(b, size, &changes) == EFI_SUCCESS && !changes.Count && changes.Size == size);
    assert(is_sound(b, size) && contents.number == number);
  }

  // The same for the short form on Microsoft's media. The rest of the field
  // does not belong to the number.
  for (UINT32 n = 2; n <= 4; n++) {
    for (UINT32 number = 0xfff; number <= 0x1000; number++) {
      build(NAMES("14000006", ELEMENT), 0, 0);
      UINT8 *value = at(get32(at(get32(at(element) + 0x2c)) + 4));
      put32(at(get32(value + 12)), 16); // The cell for the long form is free.
      put32(value + 8, 0x80000000 | n);
      put32(value + 12, (n < 4 ? 0xa5a5a5a5u << 8 * n : 0) | number);
      if (number < 0x1000) {
        check_change();
      } else {
        assert(SetAvoidLowMemory(b, size, &changes) == EFI_SUCCESS && !changes.Count && is_sound(b, size));
      }
    }
  }

  // Some sums are not used as they are.
  for (unsigned i = 0; i < 2; i++) {
    build(NAMES("14000006"), 0, 0);
    UINT32 sum = 0;
    for (unsigned j = 0; j < 508; j += 4) sum ^= get32(b + j);
    sum ^= get32(b + 40) ^ (get32(b + 40) + 4096);
    put32(b + 200, sum ^ (i ? 0xffffffff : 0)); // Part of the unused bytes.
    put32(b + 508, checksum(b));
    check_change();
    assert(get32(b + 508) == (i ? 0xfffffffe : 1));
  }

  // As many as fit, and one more.
  const char *names[600];
  for (unsigned i = 0; i < 600; i++) {
    names[i] = malloc(9);
    snprintf((char *)names[i], 9, "%08x", 0x21000000 + i);
  }
  UINT32 most = 0;
  for (UINT32 count = 470; count < 500; count++) {
    build(names, count, 0, 0);
    if (!EFI_ERROR(SetAvoidLowMemory(b, size, &changes))) most = count;
  }
  assert(most == (4096 - 32 - 88 - 8 - 32 - 16 - 8 - 8 - 8) / 8);
  build(names, most, 0, 0);
  check_change();
  build(names, most + 1, 0, 0);
  assert(SetAvoidLowMemory(b, size, &changes) == EFI_VOLUME_CORRUPTED && !changes.Count);
  for (unsigned i = 0; i < 600; i++) free((char *)names[i]);
}

// ---------------------------------------------------------------------------
// Stores that are refused.

static void refused(void) { // Without a repaired checksum.
  assert(SetAvoidLowMemory(b, size, &changes) == EFI_VOLUME_CORRUPTED && !changes.Count);
}
static void refused_header(void) {
  put32(b + 508, checksum(b));
  refused();
}

// A store with the setting or without it, and with one field of a cell changed.
static void damage(BOOLEAN with, UINT32 (*cell)(void), UINT32 offset, unsigned width, UINT32 value) {
  build(NAMES("14000006", with ? ELEMENT : "15000011", "16000048"), 0, 0);
  UINT8 *p = at(cell()) + offset;
  assert(width == 2 ? get16(p) != value : get32(p) != value);
  if (width == 2) put16(p, value);
  else put32(p, value);
  refused();
}
static UINT32 first_bin(void) { return 0; }
static UINT32 second_bin(void) { return 4096; }
static UINT32 the_root(void) { return root; }
static UINT32 the_objects(void) { return objects; }
static UINT32 the_settings(void) { return settings; }
static UINT32 the_elements(void) { return elements; }
static UINT32 the_element(void) { return element; }
static UINT32 the_security(void) { return security; }
static UINT32 the_list(void) { return get32(at(elements) + 0x20); }
static UINT32 a_sibling(void) { return get32(at(the_list()) + 8); }
static UINT32 the_value_list(void) { return get32(at(element) + 0x2c); }
static UINT32 the_value(void) { return get32(at(the_value_list()) + 4); }
static UINT32 the_data(void) { return get32(at(the_value()) + 12); }

static void test_refusals(void) {
  static const struct { UINT32 offset, value; } headers[] = {
    { 0, 0x66676573 }, { 4, 244 }, { 8, 242 }, { 20, 0 }, { 20, 2 }, { 24, 2 }, { 24, 4 }, { 24, 5 }, { 28, 1 }, { 32, 0 },
    { 36, 0xffffffff }, { 36, 0 }, { 36, 4 }, { 36, 0x7ffffff8 }, { 36, 0xfffffff8 }, { 40, 0 }, { 40, 0x1001 }, { 40, 0xfffff000 }
  };
  for (unsigned i = 0; i < ARRAY_SIZE(headers); i++) {
    build(NAMES("14000006"), 0, 0);
    put32(b + headers[i].offset, headers[i].value);
    refused_header();
  }
  build(NAMES("14000006"), 0, 0);
  put32(b + 40, get32(b + 40) + 4096); // One bin more than the file has.
  refused_header();
  build(NAMES("14000006"), 0, 5000);
  put32(b + 40, get32(b + 40) + 4096); // It has the space, but no bin there.
  refused_header();
  build(NAMES("14000006"), 0, 0);
  b[508] ^= 1;
  refused();
  // No matter how short the file is.
  for (UINTN n = 0; n < size; n += 509) {
    UINT8 *part = malloc(n + HIVE_GROWTH);
    b[508] ^= n == 0;
    memcpy(part, b, n);
    assert(SetAvoidLowMemory(part, n, &changes) == EFI_VOLUME_CORRUPTED && !changes.Count);
    free(part);
  }
  // Or how long.
  UINTN long_size = SIZE_16MB;
  b = realloc(b, long_size + 1 + HIVE_GROWTH);
  memset(b + size, 0, long_size + 1 + HIVE_GROWTH - size);
  assert(SetAvoidLowMemory(b, long_size + 1, &changes) == EFI_VOLUME_CORRUPTED);
  assert(SetAvoidLowMemory(b, long_size, &changes) == EFI_SUCCESS);

  for (unsigned i = 0; i < 2; i++) {
    UINT32 (*bin)(void) = i ? second_bin : first_bin;
    damage(FALSE, bin, 0, 4, 0);
    damage(FALSE, bin, 4, 4, 8192);
    damage(FALSE, bin, 8, 4, 0);
    damage(FALSE, bin, 8, 4, 2048);
    damage(FALSE, bin, 8, 4, 0x7ffff000);
  }
  // Each key on the way: no key, free, too small for its name or its fields,
  // longer than the store, a name in UTF-16, or another name.
  UINT32 (*const keys[])(void) = { the_root, the_objects, the_settings, the_elements, a_sibling, the_element };
  for (unsigned i = 0; i < ARRAY_SIZE(keys); i++) {
    damage(TRUE, keys[i], 4, 2, 0x6b76);
    damage(TRUE, keys[i], 6, 2, 0);
    damage(TRUE, keys[i], 0, 4, 88);
    damage(TRUE, keys[i], 0, 4, -72);
    damage(TRUE, keys[i], 0, 4, 0x80000000);
    damage(TRUE, keys[i], 0x4c, 2, 0xffff);
    if (i >= 1 && i <= 3) damage(TRUE, keys[i], 0x50, 2, 0x4141);
  }
  // Each list on the way: none, of another kind, or of another length.
  for (unsigned i = 0; i < 4; i++) {
    damage(TRUE, keys[i], 0x20, 4, 0xffffffff);
    damage(TRUE, keys[i], 0x20, 4, 0x7ffffff8);
    damage(TRUE, keys[i], 0x18, 4, 1);
  }
  damage(FALSE, the_list, 4, 2, 0x686c); // "lh"
  damage(FALSE, the_list, 4, 2, 0x696c); // "li"
  damage(FALSE, the_list, 4, 2, 0x6972); // "ri"
  damage(FALSE, the_list, 6, 2, 2);
  damage(FALSE, the_list, 0, 4, -24);
  damage(FALSE, the_list, 0, 4, 32);
  damage(FALSE, the_list, 8, 4, 0xffffffff);
  // A valid list, but not at a multiple of 8.
  build(NAMES("14000006"), 0, 0);
  UINT32 moved = next_cell - 60;
  assert(!get32(at(moved)) && -(INT32)get32(at(the_list())) <= 56);
  memcpy(at(moved), at(the_list()), 56);
  put32(at(elements) + 0x20, moved);
  refused();
  // No elements at all. Windows always has some there.
  build(NULL, 0, 0, 0);
  refused();
  // Not sorted around the place of the setting, or the setting twice.
  build(NAMES("16000048", "14000006"), 0, 0);
  refused();
  build(NAMES("14000006", "16000048", "15000001"), 0, 0);
  refused();
  build(NAMES(ELEMENT, "14000006"), 0, 0);
  refused();
  build(NAMES("16000048", ELEMENT), 0, 0);
  refused();
  build(NAMES(ELEMENT, ELEMENT), 0x1000, 0);
  refused();
  // A name that begins like the setting's, or the other way round, or has a
  // zero inside, is another one.
  build(NAMES("1500000", ELEMENT "0"), 0, 0);
  check_change();
  build(NAMES("15000000", "16000048"), 0, 0);
  put16(at(a_sibling()) + 0x50 + 6, 0);
  assert(SetAvoidLowMemory(b, size, &changes) == EFI_SUCCESS && changes.Count == 5);

  // An element that is not a single number of 8 bytes in a cell of its own, or
  // of 2 to 4 bytes.
  damage(TRUE, the_element, 0x28, 4, 0);
  damage(TRUE, the_element, 0x28, 4, 2);
  damage(TRUE, the_element, 0x2c, 4, 0xffffffff);
  damage(TRUE, the_value_list, 0, 4, 8);
  damage(TRUE, the_value_list, 4, 4, 0xffffffff);
  damage(TRUE, the_value, 4, 2, 0x6b6e);
  damage(TRUE, the_value, 6, 2, 6);
  damage(TRUE, the_value, 20, 2, 0);
  damage(TRUE, the_value, 24, 2, 0x4141);
  damage(TRUE, the_value, 16, 4, 11);
  damage(TRUE, the_value, 8, 4, 4);
  damage(TRUE, the_value, 8, 4, 0x80000000);
  damage(TRUE, the_value, 8, 4, 0x80000001);
  damage(TRUE, the_value, 8, 4, 0x80000005);
  damage(TRUE, the_value, 8, 4, 0x80000008);
  damage(TRUE, the_value, 12, 4, 0xffffffff);
  damage(TRUE, the_value, 0, 4, -24);
  damage(TRUE, the_data, 0, 4, -8);
  damage(TRUE, the_data, 0, 4, 16);
  // No security cell that the new key could share.
  damage(FALSE, the_elements, 0x30, 4, 0xffffffff);
  damage(FALSE, the_security, 4, 2, 0x6b6e);
  damage(FALSE, the_security, 0, 4, 48);
  damage(FALSE, the_security, 0, 4, -16);
  // Or one in the middle of a key on the way: to count would change the offset
  // of its list.
  build(NAMES("14000006", "16000048"), 0, 0);
  put32(at(elements) + 0x30, settings + 0x10);
  put32(at(settings) + 0x10, -24);
  put32(at(settings) + 0x14, 0x6b73);
  refused();
}

// ---------------------------------------------------------------------------
// Files on a volume that can fail.

enum { STORE, BACKUP, MARKER, FILES };
static const CHAR16 *const paths[FILES] = {
  L"\\EFI\\Microsoft\\Boot\\BCD", L"\\EFI\\Microsoft\\Boot\\BCD.UefiSeven.bak", L"\\EFI\\Microsoft\\Boot\\BCD.UefiSeven.unfinished"
};
typedef struct {
  UINT8 *data;      // NULL if there is no such file
  UINTN size;
} IMAGE;
typedef struct {
  IMAGE now;
  IMAGE safe;       // what is on the medium for sure, if dirty
  BOOLEAN dirty;    // not flushed
  BOOLEAN read_only, directory;
} DISK_FILE;
static DISK_FILE disk[FILES];

typedef struct {
  EFI_FILE_PROTOCOL api;
  DISK_FILE *file;
  UINT64 position;
  BOOLEAN writable;
} OPEN_FILE;

static EFI_FILE_PROTOCOL volume;
static unsigned open_files, writes, steps;
static unsigned fail_at[2];             // these calls fail
static unsigned dead_from;              // from this call on the volume takes no writes
static unsigned cut_at;                 // the power fails during this call
static unsigned damage_kind;            // what an interrupted or failed write leaves
enum { NOTHING, EVERYTHING, FIRST_HALF, SECOND_HALF, GARBAGE, OLD_SIZE, DAMAGE_KINDS };
static UINTN capacity;                  // of the volume, for all files
static unsigned corrupt, corrupt_reads; // a file that reads back differently, and how often
static BOOLEAN short_write;

static IMAGE copy_image(IMAGE from) {
  IMAGE copy = from;
  if (from.data) memcpy(copy.data = malloc(from.size + 1), from.data, from.size);
  return copy;
}
static void set_image(IMAGE *to, IMAGE from) {
  free(to->data);
  *to = from;
}
static void flushed(DISK_FILE *f) {
  set_image(&f->safe, (IMAGE){0});
  f->dirty = FALSE;
}

// A write was not completed. What is on the medium now is between the old and
// the new contents, or garbage in every sector that was to be written.
static void damage_writes(void) {
  for (DISK_FILE *f = disk; f < disk + FILES; f++) {
    if (!f->dirty) continue;
    if (damage_kind == NOTHING) {
      set_image(&f->now, copy_image(f->safe));
    } else if (damage_kind != EVERYTHING && f->now.data) {
      UINTN first = f->now.size, last = 0, old_size = f->safe.data ? f->safe.size : 0;
      for (UINTN i = 0; i < f->now.size; i++) {
        if (i < old_size && f->now.data[i] == f->safe.data[i]) continue;
        first = MIN(first, i);
        last = i;
      }
      for (UINTN i = first & ~511; i < f->now.size && i <= (last | 511); i++) {
        UINT8 old = i < old_size ? f->safe.data[i] : 0xdb;
        if (damage_kind == GARBAGE) f->now.data[i] = (UINT8)(i * 7 + 3);
        if (damage_kind == FIRST_HALF && i > (first + last) / 2) f->now.data[i] = old;
        if (damage_kind == SECOND_HALF && i <= (first + last) / 2) f->now.data[i] = old;
      }
      if (damage_kind == OLD_SIZE) f->now.size = MIN(f->now.size, old_size);
    }
    flushed(f);
  }
}

// Every call is a step that can fail, or during which the power fails. After
// that nothing happens any more.
static BOOLEAN no_power(void) {
  return cut_at && steps >= cut_at;
}
static BOOLEAN fails(BOOLEAN writing) {
  steps++;
  if (steps != fail_at[0] && steps != fail_at[1] && steps != cut_at && !(writing && dead_from && steps >= dead_from)) return no_power();
  damage_writes();
  return TRUE;
}
// To call before a file is changed.
static void keep(DISK_FILE *f) {
  if (!f->dirty) f->safe = copy_image(f->now);
  f->dirty = TRUE;
}

static void drop(OPEN_FILE *f) {
  free(f);
  open_files--;
}
static EFI_STATUS EFIAPI file_close(EFI_FILE_PROTOCOL *api) {
  assert(!((OPEN_FILE *)api)->file->dirty);
  drop((OPEN_FILE *)api);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_delete(EFI_FILE_PROTOCOL *api) {
  OPEN_FILE *f = (OPEN_FILE *)api;
  DISK_FILE *file = f->file;
  assert(f->writable && file != &disk[STORE] && !file->directory);
  drop(f);
  if (!no_power()) {
    keep(file);
    set_image(&file->now, (IMAGE){0});
  }
  if (fails(TRUE)) return EFI_WARN_DELETE_FAILURE;
  flushed(file);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_get_info(EFI_FILE_PROTOCOL *api, EFI_GUID *guid, UINTN *n, VOID *out) {
  OPEN_FILE *f = (OPEN_FILE *)api;
  if (fails(FALSE)) return EFI_DEVICE_ERROR;
  if (*n < sizeof(EFI_FILE_INFO)) {
    *n = sizeof(EFI_FILE_INFO);
    return EFI_BUFFER_TOO_SMALL;
  }
  // FAT without a creation time: the month and the day are 0.
  *(EFI_FILE_INFO *)out = (EFI_FILE_INFO){
    .Size = sizeof(EFI_FILE_INFO), .FileSize = f->file->now.size, .Attribute = f->file->directory ? EFI_FILE_DIRECTORY : 0,
    .CreateTime.Year = 1980, .LastAccessTime.Year = 1980, .ModificationTime.Year = 1980
  };
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_set_info(EFI_FILE_PROTOCOL *api, EFI_GUID *guid, UINTN n, VOID *data) {
  OPEN_FILE *f = (OPEN_FILE *)api;
  EFI_FILE_INFO *info = data;
  assert(f->writable && n == info->Size && info->FileSize < f->file->now.size);
  // The store only gets its old size back.
  assert(info->FileSize == (f->file == &disk[STORE] ? size : 0));
  if (info->CreateTime.Year || info->LastAccessTime.Year || info->ModificationTime.Year) return EFI_INVALID_PARAMETER;
  if (!no_power()) {
    keep(f->file);
    f->file->now.size = info->FileSize;
    writes++;
  }
  return fails(TRUE) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_set_position(EFI_FILE_PROTOCOL *api, UINT64 position) {
  ((OPEN_FILE *)api)->position = position;
  return fails(FALSE) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_read(EFI_FILE_PROTOCOL *api, UINTN *n, VOID *out) {
  OPEN_FILE *f = (OPEN_FILE *)api;
  if (fails(FALSE)) return EFI_DEVICE_ERROR;
  *n = MIN(*n, f->file->now.size - f->position);
  memcpy(out, f->file->now.data + f->position, *n);
  if (*n && writes && f->file == &disk[corrupt] && corrupt_reads) {
    ((UINT8 *)out)[*n / 2] ^= 1;
    corrupt_reads--;
  }
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_write(EFI_FILE_PROTOCOL *api, UINTN *n, VOID *data) {
  OPEN_FILE *f = (OPEN_FILE *)api;
  DISK_FILE *file = f->file;
  // One part must be safe before the next. Only an old backup can go at once.
  assert(f->writable && (!file->dirty || (file == &disk[BACKUP] && !file->now.size)));
  // Before the store changes there is a complete backup, and the next start
  // knows that it has to restore it.
  if (file == &disk[STORE]) {
    assert(disk[MARKER].now.data && !disk[MARKER].dirty && !disk[BACKUP].dirty);
    assert(disk[BACKUP].now.size == size && !memcmp(disk[BACKUP].now.data, b, size));
  }
  if (file == &disk[BACKUP]) assert(!disk[MARKER].now.data);
  if (no_power()) return EFI_DEVICE_ERROR;
  UINTN end = f->position + *n, others = 0;
  for (unsigned i = 0; i < FILES; i++) others += &disk[i] != file && disk[i].now.data ? disk[i].now.size : 0;
  BOOLEAN full = end > file->now.size && end + others > capacity;
  if (short_write || full) {
    end = full ? MAX(f->position, capacity - others) : end - 1;
    *n = end - f->position;
  }
  keep(file);
  file->now.data = realloc(file->now.data, MAX(end, file->now.size) + 1);
  memcpy(file->now.data + f->position, data, *n);
  file->now.size = MAX(end, file->now.size);
  f->position = end;
  writes++;
  if (fails(TRUE)) return EFI_DEVICE_ERROR;
  if (full || short_write) flushed(file); // Nothing follows.
  return full ? EFI_VOLUME_FULL : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI file_flush(EFI_FILE_PROTOCOL *api) {
  if (fails(TRUE)) return EFI_DEVICE_ERROR;
  flushed(((OPEN_FILE *)api)->file);
  return EFI_SUCCESS;
}
static BOOLEAN same(const CHAR16 *a, const CHAR16 *b) {
  while (*a && *a == *b) a++, b++;
  return *a == *b;
}
static EFI_STATUS EFIAPI file_open(EFI_FILE_PROTOCOL *from, EFI_FILE_PROTOCOL **out, CHAR16 *path, UINT64 mode, UINT64 attributes) {
  assert(from == &volume && !attributes);
  unsigned i = 0;
  while (!same(path, paths[i])) assert(++i < FILES);
  DISK_FILE *file = &disk[i];
  BOOLEAN create = (mode & EFI_FILE_MODE_CREATE) && !file->now.data;
  assert(i != STORE || !(mode & EFI_FILE_MODE_CREATE));
  if (create && !no_power()) {
    keep(file);
    file->now.data = malloc(1);
  }
  if (fails(create)) return EFI_DEVICE_ERROR;
  if (!file->now.data) return EFI_NOT_FOUND;
  if (file->read_only && (mode & EFI_FILE_MODE_WRITE)) return EFI_ACCESS_DENIED;
  OPEN_FILE *f = calloc(1, sizeof(*f));
  f->api = (EFI_FILE_PROTOCOL){
    .Close = file_close, .Delete = file_delete, .Read = file_read, .Write = file_write, .GetInfo = file_get_info,
    .SetInfo = file_set_info, .SetPosition = file_set_position, .Flush = file_flush
  };
  f->file = file;
  f->writable = (mode & EFI_FILE_MODE_WRITE) != 0;
  *out = &f->api;
  open_files++;
  return EFI_SUCCESS;
}

static void no_failures(void) {
  steps = writes = fail_at[0] = fail_at[1] = dead_from = cut_at = corrupt_reads = 0;
  damage_kind = NOTHING;
  capacity = MAX_UINT32;
  short_write = FALSE;
}
static void copy_disk(DISK_FILE *to, const DISK_FILE *from) {
  for (unsigned i = 0; i < FILES; i++) {
    assert(!from[i].dirty && !to[i].dirty);
    free(to[i].now.data);
    to[i] = from[i];
    to[i].now = copy_image(from[i].now);
  }
}

// A store of an earlier time that Windows has changed since then. It is valid
// and longer.
static IMAGE old;
// What the store in b must become.
static IMAGE target;

// A volume with the store in b, and maybe an old backup.
static void format(BOOLEAN old_backup) {
  copy_disk(disk, (DISK_FILE[FILES]){0});
  disk[STORE].now = copy_image((IMAGE){ b, size });
  if (old_backup) disk[BACKUP].now = copy_image(old);
  set_image(&target, (IMAGE){ calloc(1, size + HIVE_GROWTH), size });
  memcpy(target.data, b, size);
  if (!EFI_ERROR(SetAvoidLowMemory(target.data, size, &changes))) target.size = changes.Size;
  no_failures();
  volume.Open = file_open;
}

static BOOLEAN is(unsigned file, IMAGE image) {
  return disk[file].now.data && disk[file].now.size == image.size && !memcmp(disk[file].now.data, image.data, image.size);
}
static BOOLEAN is_original(unsigned file) { return is(file, (IMAGE){ b, size }); }
static BOOLEAN marked(void) { return disk[MARKER].now.data != NULL; }

// What the user gets to know. READY and DECLINED are without a message.
typedef enum { READY, DECLINED, CHANGED, UNCHANGED, DAMAGED } RESULT;
static EFI_STATUS reason;

// A start of UefiSeven, as PrepareBootConfiguration does it.
static RESULT start(BOOLEAN approve) {
  BOOT_CONFIGURATION c;
  RESULT result = READY;
  reason = RecoverBootConfiguration(&volume);
  if (!EFI_ERROR(reason)) {
    reason = ReadBootConfiguration(&volume, &c);
    assert(EFI_ERROR(reason) || !reason);
    if (EFI_ERROR(reason)) {
      result = UNCHANGED;
    } else if (c.Changes.Count) {
      unsigned before = writes;
      result = DECLINED;
      if (approve) {
        result = UNCHANGED;
        reason = BackUpBootConfiguration(&volume, &c);
        if (!EFI_ERROR(reason)) {
          reason = WriteBootConfiguration(&volume, &c);
          if (!EFI_ERROR(reason)) result = CHANGED;
          else if (EFI_ERROR(RestoreBootConfiguration(&volume, &c))) result = DAMAGED;
        }
      }
      assert(approve || writes == before);
    }
    FreeBootConfiguration(&c);
    assert(!c.Original && !c.Changed);
  } else {
    result = DAMAGED;
  }
  assert(!open_files && !allocations);
  return result;
}

// The next start without any trouble. The store is the original or has the
// setting, nothing else, and is ready for Windows after the user has agreed.
static void check_next_start(void) {
  no_failures();
  RESULT result = start(FALSE);
  assert(result == READY ? is(STORE, target) : result == DECLINED && is_original(STORE));
  assert(!marked());
  // The start after that has nothing left to do.
  writes = 0;
  assert(start(FALSE) == result && !writes);
  result = start(TRUE);
  assert((result == READY || result == CHANGED) && is(STORE, target) && !marked());
}

// How often the tests below reach the cases that matter.
static struct { unsigned restored, damaged, no_backup, recovered; } reached;

// The store in b is changed on a volume that fails at any step.
static void test_steps(BOOLEAN old_backup) {
  static DISK_FILE half[FILES];
  format(old_backup);
  assert(start(FALSE) == DECLINED && is_original(STORE) && (old_backup ? is(BACKUP, old) : !disk[BACKUP].now.data));
  format(old_backup);
  assert(start(TRUE) == CHANGED && is(STORE, target) && is_original(BACKUP) && !marked());
  assert(is_sound(disk[STORE].now.data, disk[STORE].now.size) && contents.number == 0x1000 && !contents.leaks);
  unsigned all = steps;
  check_next_start();

  for (damage_kind = 0; damage_kind < DAMAGE_KINDS; damage_kind++) {
    unsigned kind = damage_kind;
    for (unsigned first = 1; first <= all; first++) {
      // One failure. The user hears about it, and the store is as before. Only
      // the marker can be looked for at the start and deleted at the end
      // without success and without harm.
      format(old_backup);
      damage_kind = kind;
      fail_at[0] = first;
      RESULT result = start(TRUE);
      unsigned steps_then = steps;
      BOOLEAN harmless = first == 1 || first >= all - 1;
      assert(harmless ? result == CHANGED && is(STORE, target) : result == UNCHANGED && is_original(STORE) && !marked());
      reached.restored += result == UNCHANGED && is_original(BACKUP);
      // An incomplete backup is gone. An old one can be untouched, and an empty
      // one can be left if the file could be created but not examined.
      reached.no_backup += !disk[BACKUP].now.data;
      assert(!disk[BACKUP].now.data || !disk[BACKUP].now.size || is_original(BACKUP) || is(BACKUP, old));
      check_next_start();

      // And another one. If the store cannot be restored, the next start can.
      for (unsigned second = first + 1; second <= steps_then; second++) {
        format(old_backup);
        damage_kind = kind;
        fail_at[0] = first;
        fail_at[1] = second;
        result = start(TRUE);
        assert(result == CHANGED ? is(STORE, target) : is_original(STORE) || (result == DAMAGED && marked() && is_original(BACKUP)));
        reached.damaged += result == DAMAGED && !is_original(STORE);
        check_next_start();
      }

      // Nothing can be written any more, now and at the next start.
      format(old_backup);
      damage_kind = kind;
      dead_from = first;
      result = start(TRUE);
      assert(result == CHANGED ? is(STORE, target) : is_original(STORE) || (result == DAMAGED && marked() && is_original(BACKUP)));
      if (result == DAMAGED && !is_original(STORE)) {
        steps = damage_kind = 0;
        dead_from = 1;
        assert(start(TRUE) == DAMAGED && marked());
      }
      check_next_start();

      // The power fails, and again during any step of the next start.
      format(old_backup);
      damage_kind = kind;
      cut_at = first;
      start(TRUE);
      copy_disk(half, disk);
      BOOLEAN repairs = !is_original(STORE) && !is(STORE, target);
      assert(!repairs || (marked() && is_original(BACKUP)));
      reached.recovered += repairs;
      check_next_start();
      for (unsigned i = 0, total; half[MARKER].now.data && i < DAMAGE_KINDS; i++) {
        copy_disk(disk, half);
        no_failures();
        start(FALSE);
        total = steps;
        for (unsigned second = 1; second <= total; second++) {
          copy_disk(disk, half);
          no_failures();
          damage_kind = i;
          cut_at = second;
          start(FALSE);
          check_next_start();
        }
      }
    }
    damage_kind = kind;
  }
  copy_disk(half, (DISK_FILE[FILES]){0});
}

// A store that Windows has written after the one in b. It counts up when it
// begins and when it is done.
static IMAGE written_later(unsigned begun, unsigned done, UINT64 time) {
  IMAGE later = copy_image(target);
  put32(later.data + 4, get32(later.data + 4) + begun);
  put32(later.data + 8, get32(later.data + 8) + done);
  put32(later.data + 12, get32(later.data + 12) + (UINT32)time);
  put32(later.data + 16, get32(later.data + 16) + (UINT32)(time >> 32));
  put32(later.data + 508, checksum(later.data));
  return later;
}

// What Windows or the user can have done between an interrupted change and the
// next start, or without any.
static void test_other_writers(void) {
  build(NAMES("14000006", "16000048"), 0, 0);

  // The marker alone does not make a backup current. Windows counts its writes
  // or at least stores the time.
  for (unsigned i = 0; i < 3; i++) {
    format(FALSE);
    disk[BACKUP].now = copy_image((IMAGE){ b, size });
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    IMAGE later = written_later(i == 0, i == 0, i == 1 ? 1 : i == 2 ? 1ull << 32 : 0);
    set_image(&disk[STORE].now, copy_image(later));
    assert(start(TRUE) == READY && is(STORE, later) && is_original(BACKUP) && !marked());
    // That also goes for a form that is not known here.
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    put32(later.data + 24, 5);
    put32(later.data + 508, checksum(later.data));
    set_image(&disk[STORE].now, copy_image(later));
    assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_CORRUPTED && is(STORE, later) && !marked());
    free(later.data);
  }
  // Nor is a write of Windows undone that was interrupted itself. But a header
  // with a wrong checksum says nothing about who has written it.
  for (unsigned i = 0; i < 3; i++) {
    format(FALSE);
    disk[BACKUP].now = copy_image((IMAGE){ b, size });
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    IMAGE later = written_later(i != 1, i != 0, 0);
    if (i == 2) later.data[508] ^= 1;
    set_image(&disk[STORE].now, copy_image(later));
    if (i == 2) assert(start(FALSE) == DECLINED && is_original(STORE) && !marked());
    else assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_CORRUPTED && is(STORE, later) && !marked());
    free(later.data);
  }

  // The change was complete, or had not begun. Then nothing is written.
  for (unsigned i = 0; i < 2; i++) {
    format(FALSE);
    disk[BACKUP].now = copy_image((IMAGE){ b, size });
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    if (i) set_image(&disk[STORE].now, copy_image(target));
    assert(start(FALSE) == (i ? READY : DECLINED) && !writes && !marked() && (i ? is(STORE, target) : is_original(STORE)));
  }

  // Cut off at any length, or unreadable.
  for (UINTN n = 0; n <= size; n += n < 512 ? 128 : 512) {
    format(FALSE);
    disk[BACKUP].now = copy_image((IMAGE){ b, size });
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    disk[STORE].now.size = n;
    assert(start(FALSE) == DECLINED && is_original(STORE) && !marked());
    // Without the marker nobody knows what has happened. The backup can be
    // complete, but it can also be old.
    for (unsigned i = 0; i < 2 && n < size; i++) {
      format(i);
      if (!i) disk[BACKUP].now = copy_image((IMAGE){ b, size });
      disk[STORE].now.size = n;
      IMAGE before = copy_image(disk[STORE].now);
      assert(start(TRUE) == UNCHANGED && is(STORE, before) && !writes && HasBootConfigurationBackup(&volume));
      free(before.data);
    }
  }

  // A backup that does not exist or is not complete cannot be restored, and
  // the store is judged on its own.
  for (UINTN n = 0; n < size; n += size / 4) {
    format(FALSE);
    if (n) disk[BACKUP].now = (IMAGE){ copy_image((IMAGE){ b, size }).data, n };
    assert(!HasBootConfigurationBackup(&volume));
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    assert(start(FALSE) == DECLINED && is_original(STORE) && !marked() && !writes);
    // The same without the marker, after the power failed while it was written.
    assert(start(TRUE) == CHANGED && is(STORE, target) && is_original(BACKUP));
  }
  format(FALSE);
  disk[BACKUP].now = (IMAGE){ malloc(1), 0 };
  assert(!HasBootConfigurationBackup(&volume));

  // A backup that cannot be read right now. The next start tries again.
  for (unsigned i = 2; i <= 5; i++) {
    format(FALSE);
    disk[BACKUP].now = copy_image((IMAGE){ b, size });
    disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
    disk[STORE].now.size = 1000;
    fail_at[0] = i;
    assert(start(TRUE) == DAMAGED && steps == i && !writes && marked());
    check_next_start();
  }

  // A marker that cannot be deleted. A complete change stays, and otherwise
  // the backup is not overwritten.
  format(FALSE);
  disk[BACKUP].now = copy_image((IMAGE){ b, size });
  disk[MARKER] = (DISK_FILE){ .now.data = calloc(1, 1), .read_only = TRUE };
  assert(start(TRUE) == UNCHANGED && reason == EFI_ACCESS_DENIED && is_original(STORE) && is_original(BACKUP) && !writes);
  set_image(&disk[STORE].now, copy_image(target));
  assert(start(TRUE) == READY && is(STORE, target) && !writes);

  // The store is gone. Nobody knows why, so that the user has to decide.
  format(FALSE);
  disk[BACKUP].now = copy_image((IMAGE){ b, size });
  disk[MARKER].now = (IMAGE){ calloc(1, 1), 0 };
  set_image(&disk[STORE].now, (IMAGE){0});
  assert(start(TRUE) == DAMAGED && reason == EFI_NOT_FOUND && is_original(BACKUP) && marked());
}

static void test_files(void) {
  build(NAMES("15000011"), 0, 20000);
  put32(b + 12, 77);
  put32(b + 508, checksum(b));
  old = copy_image((IMAGE){ b, size });
  // The file grows, or it has room already, or a low value is replaced.
  build(NAMES("14000006", "16000048"), 0, 0);
  test_steps(FALSE);
  test_steps(TRUE);
  build(NAMES("14000006", "16000048"), 0, 8192);
  test_steps(TRUE);
  build(NAMES("14000006", ELEMENT), 0xfff, 0);
  test_steps(TRUE);
  assert(reached.restored && reached.damaged && reached.no_backup && reached.recovered);
  test_other_writers();

  // The setting is there: no access but reading.
  build(NAMES(ELEMENT), 0x1000, 0);
  format(FALSE);
  disk[STORE].read_only = TRUE;
  assert(start(TRUE) == READY && !writes && !disk[BACKUP].now.data);

  build(NAMES("14000006"), 0, 0);
  format(FALSE);
  disk[STORE].read_only = TRUE;
  assert(start(TRUE) == UNCHANGED && reason == EFI_ACCESS_DENIED && !writes && !disk[BACKUP].now.data);
  // No backup, no change.
  format(TRUE);
  disk[BACKUP].read_only = TRUE;
  assert(start(TRUE) == UNCHANGED && reason == EFI_ACCESS_DENIED && is_original(STORE) && is(BACKUP, old));
  format(TRUE);
  disk[BACKUP].directory = TRUE;
  assert(start(TRUE) == UNCHANGED && reason == EFI_ACCESS_DENIED && is_original(STORE) && is(BACKUP, old));
  format(FALSE);
  capacity = size + 100;
  assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_FULL && is_original(STORE) && !disk[BACKUP].now.data);
  format(FALSE);
  short_write = TRUE;
  assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_FULL && is_original(STORE) && !disk[BACKUP].now.data);
  format(FALSE);
  corrupt = BACKUP;
  corrupt_reads = 1;
  assert(start(TRUE) == UNCHANGED && reason == EFI_CRC_ERROR && is_original(STORE) && !disk[BACKUP].now.data);
  // The backup fits, but the store cannot grow, or only in part.
  for (UINTN more = 0; more < 4096; more += 1000) {
    format(FALSE);
    capacity = 2 * size + more;
    assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_FULL && is_original(STORE) && is_original(BACKUP) && !marked());
  }
  // The store reads back differently, once or forever.
  format(FALSE);
  corrupt = STORE;
  corrupt_reads = 1;
  assert(start(TRUE) == UNCHANGED && reason == EFI_CRC_ERROR && is_original(STORE) && is_original(BACKUP) && !marked());
  format(FALSE);
  corrupt_reads = MAX_UINT32;
  assert(start(TRUE) == DAMAGED && is_original(BACKUP) && marked());
  check_next_start();

  // A store that is not understood is not touched. Nor is one that is not there.
  build(NAMES("14000006"), 0, 0);
  b[8]++;
  format(FALSE);
  assert(start(TRUE) == UNCHANGED && reason == EFI_VOLUME_CORRUPTED && !writes && !disk[BACKUP].now.data);
  set_image(&disk[STORE].now, (IMAGE){0});
  assert(start(TRUE) == UNCHANGED && reason == EFI_NOT_FOUND && !writes);
  disk[STORE].now = (IMAGE){ malloc(1), 0 };
  assert(start(TRUE) == UNCHANGED && reason == EFI_BAD_BUFFER_SIZE && !writes);
  disk[STORE].now.size = SIZE_16MB + 1;
  assert(start(TRUE) == UNCHANGED && reason == EFI_BAD_BUFFER_SIZE && !writes);
  disk[STORE].now.size = 0;
  copy_disk(disk, (DISK_FILE[FILES]){0});
  set_image(&old, (IMAGE){0});
  set_image(&target, (IMAGE){0});
}

// ---------------------------------------------------------------------------
// Any contents. Nothing may be accessed outside of the buffer, which is ASan's
// matter, and a success must have a meaning.

static int check_any(const UINT8 *data, UINTN n) {
  HIVE_CHANGES c;
  UINT8 *store = malloc(n + HIVE_GROWTH), *file = malloc(n + HIVE_GROWTH);
  memcpy(store, data, n);
  memset(store + n, 0xa5, HIVE_GROWTH);
  memcpy(file, store, n + HIVE_GROWTH);
  int result = 0;
  if (!EFI_ERROR(SetAvoidLowMemory(store, n, &c))) {
    result = c.Count ? 2 : 1;
    if (c.Size < n || c.Size > n + HIVE_GROWTH || c.Count > ARRAY_SIZE(c.Part)) abort();
    // The parts are all that has changed.
    for (UINTN i = 0; i < c.Count; i++) {
      if (c.Part[i].Offset > c.Size || c.Part[i].Size > c.Size - c.Part[i].Offset) abort();
      memcpy(file + c.Part[i].Offset, store + c.Part[i].Offset, c.Part[i].Size);
    }
    if (memcmp(file, store, c.Size)) abort();
    if (EFI_ERROR(SetAvoidLowMemory(store, c.Size, &c)) || c.Count) abort();
  } else if (c.Count) {
    abort();
  }
  free(store);
  free(file);
  return result;
}

static void repair(UINT8 *store) {
  put32(store + 508, checksum(store));
}

#ifdef FUZZ
// For libFuzzer: clang with the options in test_efi.sh, but with -DFUZZ and
// -fsanitize=fuzzer instead of -Werror.
int LLVMFuzzerTestOneInput(const UINT8 *data, size_t n) {
  if (n >= 512) {
    UINT8 *copy = malloc(n);
    memcpy(copy, data, n);
    repair(copy);
    check_any(copy, n);
    free(copy);
  } else {
    check_any(data, n);
  }
  return 0;
}
#else
static UINT32 seed = 1;
static UINT32 rnd(void) {
  seed ^= seed << 13;
  seed ^= seed >> 17;
  return seed ^= seed << 5;
}

static void test_any(unsigned rounds) {
  static const UINT32 edges[] = { 0, 1, 7, 8, 32, 0xfff, 0x1000, 0x7fffffff, 0x80000000, 0xfffff000, 0xfffffff8, 0xffffffff };
  unsigned results[3] = {0};
  UINT8 *copy = malloc(size);
  for (unsigned i = 0; i < rounds; i++) {
    memcpy(copy, b, size);
    for (unsigned j = rnd() % 4 + 1; j; j--) {
      // Mostly where the cells are and not in the free space.
      UINT32 to = rnd() % 8 ? rnd() % (UINT32)size & ~3u : rnd() % 512 & ~3u;
      switch (rnd() % 4) {
        case 0: put32(copy + to, edges[rnd() % ARRAY_SIZE(edges)]); break;
        case 1: put32(copy + to, rnd() % next_cell & ~7u); break;
        case 2: copy[to + rnd() % 4] ^= 1 << rnd() % 8; break;
        case 3: memcpy(copy + to, b + (rnd() % (UINT32)size & ~3u), 4); break;
      }
    }
    repair(copy);
    results[check_any(copy, size)]++;
  }
  free(copy);
  assert(results[0] && results[2]);
}

// A store that Windows has made.
static void check_real(const char *path) {
  FILE *f = fopen(path, "rb");
  assert(f);
  free(b);
  b = malloc(SIZE_16MB + HIVE_GROWTH);
  size = fread(b, 1, SIZE_16MB, f);
  fclose(f);
  next_cell = 4096;
  b = realloc(b, size + HIVE_GROWTH);
  assert(is_sound(b, size));
  BOOLEAN needs_change = !contents.found || contents.number < 0x1000;
  printf("%s: %zu bytes, %u lost cells, avoidlowmemory %s\n", path, (size_t)size, contents.leaks,
         contents.found ? needs_change ? "too low" : "set" : "missing");
  if (size < SIZE_1MB) test_any(20000);
  if (needs_change) check_change();
}

int main(int argc, char **argv) {
  test_change();
  test_refusals();
  test_files();
  assert(!allocations);
  for (unsigned i = 0; i < 2; i++) {
    build(NAMES("14000006", i ? ELEMENT : "15000011", "16000048"), 0, 0);
    test_any(100000);
  }
  for (int i = 1; i < argc; i++) check_real(argv[i]);
  free(b);
  puts("Passed boot configuration change, refusals, write order, failures and hostile stores.");
  return 0;
}
#endif
