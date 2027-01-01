// Exercise UefiMain on the host, including the no-display path through Launch,
// the handler's fallback location in the video ROM area and the record that
// follows the display until boot services end.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"

// Page zero up to the end of the BIOS data area.
static union {
  IVT_ENTRY vectors[256];
  UINT8 bytes[0x500];
} low;
#define ivt low.vectors
#define video_mode low.bytes[0x449]
// The handler's description of the display: in its reserved page, or at
// 0040:00F0 if the handler is in the video ROM area.
#define page_record (handler + 0x200)
#define bda_record (low.bytes + 0x4f0)
#define RECORD_SIZE 16
static IVT_ENTRY original;
static const CHAR16 self[] = L"\\EFI\\Boot\\bootx64.efi";
static BOOLEAN owned, requested, rejected, probed, launched;
static BOOLEAN handler_page;
// The display, if any: where its framebuffer is when UefiSeven starts and
// where the loader has moved it by the time boot services end.
#define HIGH 0x100000000ULL
static BOOLEAN gop;
static UINT64 gop_base = HIGH, exit_base = 0x90000000;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION gop_info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE gop_mode;
// The ExitBootServices notification while its event is open.
static EFI_EVENT_NOTIFY at_exit;
static VOID *exit_context;
static UINT8 handler[EFI_PAGE_SIZE];

// The video ROM area at 0xC0000 behind a chipset that drops writes while
// the area is protected. The processor sees its cache first, so a dropped
// write reads back until the cache is flushed.
#define ROM_BASE 0xc0000
#define ROM_SIZE 0x10000
static UINT8 rom_memory[ROM_SIZE], rom_seen[ROM_SIZE];
static BOOLEAN rom_writable;
static BOOLEAN in_rom(UINTN a, UINTN n) { return a >= ROM_BASE && a + n <= ROM_BASE + ROM_SIZE; }

// What the firmware offers for that area, one scenario per row of rom_cases.
typedef enum { ABSENT, WORKS, INERT, UNLOCKS_ONCE } REGION;
typedef struct {
  const char *name;
  REGION v1, v2;       // EFI_LEGACY_REGION_PROTOCOL and EFI_LEGACY_REGION2_PROTOCOL
  BOOLEAN writable;    // as the firmware leaves the area
  BOOLEAN installs;    // the handler is in place at launch
  BOOLEAN protects;    // and write-protected
  BOOLEAN restores;    // the area is as found after a failed launch
  unsigned calls[2][2]; // expected [v1, v2][UnLock, Lock]
} ROM_CASE;
static const ROM_CASE *rom_case;
static unsigned page_requests, region_calls[2][2];
static const CHAR16 *errors[8];
static unsigned error_count;

// The allocation must still request physical zero. Redirect only the
// subsequent IVT dereference to an ordinary, sanitizer-checked host buffer.
static UINTN ivt_base(void) { return requested ? (UINTN)ivt : IVT_ADDRESS; }
#define IVT_ADDRESS ivt_base()
// The reserved handler page at 0x9d000 and the video ROM area are host
// buffers as well.
static VOID *host(VOID *p) {
  if (in_rom((UINTN)p, 1)) return rom_seen + ((UINTN)p - ROM_BASE);
  return (UINTN)p >> 12 == 0x9d ? handler + ((UINTN)p & 0xfff) : p;
}
#define CopyMem(d, s, n) CopyMem(host(d), host((VOID *)(s)), n)
#define CompareMem(a, b, n) CompareMem(host((VOID *)(a)), host((VOID *)(b)), n)
#include "UefiSeven.c"
#undef IVT_ADDRESS
#undef CopyMem
#undef CompareMem

EFI_GUID gEfiFileInfoGuid, gEfiLoadedImageProtocolGuid, gEfiSimpleFileSystemProtocolGuid;
EFI_GUID gEfiLegacyRegionProtocolGuid, gEfiLegacyRegion2ProtocolGuid;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiUgaDrawProtocolGuid, gEfiConsoleControlProtocolGuid, gEfiPciIoProtocolGuid;
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;

static EFI_STATUS EFIAPI allocate(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type,
                                  UINTN pages, EFI_PHYSICAL_ADDRESS *address) {
  if (type == EfiReservedMemoryType) {
    // Only 0x9d000 of the handler's window is free, or no page at all.
    assert(gop && owned && !handler_page && how == AllocateAddress && pages == 1);
    assert(*address >= 0x90000 && *address <= 0x9f000);
    page_requests++;
    if (rom_case || *address != 0x9d000) return EFI_NOT_FOUND;
    handler_page = TRUE;
    return EFI_SUCCESS;
  }
  assert(!requested && how == AllocateAddress && type == EfiBootServicesCode);
  assert(*address == 0 && pages == 1);
  requested = TRUE;
  if (rejected) return EFI_NOT_FOUND;
  owned = TRUE;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI release(EFI_PHYSICAL_ADDRESS address, UINTN pages) {
  if (address == 0x9d000) {
    assert(gop && handler_page && launched && owned && pages == 1);
    handler_page = FALSE;
    return EFI_SUCCESS;
  }
  assert(launched && owned && address == 0 && pages == 1);
  owned = FALSE;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE how, EFI_GUID *guid, VOID *key,
                                UINTN *count, EFI_HANDLE **handles) {
  assert(owned && !launched && how == ByProtocol);
  // Only a framebuffer above 4 GiB makes the PCI bus worth searching.
  // No VGA compatible card is found there.
  if (guid == &gEfiPciIoProtocolGuid) {
    assert(gop && gop_base >= HIGH);
    return EFI_NOT_FOUND;
  }
  assert(guid == &gEfiGraphicsOutputProtocolGuid);
  probed = TRUE;
  return EFI_NOT_FOUND;
}

// The legacy region protocols differ in the type of their first argument only.
static EFI_STATUS region(unsigned version, BOOLEAN unlock, UINT32 start, UINT32 length, UINT32 *granularity) {
  REGION kind = version == 1 ? rom_case->v1 : rom_case->v2;
  assert(kind != ABSENT && granularity);
  assert(start == ROM_BASE && length == ROM_SIZE);
  *granularity = ROM_SIZE;
  if (kind == WORKS || (kind == UNLOCKS_ONCE && !(unlock && region_calls[version - 1][0]))) {
    rom_writable = unlock;
  }
  region_calls[version - 1][!unlock]++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI unlock1(EFI_LEGACY_REGION_PROTOCOL *p, UINT32 start, UINT32 length, UINT32 *g) {
  return region(1, TRUE, start, length, g);
}
static EFI_STATUS EFIAPI lock1(EFI_LEGACY_REGION_PROTOCOL *p, UINT32 start, UINT32 length, UINT32 *g) {
  return region(1, FALSE, start, length, g);
}
static EFI_STATUS EFIAPI unlock2(EFI_LEGACY_REGION2_PROTOCOL *p, UINT32 start, UINT32 length, UINT32 *g) {
  return region(2, TRUE, start, length, g);
}
static EFI_STATUS EFIAPI lock2(EFI_LEGACY_REGION2_PROTOCOL *p, UINT32 start, UINT32 length, UINT32 *g) {
  return region(2, FALSE, start, length, g);
}
static EFI_STATUS EFIAPI locate_protocol(EFI_GUID *guid, VOID *registration, VOID **out) {
  static EFI_LEGACY_REGION_PROTOCOL v1 = { .UnLock = unlock1, .Lock = lock1 };
  static EFI_LEGACY_REGION2_PROTOCOL v2 = { .UnLock = unlock2, .Lock = lock2 };
  // The video ROM area is left alone while a low page is free.
  assert(rom_case && owned);
  if (guid == &gEfiLegacyRegionProtocolGuid && rom_case->v1 != ABSENT) *out = &v1;
  else if (guid == &gEfiLegacyRegion2ProtocolGuid && rom_case->v2 != ABSENT) *out = &v2;
  else return EFI_NOT_FOUND;
  return EFI_SUCCESS;
}

// A flush writes the cache back. The chipset drops that write while the
// area is protected, and the next read comes from memory.
VOID *EFIAPI WriteBackInvalidateDataCacheRange(VOID *address, UINTN n) {
  UINTN a = (UINTN)address - ROM_BASE;
  if (!in_rom((UINTN)address, n)) return address;
  if (rom_writable) memcpy(rom_memory + a, rom_seen + a, n);
  else memcpy(rom_seen + a, rom_memory + a, n);
  return address;
}

static BOOLEAN said(const char *words) {
  for (unsigned i = 0; i < error_count; i++) {
    for (const CHAR16 *p = errors[i]; *p; p++) {
      UINTN n = 0;
      while (words[n] && p[n] == (CHAR16)words[n]) n++;
      if (!words[n]) return TRUE;
    }
  }
  return FALSE;
}

static EFI_STATUS EFIAPI create_event(UINT32 type, EFI_TPL tpl, EFI_EVENT_NOTIFY notify,
                                      VOID *context, EFI_EVENT *event) {
  // The notification is given the record that the handler reads.
  assert(gop && !at_exit && type == EVT_SIGNAL_EXIT_BOOT_SERVICES && tpl == TPL_NOTIFY);
  assert(context == (rom_case ? (VOID *)bda_record : (VOID *)0x9d200));
  at_exit = notify;
  exit_context = context;
  *event = &at_exit;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI close_event(EFI_EVENT event) {
  assert(event == &at_exit && at_exit && launched);
  at_exit = NULL;
  return EFI_SUCCESS;
}

static void set_display(UINT32 width, UINT32 height, UINT32 pitch, UINT64 base) {
  gop_info = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = width, .VerticalResolution = height, .PixelsPerScanLine = pitch
  };
  gop_mode = (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE){
    .Info = &gop_info, .MaxMode = 1, .SizeOfInfo = sizeof(gop_info),
    .FrameBufferBase = base, .FrameBufferSize = pitch * height * 4
  };
}

// Records as Int10hHandler.asm reads them: width, height, bytes per scan
// line, framebuffer, 64 KiB units, flags, two unused bytes and the check.
static const UINT8 NO_MODE[RECORD_SIZE] = { [15] = 0x5a };
static const UINT8 MODE_1024[RECORD_SIZE] = { 0x00, 0x04, 0x00, 0x03, 0x00, 0x10, 0, 0, 0, 0x80, 48, 0, 1, 0, 0, 0x92 };
static const UINT8 MODE_800[RECORD_SIZE] = { 0x20, 0x03, 0x58, 0x02, 0x00, 0x0d, 0, 0, 0, 0x90, 31, 0, 1, 0, 0, 0x20 };

// What the firmware left at 0040:00F0.
static UINT8 found_byte(UINTN i) { return (UINT8)(0x31 + i); }
static BOOLEAN bda_as_found(void) {
  for (UINTN i = 0; i < RECORD_SIZE; i++) {
    if (bda_record[i] != found_byte(i)) return FALSE;
  }
  return TRUE;
}

EFI_STATUS __wrap_Launch(CHAR16 *path, VOID (*wait)(BOOLEAN)) {
  const CHAR16 expected[] = L"\\EFI\\Boot\\bootx64.original.efi";
  assert(memcmp(path, expected, sizeof(expected)) == 0);
  // In the ROM cases the handler must be in memory, not only in the cache.
  UINT8 *image = rom_case ? rom_memory : handler;
  UINT8 *record = rom_case ? bda_record : page_record;
  UINT16 segment = rom_case ? ROM_BASE >> 4 : 0x9d00;
  assert(requested && !launched && owned == !rejected && handler_page == (gop && !rom_case));
  assert(probed == (owned && original.Segment == 0));
  if (rom_case) {
    assert(page_requests == 16 && !memcmp(rom_seen, rom_memory, ROM_SIZE));
    assert(rom_writable == (rom_case->installs ? !rom_case->protects : rom_case->writable));
  }
  if (gop && (!rom_case || rom_case->installs)) {
    // The image says nothing about the display. Its mode list is empty.
    VBE_INFO_BASE *info = (VBE_INFO_BASE *)image;
    VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
    assert(ivt[0x10].Segment == segment && ivt[0x10].Offset == 0x214);
    // The firmware's 12h in the BIOS data area would pass for a mode switch.
    assert(video_mode == 0xff);
    assert(!memcmp(image, "VESA", 4) && info->ModeListAddress >> 16 == segment);
    assert(!memcmp(image + (UINT16)info->ModeListAddress, "\xff\xff", 2) && !info->VideoMem64K);
    assert(!mode->Width && !mode->Height && !mode->BytesPerScanLine && !mode->LfbAddress);
    assert(!memcmp(image + 0x214, INT10H_HANDLER + 0x214, sizeof(INT10H_HANDLER) - 0x214 - EDID_BLOCK_SIZE));
    // The record does: the linear mode, or none without a VGA compatible
    // card. The handler finds it through its pointer. The BIOS data area
    // holds it only for the video ROM area, whose own record stays empty.
    assert(!memcmp(image + 0x210, rom_case ? "\xf0\x00\x40\x00" : "\x00\x02\x00\x9d", 4));
    assert(!memcmp(record, gop_base < HIGH ? MODE_1024 : NO_MODE, RECORD_SIZE));
    assert(rom_case ? !memcmp(image + 0x200, (UINT8[RECORD_SIZE]){0}, RECORD_SIZE) : bda_as_found());

    // The loader selects another mode and calls ExitBootServices. The
    // notification has no boot services and reaches nothing but the record,
    // although the video ROM area is protected again.
    static UINT8 memory[ROM_SIZE], installed[sizeof(handler)];
    unsigned calls[2][2];
    BOOLEAN writable = rom_writable;
    EFI_BOOT_SERVICES *services = gBS;
    UINT8 before[sizeof(low)];
    memcpy(memory, rom_memory, ROM_SIZE);
    memcpy(installed, handler, sizeof(handler));
    memcpy(calls, region_calls, sizeof(calls));
    memcpy(before, &low, sizeof(low));
    set_display(800, 600, 832, exit_base);
    assert(at_exit);
    gBS = NULL;
    at_exit(NULL, exit_context);
    gBS = services;
    // A mode that was not offered stays away. One that moved up is withdrawn.
    assert(!memcmp(record, gop_base < HIGH && exit_base < HIGH ? MODE_800 : NO_MODE, RECORD_SIZE));
    memcpy(rom_case ? before + 0x4f0 : installed + 0x200, record, RECORD_SIZE);
    assert(!memcmp(before, &low, sizeof(low)) && (rom_case || bda_as_found()));
    assert(!memcmp(memory, rom_memory, ROM_SIZE) && !memcmp(rom_seen, rom_memory, ROM_SIZE));
    assert(!memcmp(installed, handler, sizeof(handler)));
    assert(!memcmp(calls, region_calls, sizeof(calls)) && writable == rom_writable);
  } else {
    assert(memcmp(&ivt[0x10], &original, sizeof(original)) == 0 && video_mode == 0x12);
    // Without a handler nothing describes a display, now or at the handoff.
    assert(!at_exit && bda_as_found());
  }
  launched = TRUE;
  return EFI_ABORTED;
}

static EFI_STATUS EFIAPI no_file(EFI_FILE_PROTOCOL *dir, EFI_FILE_HANDLE *file, CHAR16 *name,
                                 UINT64 mode, UINT64 attr) {
  return EFI_NOT_FOUND;
}
static EFI_STATUS EFIAPI close_volume(EFI_FILE_HANDLE handle) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI open_volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs, EFI_FILE_HANDLE *root) {
  static EFI_FILE_PROTOCOL volume = { .Open = no_file, .Close = close_volume };
  *root = &volume;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI protocol(EFI_HANDLE h, EFI_GUID *guid, VOID **out) {
  static EFI_GRAPHICS_OUTPUT_PROTOCOL output = { .Mode = &gop_mode };
  static EFI_LOADED_IMAGE_PROTOCOL image;
  static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs = { .OpenVolume = open_volume };
  if (gop && guid == &gEfiGraphicsOutputProtocolGuid) *out = &output;
  else if (guid == &gEfiLoadedImageProtocolGuid) *out = &image;
  else if (guid == &gEfiSimpleFileSystemProtocolGuid) *out = &fs;
  else return EFI_UNSUPPORTED;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, EFI_INPUT_KEY *key) {
  return EFI_NOT_READY;
}

static void check(BOOLEAN deny, UINT16 segment) {
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL input = { .ReadKeyStroke = read_key };
  EFI_SYSTEM_TABLE system = { .ConIn = &input, .ConsoleOutHandle = &input };
  EFI_BOOT_SERVICES services = { .AllocatePages = allocate, .FreePages = release,
                                 .HandleProtocol = protocol, .LocateHandleBuffer = locate,
                                 .CreateEvent = create_event, .CloseEvent = close_event,
                                 .LocateProtocol = locate_protocol };
  gBS = &services;
  gST = &system;
  rejected = deny;
  requested = probed = launched = FALSE;
  page_requests = error_count = 0;
  original = ivt[0x10] = (IVT_ENTRY){ .Segment = segment };
  video_mode = 0x12;
  for (UINTN i = 0; i < RECORD_SIZE; i++) bda_record[i] = found_byte(i);
  memset(handler, 0xa5, sizeof(handler)); // No record of an earlier case.
  set_display(1024, 768, 1024, gop_base);
  assert(UefiMain(&system, &system) == EFI_ABORTED);
  assert(launched && !owned && !handler_page && memcmp(&ivt[0x10], &original, sizeof(original)) == 0);
  // Restored with the vector, or never changed.
  assert(video_mode == 0x12 && bda_as_found());
  assert(!at_exit); // The event does not outlive a failed launch.
}

// The firmware's own content of the video ROM area. No byte is 0.
static UINT8 rom_byte(UINTN i) { return (UINT8)(i % 251 + 1); }

static const ROM_CASE rom_cases[] = {
  { "LegacyRegion unlocks and locks", WORKS, ABSENT, FALSE, TRUE, TRUE, TRUE, { { 2, 2 } } },
  { "only LegacyRegion2 is present", ABSENT, WORKS, FALSE, TRUE, TRUE, TRUE, { { 0 }, { 2, 2 } } },
  { "LegacyRegion2 where LegacyRegion has no effect", INERT, WORKS, FALSE, TRUE, TRUE, TRUE, { { 2, 2 }, { 2, 2 } } },
  { "found writable, with a protocol", WORKS, ABSENT, TRUE, TRUE, TRUE, TRUE, { { 1, 1 } } },
  // Ordinary RAM: nothing can protect the handler, which is not an error.
  { "found writable, no protocol", ABSENT, ABSENT, TRUE, TRUE, FALSE, TRUE },
  // Every write stays in the cache and must not pass for an installed handler.
  { "protected, no protocol", ABSENT, ABSENT, FALSE, FALSE, FALSE, TRUE },
  { "protected, protocols have no effect", INERT, INERT, FALSE, FALSE, FALSE, TRUE, { { 1 }, { 1 } } },
  // The handler has to stay, but not unnoticed.
  { "cannot be unlocked a second time", UNLOCKS_ONCE, ABSENT, FALSE, TRUE, TRUE, FALSE, { { 2, 1 } } },
};

// No page of the handler's window is free, so the video ROM area is tried.
// The launch fails in each case and the area must be as it was found.
static void check_rom(const ROM_CASE *c) {
  rom_case = c;
  for (UINTN i = 0; i < ROM_SIZE; i++) rom_memory[i] = rom_seen[i] = rom_byte(i);
  rom_writable = c->writable;
  memset(region_calls, 0, sizeof(region_calls));
  check(FALSE, 0);
  if (memcmp(region_calls, c->calls, sizeof(region_calls))) {
    printf("%s: unexpected legacy region calls\n", c->name);
    abort();
  }
  assert(said("writable video ROM") == !c->installs);
  assert(said("Cannot restore") == !c->restores && !said("write-protect"));
  assert(error_count == (!c->installs || !c->restores));
  assert(!memcmp(rom_seen, rom_memory, ROM_SIZE));
  assert(rom_writable == (c->restores ? c->writable : FALSE));
  // Without the restore the handler is still there. Nothing behind it changes.
  assert(c->restores || !memcmp(rom_memory, "VESA", 4));
  for (UINTN i = c->restores ? 0 : sizeof(INT10H_HANDLER); i < ROM_SIZE; i++) {
    if (rom_memory[i] != rom_byte(i)) {
      printf("%s: byte %x of the video ROM area is %02x\n", c->name, (unsigned)i, rom_memory[i]);
      abort();
    }
  }
  rom_case = NULL;
}

int main(void) {
  check(FALSE, 0);      // VBE failed. Keep the page until Launch returns.
  check(FALSE, 0x9000); // Keep the existing handler and release only our page.
  check(TRUE, 0);       // An empty vector does not imply ownership.
  check(TRUE, 0x9000);  // Preserve the firmware-owned page and its handler.
  // A framebuffer above 4 GiB without a VGA compatible card. The setting
  // skips the prompt and Windows starts with a handler that has no modes.
  gop = TRUE;
  mFramebufferAbove4g = FramebufferContinue;
  // Then a linear mode that the loader changes, and one that it moves
  // above 4 GiB. Each in the reserved page and in the video ROM area.
  static const UINT64 bases[][2] = { { HIGH, 0x90000000 }, { 0x80000000, 0x90000000 }, { 0x80000000, HIGH } };
  for (unsigned d = 0; d < ARRAY_SIZE(bases); d++) {
    gop_base = bases[d][0];
    exit_base = bases[d][1];
    check(FALSE, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(rom_cases); i++) check_rom(&rom_cases[i]);
  }
  puts("Passed page-zero ownership, INT 10h preservation at handoff, the video ROM fallback and the display record.");
  return 0;
}

// Host replacements for the EDK libraries.
VOID *EFIAPI AllocatePool(UINTN n) { return malloc(n); }
VOID *EFIAPI AllocateZeroPool(UINTN n) { return calloc(1, n); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI CopyMem(VOID *d, CONST VOID *s, UINTN n) { return memcpy(d, s, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
VOID *EFIAPI ZeroMem(VOID *d, UINTN n) { return memset(d, 0, n); }
CHAR16 *EFIAPI ConvertDevicePathToText(CONST EFI_DEVICE_PATH_PROTOCOL *p, BOOLEAN a, BOOLEAN b) {
  return CopyMem(AllocatePool(sizeof(self)), self, sizeof(self));
}
CHAR16 *EFIAPI PathCleanUpDirectories(CHAR16 *p) { return p; }
VOID *EFIAPI OpenIniFile(UINT8 *b, UINTN n) { abort(); }
VOID EFIAPI CloseIniFile(VOID *p) { abort(); }
EFI_STATUS EFIAPI GetDecimalUintnFromDataFile(VOID *p, CHAR8 *s, CHAR8 *k, UINTN *n) { abort(); }
EFI_STATUS EFIAPI GetStringFromDataFile(VOID *p, CHAR8 *s, CHAR8 *k, CHAR8 **v) { abort(); }
INTN EFIAPI AsciiStrCmp(CONST CHAR8 *a, CONST CHAR8 *b) { return strcmp(a, b); }
// Only errors are formatted. Their format strings are kept for said().
UINTN EFIAPI UnicodeVSPrint(CHAR16 *b, UINTN n, CONST CHAR16 *s, VA_LIST args) {
  assert(error_count < ARRAY_SIZE(errors));
  errors[error_count++] = s;
  *b = 0;
  return 0;
}
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { abort(); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) {
  UINTN n = 0;
  while (p[n]) n++;
  return n;
}
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) { abort(); }
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
UINTN EFIAPI AsciiSPrint(CHAR8 *b, UINTN n, CONST CHAR8 *s, ...) { abort(); }
