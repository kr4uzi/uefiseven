// Exercise UefiMain on the host up to the start of the boot manager and back:
// firmware that keeps page zero, the no-display path, the handler's fallback
// location in the video ROM area, the record that follows the display until
// boot services end, and what is undone after each failure.
#include <assert.h>
#include <sanitizer/asan_interface.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"
#include "BootConfiguration.h"
#include "Filesystem.h"
#include "Util.h"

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
// What firmware that keeps page zero says about it. In the last two cases
// every access to the page is fatal.
typedef enum { NO_PROTOCOL, READABLE, PROTECTED, UNMAPPED } PAGE_ZERO;
static PAGE_ZERO page_zero;
// UefiSeven.ini, unless there is no such file, and what it amounts to: a
// mistake to warn about, page_zero_refused=continue, replace_existing_handler=1
// and boot_configuration_change=allow.
typedef struct { const CHAR8 *text; BOOLEAN mistake, skips, force, allows; } INI;
static const INI no_ini, *ini = &no_ini;
// How often the user is asked what to do, and whether page zero is a reason.
static unsigned asked;
static BOOLEAN asked_page_zero;
// Start of the prompt about the display, unless the ini file answers it in
// advance.
static const char *asks_display;
// The key that answers the prompts. S powers the computer off. One prompt has
// its own answer.
static CHAR16 answer = 'c', change_answer = 'c';
// What the memory map says about page zero, if anything. Windows needs a
// change of its boot configuration only if the page is listed as free.
typedef enum { FREE, IN_USE, NOT_LISTED, NO_SIZE, NO_MAP } MEMORY_MAP;
static MEMORY_MAP memory_map;
// The boot configuration: what becomes of each step, whether it lacks the
// setting, and whether there is a backup of an earlier change.
// test_boot_configuration.c has the steps themselves.
typedef struct {
  const char *name;
  BOOLEAN lacks, old_backup;
  EFI_STATUS recover, read, backup, write, restore;
  const char *explains;
} BCD_CASE;
static const BCD_CASE good_bcd, *bcd = &good_bcd;
static unsigned bcd_recovers, bcd_reads, bcd_backups, bcd_writes, bcd_restores, bcd_frees;
static EFI_LOADED_IMAGE_PROTOCOL loader;
// What the console shows, without the carriage returns.
static char errors[8][DEBUG_MESSAGE_LENGTH];
static unsigned error_count;
static BOOLEAN at_change_prompt(void) {
  return error_count && !strncmp(errors[error_count - 1], "Windows 7 needs a change", 24);
}
static jmp_buf powered_off;
static CHAR16 *own_path;
// UefiSeven cannot find the volume that it was started from.
static BOOLEAN lost;
// Key presses that the prompts have waited for, three each.
static unsigned waits;
// F8 is pressed while UefiSeven starts. Then it waits for Enter, the second key.
static BOOLEAN f8;
static unsigned all_waits(void) { return asked * 3 + f8 * 2; }
static BOOLEAN keys_dropped;
// The firmware's watchdog in seconds, and how often UefiSeven has armed it.
static UINTN watchdog;
static unsigned rearmed;
// UefiSeven.log.
static char log_text[8192];
// What becomes of the boot manager. It can leave its own INT 10h handler.
static EFI_STATUS load_status, start_status = EFI_ABORTED;
static BOOLEAN child_hooks;
static const IVT_ENTRY child_vector = { .Segment = 0x1234, .Offset = 0x10 };
static unsigned unloads;
// One step that fails after the place for the handler has been chosen.
typedef enum { NONE_FAILS, SURFACE, COPY, EVENT, VECTOR } FAILURE;
static const char *const failure_errors[] = {
  "", "Cannot build VBE image", "image readback failed", "Cannot track", "IVT readback failed"
};
static FAILURE failure;
static BOOLEAN failed;
static BOOLEAN fails(FAILURE step) {
  return step == failure && !failed && (failed = TRUE);
}
// The display, if any: where its framebuffer is when UefiSeven starts and
// where the loader has moved it by the time boot services end.
#define HIGH 0x100000000ULL
static BOOLEAN gop;
static UINT64 gop_base = HIGH, exit_base = 0x90000000;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION gop_info;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE gop_mode;
// The mode that firmware has selected. VBE can describe mode 1, but not 0.
// The loader uses mode 2. Setting the mode clears the screen.
static UINT32 found_mode;
static unsigned mode_changes, visible_errors;
static BOOLEAN mode_stuck;
// A VGA card that holds the framebuffer, one scenario per row of route_cases.
// Without one there is no card.
typedef enum { ENABLES, REFUSES, BRIDGE_FAILS, IGNORES, UNREADABLE, STAYS } ROUTE;
typedef struct {
  const char *name;
  UINT64 found, supported; // EFI_PCI_IO_ATTRIBUTE values
  UINT64 missing;          // what UefiSeven has to enable
  BOOLEAN reached;         // the handler may use the VGA registers
  ROUTE route;
  BOOLEAN io_off;          // in the command register
  BOOLEAN second;          // another card decodes I/O
} ROUTE_CASE;
static const ROUTE_CASE *route_case;
static UINT64 card_attributes;
static unsigned enables, disables;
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
  FAILURE failure;
} ROM_CASE;
static const ROM_CASE *rom_case;
static unsigned page_requests, region_calls[2][2];
// Make every access to a page zero that is not readable fatal, except for
// those by the test itself.
static void guard(BOOLEAN on) {
  if (!rejected || page_zero < PROTECTED) return;
  if (on) ASAN_POISON_MEMORY_REGION(&low, sizeof(low));
  else ASAN_UNPOISON_MEMORY_REGION(&low, sizeof(low));
}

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
static INTN compare(const VOID *a, const VOID *b, UINTN n);
#define CompareMem compare
#include "UefiSeven.c"
#undef IVT_ADDRESS
#undef CopyMem
#undef CompareMem
// A write that does not reach memory shows when it is read back.
static INTN compare(const VOID *a, const VOID *b, UINTN n) {
  if ((a == &ivt[0x10] && fails(VECTOR)) || (n == sizeof(INT10H_HANDLER) && fails(COPY))) return 1;
  return CompareMem(host((VOID *)a), host((VOID *)b), n);
}

EFI_GUID gEfiFileInfoGuid, gEfiLoadedImageProtocolGuid, gEfiSimpleFileSystemProtocolGuid;
EFI_GUID gEfiLegacyRegionProtocolGuid, gEfiLegacyRegion2ProtocolGuid;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiConsoleControlProtocolGuid, gEfiPciIoProtocolGuid, gEfiMemoryAttributeProtocolGuid;
EFI_GUID gBcdWindowsBootmgrGuid = { .Data1 = 0x9dea862c };
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;
EFI_HANDLE gImageHandle;
static UINT8 device, child, cards[2];

static EFI_STATUS EFIAPI allocate(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type,
                                  UINTN pages, EFI_PHYSICAL_ADDRESS *address) {
  // Windows needs both pages after ExitBootServices.
  assert(type == EfiReservedMemoryType);
  if (*address) {
    // Only 0x9d000 of the handler's window is free, or no page at all.
    assert(gop && owned && !handler_page && how == AllocateAddress && pages == 1);
    assert(*address >= 0x90000 && *address <= 0x9f000);
    page_requests++;
    if (fails(SURFACE)) gop_mode.SizeOfInfo = 0;
    if (rom_case || *address != 0x9d000) return EFI_NOT_FOUND;
    handler_page = TRUE;
    return EFI_SUCCESS;
  }
  assert(!requested && how == AllocateAddress && pages == 1);
  requested = TRUE;
  if (rejected) return EFI_NOT_FOUND;
  owned = TRUE;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI release(EFI_PHYSICAL_ADDRESS address, UINTN pages) {
  if (address == 0x9d000) {
    // Nothing points into the page any more.
    assert(gop && handler_page && (launched || failure) && owned && pages == 1);
    assert(!at_exit && !memcmp(&ivt[0x10], &original, sizeof(original)));
    handler_page = FALSE;
    return EFI_SUCCESS;
  }
  assert((launched || lost) && owned && address == 0 && pages == 1);
  owned = FALSE;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE how, EFI_GUID *guid, VOID *key,
                                UINTN *count, EFI_HANDLE **handles) {
  assert(owned && !launched && how == ByProtocol);
  if (guid == &gEfiPciIoProtocolGuid) {
    assert(gop);
    if (!route_case) return EFI_NOT_FOUND;
    *count = 1 + route_case->second;
    *handles = AllocatePool(2 * sizeof(EFI_HANDLE));
    (*handles)[0] = &cards[0];
    (*handles)[1] = &cards[1];
    return EFI_SUCCESS;
  }
  assert(guid == &gEfiGraphicsOutputProtocolGuid);
  probed = TRUE;
  return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI pci_read(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_WIDTH width,
                                  UINT32 offset, UINTN n, VOID *out) {
  PCI_TYPE00 card = { .Hdr = { .ClassCode = {0, 0, 3}, .Command = route_case->io_off ? 2 : 3 } };
  assert(!offset && n * 4 == sizeof(card));
  memcpy(out, &card, sizeof(card));
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI pci_attributes(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION op,
                                        UINT64 mask, UINT64 *result) {
  ROUTE route = route_case->route;
  switch (op) {
    case EfiPciIoAttributeOperationGet:
      *result = card_attributes;
      return enables && route == UNREADABLE ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    case EfiPciIoAttributeOperationSupported:
      *result = route_case->supported;
      return EFI_SUCCESS;
    case EfiPciIoAttributeOperationEnable:
      // Nobody has to be asked any more, and nothing leads to the handler yet.
      assert(!launched && !at_exit && (mVideoFlags & VBE_RECORD_VGA) && mask == route_case->missing);
      enables++;
      if (route == REFUSES) return EFI_UNSUPPORTED;
      if (route != IGNORES) card_attributes |= mask;
      return route == BRIDGE_FAILS ? EFI_UNSUPPORTED : EFI_SUCCESS;
    case EfiPciIoAttributeOperationDisable:
      // Nothing else is taken away, and the handler cannot be called.
      assert(mask == route_case->missing && !at_exit && !memcmp(&ivt[0x10], &original, sizeof(original)));
      disables++;
      if (route == STAYS) return EFI_UNSUPPORTED;
      card_attributes &= ~mask;
      return EFI_SUCCESS;
    default:
      abort();
  }
}
static EFI_STATUS EFIAPI pci_bar(EFI_PCI_IO_PROTOCOL *io, UINT8 index, UINT64 *supports, VOID **out);
static EFI_PCI_IO_PROTOCOL pci[2] = {
  { .Pci.Read = pci_read, .Attributes = pci_attributes, .GetBarAttributes = pci_bar },
  { .Pci.Read = pci_read, .GetBarAttributes = pci_bar }
};
static EFI_STATUS EFIAPI pci_bar(EFI_PCI_IO_PROTOCOL *io, UINT8 index, UINT64 *supports, VOID **out) {
  const EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR bar = {
    .Desc = ACPI_ADDRESS_SPACE_DESCRIPTOR, .Len = sizeof(bar) - 3, .ResType = ACPI_ADDRESS_SPACE_TYPE_MEM,
    .AddrRangeMin = gop_base, .AddrLen = 0x1000000
  };
  if (io != &pci[0] || index) return EFI_UNSUPPORTED;
  *out = CopyMem(AllocatePool(sizeof(bar)), &bar, sizeof(bar));
  return EFI_SUCCESS;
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
static EFI_STATUS EFIAPI get_attributes(EFI_MEMORY_ATTRIBUTE_PROTOCOL *p, EFI_PHYSICAL_ADDRESS base,
                                        UINT64 length, UINT64 *attributes) {
  assert(base == (UINTN)ivt && length == EFI_PAGE_SIZE);
  if (page_zero == UNMAPPED) return EFI_UNSUPPORTED;
  *attributes = EFI_MEMORY_XP | (page_zero == PROTECTED ? EFI_MEMORY_RP : 0);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI locate_protocol(EFI_GUID *guid, VOID *registration, VOID **out) {
  static EFI_LEGACY_REGION_PROTOCOL v1 = { .UnLock = unlock1, .Lock = lock1 };
  static EFI_LEGACY_REGION2_PROTOCOL v2 = { .UnLock = unlock2, .Lock = lock2 };
  static EFI_MEMORY_ATTRIBUTE_PROTOCOL memory = { .GetMemoryAttributes = get_attributes };
  if (guid == &gEfiConsoleControlProtocolGuid) return EFI_NOT_FOUND;
  if (guid == &gEfiMemoryAttributeProtocolGuid) {
    assert(rejected && !launched);
    if (page_zero == NO_PROTOCOL) return EFI_NOT_FOUND;
    *out = &memory;
    return EFI_SUCCESS;
  }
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
    if (strstr(errors[i], words)) return TRUE;
  }
  return FALSE;
}
// The firmware has left its own colors. What it has printed or drawn is still
// on the screen.
static UINTN color;
static EFI_STATUS EFIAPI set_attribute(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, UINTN value) {
  color = value;
  return EFI_SUCCESS;
}
// A prompt is alone on a black screen. Any other message starts with the name
// of its function.
static BOOLEAN cleared, named, prompting;
static EFI_STATUS EFIAPI clear_screen(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out) {
  assert((color & 0x70) == EFI_BACKGROUND_BLACK);
  cleared = TRUE;
  visible_errors = 0;
  return EFI_SUCCESS;
}
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) {
  named = TRUE;
  return 0;
}
// Only errors and prompts get here. A prompt fits on the screen. Without a
// carriage return the next line would not start at the first column.
static EFI_STATUS EFIAPI output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, CHAR16 *text) {
  unsigned column = 0, lines = 0;
  assert(error_count < ARRAY_SIZE(errors) && color == EFI_YELLOW);
  assert(cleared != named);
  prompting = cleared;
  cleared = named = FALSE;
  char *copy = errors[error_count++];
  for (; *text; text++) {
    if (*text == '\r') {
      assert(*++text == '\n' && (column < 80 || !prompting));
      column = 0;
      lines++;
    } else {
      assert(*text >= ' ' && *text <= '~');
      column++;
    }
    *copy++ = (char)*text;
  }
  *copy = 0;
  assert(!column && lines < 25);
  visible_errors++;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI create_event(UINT32 type, EFI_TPL tpl, EFI_EVENT_NOTIFY notify,
                                      VOID *context, EFI_EVENT *event) {
  // The notification is given the record that the handler reads.
  assert(gop && !at_exit && type == EVT_SIGNAL_EXIT_BOOT_SERVICES && tpl == TPL_NOTIFY);
  assert(context == (rom_case ? (VOID *)bda_record : (VOID *)0x9d200));
  if (fails(EVENT)) return EFI_OUT_OF_RESOURCES;
  at_exit = notify;
  exit_context = context;
  *event = &at_exit;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI close_event(EFI_EVENT event) {
  assert(event == &at_exit && at_exit && (launched || failure));
  at_exit = NULL;
  return EFI_SUCCESS;
}

static void set_display(UINT32 width, UINT32 height, UINT32 pitch, UINT64 base) {
  gop_info = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = width, .VerticalResolution = height, .PixelsPerScanLine = pitch
  };
  gop_mode = (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE){
    .Info = &gop_info, .MaxMode = 2, .SizeOfInfo = sizeof(gop_info),
    .FrameBufferBase = base, .FrameBufferSize = pitch * height * 4
  };
}
static void firmware_mode(UINT32 mode) {
  set_display(1024, 768, 1024, gop_base);
  gop_mode.Mode = mode;
  if (!mode) gop_info.PixelFormat = PixelBltOnly;
}
static EFI_STATUS EFIAPI query_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *output, UINT32 mode, UINTN *size,
                                    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info) {
  assert(mode < 2);
  *size = sizeof(gop_info);
  *info = CopyMem(AllocatePool(*size), &gop_info, *size);
  (*info)->PixelFormat = mode ? PixelRedGreenBlueReserved8BitPerColor : PixelBltOnly;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI set_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *output, UINT32 mode) {
  // The way back comes last. Nothing describes the display by then.
  assert(mode < 2 && !handler_page && !at_exit);
  // Looking for a lower framebuffer also sets the active mode again.
  mode_changes += mode != gop_mode.Mode;
  if (mode == found_mode && mode_stuck) return EFI_DEVICE_ERROR;
  firmware_mode(mode);
  visible_errors = 0;
  return EFI_SUCCESS;
}

// Records as Int10hHandler.asm reads them: width, height, bytes per scan
// line, framebuffer, 64 KiB units, flags, two unused bytes and the check.
static const UINT8 NO_MODE[RECORD_SIZE] = { [15] = 0x5a };
static const UINT8 MODE_1024[RECORD_SIZE] = { 0x00, 0x04, 0x00, 0x03, 0x00, 0x10, 0, 0, 0, 0x80, 48, 0, 1, 0, 0, 0x92 };
static const UINT8 MODE_800[RECORD_SIZE] = { 0x20, 0x03, 0x58, 0x02, 0x00, 0x0d, 0, 0, 0, 0x90, 31, 0, 1, 0, 0, 0x20 };

static BOOLEAN is_record(const UINT8 *found, const UINT8 *mode, BOOLEAN vga) {
  UINT8 expected[RECORD_SIZE];
  memcpy(expected, mode, RECORD_SIZE);
  if (vga) {
    expected[12] |= 4;
    expected[15] -= 4;
  }
  return !memcmp(found, expected, RECORD_SIZE);
}

// What the firmware left at 0040:00F0.
static UINT8 found_byte(UINTN i) { return (UINT8)(0x31 + i); }
static BOOLEAN bda_as_found(void) {
  for (UINTN i = 0; i < RECORD_SIZE; i++) {
    if (bda_record[i] != found_byte(i)) return FALSE;
  }
  return TRUE;
}

EFI_DEVICE_PATH_PROTOCOL *EFIAPI FileDevicePath(EFI_HANDLE handle, CONST CHAR16 *path) {
  const CHAR16 expected[] = L"\\EFI\\Boot\\bootx64.original.efi";
  assert(handle == &device && memcmp(path, expected, sizeof(expected)) == 0);
  return AllocateZeroPool(sizeof(EFI_DEVICE_PATH_PROTOCOL));
}
static EFI_STATUS EFIAPI load_image(BOOLEAN policy, EFI_HANDLE parent, EFI_DEVICE_PATH_PROTOCOL *path,
                                    VOID *source, UINTN size, EFI_HANDLE *image) {
  assert(policy && parent == gImageHandle && path && !source && !launched);
  launched = EFI_ERROR(load_status);
  if (!launched || load_status == EFI_SECURITY_VIOLATION) *image = &child;
  return load_status;
}
static EFI_STATUS EFIAPI unload_image(EFI_HANDLE image) {
  assert(launched && image == &child);
  unloads++;
  return EFI_INVALID_PARAMETER; // As for an image that has run and returned.
}

// The boot configuration is a matter of firmware that keeps page zero. Nothing
// is written to it that the user has not allowed.
static BOOLEAN handlerless;
EFI_STATUS RecoverBootConfiguration(EFI_FILE_HANDLE volume) {
  assert(volume && handlerless && memory_map != IN_USE && memory_map != NOT_LISTED && !launched);
  assert(!bcd_recovers++ && !bcd_reads);
  return bcd->recover;
}
EFI_STATUS ReadBootConfiguration(EFI_FILE_HANDLE volume, BOOT_CONFIGURATION *c) {
  assert(volume && bcd_recovers == 1 && !bcd->recover && !launched);
  assert(!bcd_reads++);
  *c = (BOOT_CONFIGURATION){ .Changes.Count = bcd->lacks ? 5 : 0 };
  return bcd->read;
}
BOOLEAN HasBootConfigurationBackup(EFI_FILE_HANDLE volume) {
  assert(volume && bcd_reads == 1);
  return bcd->old_backup;
}
EFI_STATUS BackUpBootConfiguration(EFI_FILE_HANDLE volume, CONST BOOT_CONFIGURATION *c) {
  assert(volume && c->Changes.Count && bcd_reads == 1 && !bcd_frees && !launched);
  assert(ini->allows || (at_change_prompt() && change_answer == 'e'));
  assert(!bcd_backups++);
  return bcd->backup;
}
EFI_STATUS WriteBootConfiguration(EFI_FILE_HANDLE volume, CONST BOOT_CONFIGURATION *c) {
  assert(volume && c->Changes.Count && bcd_backups == 1 && !bcd->backup && !bcd_frees && !launched);
  assert(!bcd_writes++);
  return bcd->write;
}
// Not a word about the failure before it is known what is left of the file.
static unsigned errors_before_write(void);
EFI_STATUS RestoreBootConfiguration(EFI_FILE_HANDLE volume, CONST BOOT_CONFIGURATION *c) {
  assert(volume && c->Changes.Count && bcd_writes == 1 && bcd->write && !bcd_frees && !launched);
  assert(!bcd_restores++ && error_count == errors_before_write());
  return bcd->restore;
}
VOID FreeBootConfiguration(BOOT_CONFIGURATION *c) { assert(bcd_reads == 1 && !bcd_frees++); }

static EFI_STATUS EFIAPI get_memory_map(UINTN *size, EFI_MEMORY_DESCRIPTOR *map, UINTN *key, UINTN *each, UINT32 *version) {
  // Descriptors can be longer than the structure.
  enum { EACH = sizeof(EFI_MEMORY_DESCRIPTOR) + 8, COUNT = 3 };
  assert(handlerless && !launched);
  if (memory_map == NO_SIZE) return EFI_INVALID_PARAMETER;
  *each = EACH;
  if (*size < EACH * COUNT) {
    *size = EACH * COUNT;
    return EFI_BUFFER_TOO_SMALL;
  }
  if (memory_map == NO_MAP) return EFI_DEVICE_ERROR;
  const struct { UINT64 start, pages; UINT32 type; } ranges[COUNT] = {
    { 0x1000, 0x9f, EfiConventionalMemory }, { ivt_base(), 1, EfiConventionalMemory }, { 0x100000, 0x100, EfiLoaderData }
  };
  memset(map, 0xa5, *size);
  *size = 0;
  for (unsigned i = 0; i < COUNT; i++) {
    if (i == 1 && memory_map == NOT_LISTED) continue;
    EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)map + *size);
    *d = (EFI_MEMORY_DESCRIPTOR){
      .PhysicalStart = ranges[i].start, .NumberOfPages = ranges[i].pages,
      .Type = i == 1 && memory_map == IN_USE ? EfiBootServicesData : ranges[i].type
    };
    *size += EACH;
  }
  return EFI_SUCCESS;
}

// The state of the machine that the boot manager finds.
static EFI_STATUS EFIAPI start_image(EFI_HANDLE started, UINTN *size, CHAR16 **data) {
  assert(started == &child && !unloads);
  guard(FALSE);
  // In the ROM cases the handler must be in memory, not only in the cache.
  UINT8 *image = rom_case ? rom_memory : handler;
  UINT8 *record = rom_case ? bda_record : page_record;
  UINT16 segment = rom_case ? ROM_BASE >> 4 : 0x9d00;
  assert(requested && !launched && owned == !rejected);
  // Only without page zero does it get load options. It writes to them.
  static const CHAR16 options[] = L"AVOIDLOWMEMORY=4096 BCDOBJECT={9dea862c-5cdd-4e70-acc1-f32b344d4795}";
  assert(loader.LoadOptionsSize == (handlerless ? sizeof(options) : 0));
  if (handlerless) {
    CHAR16 *given = loader.LoadOptions;
    assert(!memcmp(given, options, sizeof(options)));
    for (unsigned i = 0; given[i]; i++) given[i] = CharToUpper(given[i]);
    for (unsigned i = 0; given[i]; i++) given[i] = options[i];
  } else {
    assert(!loader.LoadOptions);
  }
  // After a failure the page is free again before the boot manager starts.
  assert(handler_page == (gop && owned && !rom_case && !failure));
  assert(probed == (owned && (original.Segment == 0 || ini->force)));
  // The user wants to start Windows, or was not asked. The firmware's
  // watchdog is running again, or still.
  assert(waits == all_waits() && watchdog == 300 && rearmed == waits);
  assert(failed == (failure != NONE_FAILS) && (!failure || said(failure_errors[failure])));
  // The boot manager finds the mode that the handler describes, or the
  // firmware's own.
  BOOLEAN installed_handler = gop && owned && !failure && (!rom_case || rom_case->installs);
  assert(!gop || gop_mode.Mode == (installed_handler ? 1 : found_mode));
  // The card answers at the VGA ports if the handler may use them. Otherwise
  // it is as the firmware had left it.
  BOOLEAN vga = route_case && route_case->reached;
  if (route_case) {
    assert(card_attributes == (route_case->found | (vga && installed_handler ? route_case->missing : 0)));
    assert(enables == (route_case->missing && failure != SURFACE));
  }
  if (rom_case) {
    assert(page_requests == 16 && !memcmp(rom_seen, rom_memory, ROM_SIZE));
    assert(rom_writable == (rom_case->installs ? !rom_case->protects : rom_case->writable));
  }
  if (installed_handler) {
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
    // The record does: the linear mode, if any, and whether the VGA registers
    // can be used. The handler finds it through its pointer. The BIOS data area
    // holds it only for the video ROM area, whose own record stays empty.
    assert(!memcmp(image + 0x210, rom_case ? "\xf0\x00\x40\x00" : "\x00\x02\x00\x9d", 4));
    assert(is_record(record, gop_base < HIGH ? MODE_1024 : NO_MODE, vga));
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
    gop_mode.Mode = 2;
    gop_mode.MaxMode = 3;
    assert(at_exit);
    gBS = NULL;
    at_exit(NULL, exit_context);
    gBS = services;
    // A mode that was not offered stays away. One that moved up is withdrawn.
    // The card keeps its registers.
    assert(is_record(record, gop_base < HIGH && exit_base < HIGH ? MODE_800 : NO_MODE, vga));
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
  if (child_hooks) ivt[0x10] = child_vector;
  guard(TRUE);
  return start_status;
}

// Files that exist are open until closed.
static int open_files;
static EFI_STATUS EFIAPI close_file(EFI_FILE_HANDLE handle) { open_files--; return EFI_SUCCESS; }
static EFI_FILE_PROTOCOL ini_file, log_file;
static EFI_STATUS EFIAPI file_info(EFI_FILE_PROTOCOL *f, EFI_GUID *guid, UINTN *size, VOID *out) {
  EFI_FILE_INFO info = { .Size = sizeof(info), .FileSize = f == &ini_file ? strlen(ini->text) : 0 };
  BOOLEAN fits = *size >= sizeof(info);
  *size = sizeof(info);
  if (!fits) return EFI_BUFFER_TOO_SMALL;
  memcpy(out, &info, sizeof(info));
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_file(EFI_FILE_PROTOCOL *f, UINTN *size, VOID *out) {
  assert(f == &ini_file && *size == strlen(ini->text));
  memcpy(out, ini->text, *size);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI write_file(EFI_FILE_PROTOCOL *f, UINTN *size, VOID *text) {
  assert(f == &log_file && strlen(log_text) + *size < sizeof(log_text));
  strncat(log_text, text, *size);
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI flush_file(EFI_FILE_PROTOCOL *f) { return EFI_SUCCESS; }
static EFI_FILE_PROTOCOL ini_file = { .GetInfo = file_info, .Read = read_file, .Close = close_file };
static EFI_FILE_PROTOCOL log_file = {
  .GetInfo = file_info, .Write = write_file, .Flush = flush_file, .Close = close_file
};
static EFI_STATUS EFIAPI open_file(EFI_FILE_PROTOCOL *dir, EFI_FILE_HANDLE *file, CHAR16 *name,
                                   UINT64 mode, UINT64 attr) {
  // No other file is looked for.
  BOOLEAN is_ini = !memcmp(name, L"\\EFI\\Boot\\UefiSeven.ini", sizeof(L"\\EFI\\Boot\\UefiSeven.ini"));
  assert(is_ini || !memcmp(name, L"\\EFI\\Boot\\UefiSeven.log", sizeof(L"\\EFI\\Boot\\UefiSeven.log")));
  if (is_ini && !ini->text) return EFI_NOT_FOUND;
  if (!is_ini && !ini->mistake) return EFI_WRITE_PROTECTED;
  open_files++;
  *file = is_ini ? &ini_file : &log_file;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI open_volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs, EFI_FILE_HANDLE *root) {
  static EFI_FILE_PROTOCOL volume = { .Open = open_file, .Close = close_file };
  open_files++;
  *root = &volume;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI protocol(EFI_HANDLE h, EFI_GUID *guid, VOID **out) {
  static EFI_GRAPHICS_OUTPUT_PROTOCOL output = {
    .Mode = &gop_mode, .QueryMode = query_mode, .SetMode = set_mode
  };
  static EFI_LOADED_IMAGE_PROTOCOL image = { .DeviceHandle = &device };
  static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs = { .OpenVolume = open_volume };
  if (gop && guid == &gEfiGraphicsOutputProtocolGuid) *out = &output;
  else if (route_case && guid == &gEfiPciIoProtocolGuid) *out = &pci[(UINT8 *)h - cards];
  else if (guid == &gEfiLoadedImageProtocolGuid) *out = h == &child ? &loader : &image;
  else if (guid == &gEfiSimpleFileSystemProtocolGuid && h == &device && !lost) *out = &fs;
  else return EFI_UNSUPPORTED;
  return EFI_SUCCESS;
}
// Nobody presses another key before a prompt. Then the console wakes up without
// one, the next key is not one of those offered, and the third one is. Only one
// prompt offers E.
static EFI_STATUS EFIAPI read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, EFI_INPUT_KEY *key) {
  if (f8 && !waits) {
    *key = (EFI_INPUT_KEY){ .ScanCode = SCAN_F8 };
    return EFI_SUCCESS;
  }
  if (!waits || waits % 3 == 1) return EFI_NOT_READY;
  BOOLEAN change = at_change_prompt();
  *key = (EFI_INPUT_KEY){
    .UnicodeChar = waits % 3 == 2 ? change || f8 ? CHAR_CARRIAGE_RETURN : 'e' : change ? change_answer : answer
  };
  if (waits % 3 == 0) keys_dropped = FALSE;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI drop_keys(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, BOOLEAN extended) {
  keys_dropped = TRUE;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI set_watchdog(UINTN seconds, UINT64 code, UINTN size, CHAR16 *data) {
  // The firmware reserves the codes up to 0xffff.
  assert(!seconds || (seconds == 300 && code > 0xffff));
  assert(!size && !data);
  rearmed += seconds != 0;
  watchdog = seconds;
  return EFI_SUCCESS;
}
// The watchdog is off during each wait and armed after it, also if the wait
// fails, as the second one does.
static EFI_STATUS EFIAPI wait_key(UINTN n, EFI_EVENT *events, UINTN *index) {
  assert(prompting && visible_errors == 1 && keys_dropped && n == 1);
  assert(!watchdog && rearmed == waits);
  return ++waits % 3 == 2 ? EFI_UNSUPPORTED : EFI_SUCCESS;
}

static VOID EFIAPI reset_system(EFI_RESET_TYPE type, EFI_STATUS status, UINTN size, VOID *data) {
  assert(type == EfiResetShutdown && !status && !size);
  longjmp(powered_off, 1);
}

static EFI_STATUS EFIAPI stall(UINTN microseconds) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI get_variable(CHAR16 *name, EFI_GUID *vendor, UINT32 *attributes, UINTN *size, VOID *data) {
  return EFI_NOT_FOUND;
}

static unsigned errors_before_write(void) {
  return ini->mistake + asked_page_zero + !ini->allows;
}

static void check(BOOLEAN deny, UINT16 segment) {
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL input = { .Reset = drop_keys, .ReadKeyStroke = read_key };
  EFI_RUNTIME_SERVICES runtime = { .ResetSystem = reset_system, .GetVariable = get_variable };
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL console = {
    .OutputString = output, .SetAttribute = set_attribute, .ClearScreen = clear_screen
  };
  EFI_SYSTEM_TABLE system = { .ConIn = &input, .ConsoleOutHandle = &input, .RuntimeServices = &runtime };
  system.ConOut = &console;
  EFI_BOOT_SERVICES services = { .AllocatePages = allocate, .FreePages = release,
                                 .HandleProtocol = protocol, .LocateHandleBuffer = locate,
                                 .CreateEvent = create_event, .CloseEvent = close_event,
                                 .LoadImage = load_image, .StartImage = start_image,
                                 .UnloadImage = unload_image, .WaitForEvent = wait_key,
                                 .LocateProtocol = locate_protocol, .SetWatchdogTimer = set_watchdog,
                                 .Stall = stall, .GetMemoryMap = get_memory_map };
  gBS = &services;
  gST = &system;
  gImageHandle = &system;
  rejected = deny;
  requested = probed = launched = failed = FALSE;
  mLogToFile = FALSE;
  mLogFileHandle = NULL;
  page_requests = error_count = unloads = mode_changes = visible_errors = 0;
  enables = disables = waits = rearmed = 0;
  bcd_recovers = bcd_reads = bcd_backups = bcd_writes = bcd_restores = bcd_frees = 0;
  loader = (EFI_LOADED_IMAGE_PROTOCOL){
    .ImageCodeType = EfiLoaderCode, .ImageBase = &gBcdWindowsBootmgrGuid, .ImageSize = sizeof(EFI_GUID)
  };
  watchdog = 300;
  keys_dropped = FALSE;
  color = EFI_WHITE | EFI_BACKGROUND_BLUE;
  card_attributes = route_case ? route_case->found : 0;
  original = ivt[0x10] = (IVT_ENTRY){ .Segment = segment };
  video_mode = 0x12;
  for (UINTN i = 0; i < RECORD_SIZE; i++) bda_record[i] = found_byte(i);
  memset(handler, 0xa5, sizeof(handler)); // No record of an earlier case.
  firmware_mode(found_mode);
  EFI_STATUS status = EFI_ERROR(load_status) ? load_status : start_status;
  if (lost) status = EFI_UNSUPPORTED;
  // Without a handler there is none to keep and none can be installed.
  BOOLEAN readable = page_zero == NO_PROTOCOL || page_zero == READABLE;
  handlerless = deny && !(readable && segment) && !lost;
  asked_page_zero = handlerless && !ini->skips;
  // Then it is about the boot configuration: whether to change it, and what
  // has gone wrong.
  BOOLEAN looks = handlerless && memory_map != IN_USE && memory_map != NOT_LISTED;
  BOOLEAN reads = looks && !bcd->recover;
  BOOLEAN changes = reads && !bcd->read && bcd->lacks;
  BOOLEAN asks_change = changes && !ini->allows;
  BOOLEAN allowed = changes && (ini->allows || change_answer == 'e');
  BOOLEAN restores = allowed && !bcd->backup && bcd->write;
  BOOLEAN problem = reads && (bcd->read || (allowed && bcd->backup) || (restores && !bcd->restore));
  BOOLEAN broken = (looks && bcd->recover) || (restores && bcd->restore);
  asked = ini->mistake + asked_page_zero + asks_change + problem + broken + (asks_display != NULL);
  // The prompt at which the computer is shut down, if any, counted from 1.
  unsigned last = ini->mistake + asked_page_zero + 1;
  if (!asks_change || change_answer != 's') last = 0;
  if (answer == 's' && asked > asks_change) last = ini->mistake || asked_page_zero ? 1 : asks_change + 1;
  UINT8 found[sizeof(low)];
  memcpy(found, &low, sizeof(low));
  guard(TRUE);
  BOOLEAN off = TRUE;
  if (!setjmp(powered_off)) {
    EFI_STATUS result = UefiMain(&system, &system);
    assert(result == status);
    off = FALSE;
  }
  guard(FALSE);
  assert(off == (last != 0));
  assert(!deny || !memcmp(found, &low, sizeof(low))); // Not our page.
  assert(waits == (off ? last * 3 : all_waits()) && rearmed == waits);
  if (ini->mistake) {
    // What is wrong comes before anything else happens.
    assert(!strncmp(errors[0], "Mistakes in UefiSeven.ini\n\n", 27) && strstr(errors[0], "\n\n  Line "));
    assert(strstr(errors[0], "Please correct the file") && strstr(errors[0], "  S  Shut down\n  C  Continue\n"));
  } else {
    assert(!said("Mistakes"));
  }
  if (off) {
    // Shutting down comes before everything else.
    looks = looks && last > (unsigned)ini->mistake + asked_page_zero;
    reads = reads && looks;
    asked_page_zero = asked_page_zero && last > ini->mistake;
    asks_change = asks_change && reads;
    allowed = allowed && reads;
    problem = problem && reads;
    broken = broken && looks;
    restores = restores && reads;
  }
  // The prompt says what is wrong, what to expect and what can be done.
  assert(said("No video services for Windows 7") == asked_page_zero);
  if (asked_page_zero) {
    assert(said("does not let applications use the first 4 KiB") && said("EDK II stable202508"));
    assert(said("probably without a picture") && said("needs a change for this, you are\nasked about that next"));
    assert(said("  S  Shut down\n") && said("  C  Continue\n"));
    assert(said("set page_zero_refused=continue in UefiSeven.ini"));
  }
  // Nothing is changed without a word. What is changed and where the backup is
  // comes before the question.
  assert(said("Windows 7 needs a change to its boot configuration") == asks_change);
  if (asks_change) {
    assert(said("set \"avoidlowmemory\" to 0x1000") && said("  File    \\EFI\\Microsoft\\Boot\\BCD\n"));
    assert(said("  Backup  \\EFI\\Microsoft\\Boot\\BCD.UefiSeven.bak\n") && said("probably without a picture"));
    assert(said("  S  Shut down\n  E  Edit the file and continue\n  C  Continue without the change. Windows will not start.\n"));
    assert(said("boot_configuration_change=allow in UefiSeven.ini"));
  }
  assert(said("Windows 7 will probably not start\n") == problem);
  if (problem) {
    assert(said(bcd->backup ? "file:\n\n  \\EFI\\Microsoft\\Boot\\BCD.UefiSeven.bak\n" : "file:\n\n  \\EFI\\Microsoft\\Boot\\BCD\n"));
    assert(said(bcd->explains) && said("The boot configuration is as it was before."));
    assert(said("  bcdedit /set {globalsettings} avoidlowmemory 0x1000\n") && said("\n  S  Shut down\n  C  Continue\n"));
  }
  // An old backup is mentioned if the file is not understood, and never used.
  BOOLEAN mentioned = problem && bcd->old_backup && !bcd->lacks;
  assert(said("There is a backup from an earlier change.") == mentioned);
  if (mentioned) {
    assert(said("UefiSeven does not restore it by\nitself, because it lacks everything that was changed later:\n\n"
                "  \\EFI\\Microsoft\\Boot\\BCD.UefiSeven.bak\n\n  S"));
  }
  assert(said("The boot configuration may be damaged") == broken);
  if (broken) {
    assert(said(bcd->explains) && said("  File    \\EFI\\Microsoft\\Boot\\BCD\n"));
    assert(said("  Backup  \\EFI\\Microsoft\\Boot\\BCD.UefiSeven.bak\n") && said("replace the file by the backup"));
    assert(said("could not complete a change") && said("could not restore it") && said("tries to restore the file again"));
    assert(said("\n  S  Shut down\n  C  Continue\n"));
  }
  assert(bcd_recovers == looks && bcd_reads == reads && bcd_frees == (off ? 0 : reads));
  assert(bcd_backups == allowed && bcd_writes == (allowed && !bcd->backup) && bcd_restores == restores);
  assert(!asks_display || said(asks_display));
  if (off) {
    // Nothing else has happened by then.
    assert(!launched && !owned && !page_requests && !probed && !mode_changes && error_count == last);
    free(own_path);
    open_files = 0;
    return;
  }
  // A shell that UefiSeven returns to would be reset 5 minutes later.
  assert(!watchdog);
  if (lost) {
    // Nothing is started or changed.
    assert(!launched && !owned && !page_requests && !probed && !mode_changes && !open_files);
    assert(error_count == 1 && said("simple file system"));
    return;
  }
  // A failure can still be read after the screen was cleared.
  if (EFI_ERROR(status)) assert(visible_errors && strstr(errors[error_count - 1], "The original boot manager for"));
  else assert(visible_errors <= asked);
  // The event does not outlive UefiSeven, and neither does an image that did
  // not run. One that has returned without an error was unloaded by then.
  assert(launched && !at_exit && !open_files);
  assert(unloads == (load_status == EFI_SECURITY_VIOLATION || (!load_status && EFI_ERROR(start_status))));
  if (child_hooks) {
    // The child's handler may call ours, so that stays.
    assert(owned && handler_page && video_mode == 0xff && mode_changes == !found_mode);
    assert(memcmp(&ivt[0x10], &child_vector, sizeof(child_vector)) == 0 && !disables);
    owned = handler_page = FALSE;
    return;
  }
  assert(!owned && !handler_page && memcmp(&ivt[0x10], &original, sizeof(original)) == 0);
  // Restored with the vector, or never changed.
  assert(video_mode == 0x12 && bda_as_found());
  // The display is in the firmware's mode again. If UefiSeven had not left
  // that mode, it does not set one, whatever the loader has done.
  assert(mode_changes == (gop && !deny && !found_mode ? 2 : 0));
  assert(!mode_changes || mode_stuck || gop_mode.Mode == found_mode);
  assert(said("Cannot return the display") == (mode_changes && mode_stuck));
  // What was enabled is disabled once, and nothing else.
  BOOLEAN stays = route_case && route_case->route == STAYS;
  assert(disables == enables && said("Cannot disable the VGA registers") == stays);
  assert(!route_case || card_attributes == (route_case->found | (stays ? route_case->missing : 0)));
  assert(said("Cannot enable the VGA registers") == (enables && !route_case->reached));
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
  // The area is as found before the boot manager starts.
  { "the surface changes", WORKS, ABSENT, FALSE, FALSE, FALSE, TRUE, { { 0 } }, SURFACE },
  { "the copy is not in memory", WORKS, ABSENT, FALSE, FALSE, FALSE, TRUE, { { 1, 1 } }, COPY },
  { "no event", WORKS, ABSENT, FALSE, FALSE, FALSE, TRUE, { { 2, 2 } }, EVENT },
  { "the vector is not in memory", WORKS, ABSENT, FALSE, FALSE, FALSE, TRUE, { { 2, 2 } }, VECTOR },
};

// No page of the handler's window is free, so the video ROM area is tried.
// The launch fails in each case and the area must be as it was found.
static void check_rom(const ROM_CASE *c) {
  rom_case = c;
  failure = c->failure;
  for (UINTN i = 0; i < ROM_SIZE; i++) rom_memory[i] = rom_seen[i] = rom_byte(i);
  rom_writable = c->writable;
  memset(region_calls, 0, sizeof(region_calls));
  check(FALSE, 0);
  if (memcmp(region_calls, c->calls, sizeof(region_calls))) {
    printf("%s: unexpected legacy region calls\n", c->name);
    abort();
  }
  assert(said("writable video ROM") == (!c->installs && !failure));
  assert(said("Cannot restore") == !c->restores && !said("write-protect"));
  assert(error_count == 2 + (!c->installs || !c->restores)); // Two are about the launch.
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
  failure = NONE_FAILS;
}

#define VGA_MEM   EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY
#define VGA_IO    EFI_PCI_IO_ATTRIBUTE_VGA_IO
#define VGA_IO16  EFI_PCI_IO_ATTRIBUTE_VGA_IO_16
#define IO        EFI_PCI_IO_ATTRIBUTE_IO
// The firmware enables this for its own display driver.
#define DMA       EFI_PCI_IO_ATTRIBUTE_BUS_MASTER

static const ROUTE_CASE route_cases[] = {
  // The first one is also used by check_display.
  { "supported, not enabled", DMA, DMA | IO | VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, TRUE },
  { "enabled by the firmware", VGA_MEM | VGA_IO, VGA_MEM | VGA_IO, 0, TRUE },
  { "only with decoded aliases", 0, IO | VGA_MEM | VGA_IO, VGA_MEM | VGA_IO, TRUE },
  { "both widths of decoding", 0, VGA_MEM | VGA_IO | VGA_IO16, VGA_MEM | VGA_IO16, TRUE },
  { "without the memory", VGA_IO, VGA_MEM | VGA_IO | VGA_IO16, VGA_MEM, TRUE },
  { "without the ports", VGA_MEM, VGA_MEM | VGA_IO, VGA_IO, TRUE },
  { "I/O decoding is off", DMA, IO | VGA_MEM | VGA_IO16, IO | VGA_MEM | VGA_IO16, TRUE, .io_off = TRUE },
  { "nothing is supported", DMA, DMA | IO, 0, FALSE },
  { "I/O decoding is off and unsupported", 0, VGA_MEM | VGA_IO16, 0, FALSE, .io_off = TRUE },
  { "another card decodes the ports", 0, VGA_MEM | VGA_IO16, 0, FALSE, .second = TRUE },
  { "refused", DMA, VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, FALSE, REFUSES },
  { "enabled on the card, not on a bridge", DMA, VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, FALSE, BRIDGE_FAILS },
  { "no effect", DMA, VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, FALSE, IGNORES },
  { "cannot be read back", DMA, VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, FALSE, UNREADABLE },
  { "cannot be disabled again", DMA, VGA_MEM | VGA_IO16, VGA_MEM | VGA_IO16, TRUE, STAYS },
};

// Everything that needs a display, for the mode that firmware has selected.
static void check_display(void) {
  // A framebuffer above 4 GiB, with and without a VGA compatible card. The
  // settings skip the prompts. Then a linear mode that the loader
  // changes, also with and without, and one that it moves above 4 GiB. Each in
  // the reserved page and in the video ROM area.
  static const struct { UINT64 gop, exit; const ROUTE_CASE *card; } displays[] = {
    { HIGH, HIGH, &route_cases[0] }, { HIGH, 0x90000000 },
    { 0x80000000, 0x90000000, &route_cases[0] }, { 0x80000000, 0x90000000 }, { 0x80000000, HIGH, &route_cases[0] }
  };
  for (unsigned d = 0; d < ARRAY_SIZE(displays); d++) {
    gop_base = displays[d].gop;
    exit_base = displays[d].exit;
    route_case = displays[d].card;
    check(FALSE, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(rom_cases); i++) check_rom(&rom_cases[i]);
    for (failure = SURFACE; failure <= VECTOR; failure++) {
      check(FALSE, 0);
      assert(error_count == 3); // The failed step and the launch.
    }
    failure = NONE_FAILS;

    // The boot manager is missing, is rejected, or returns without an error.
    load_status = EFI_NOT_FOUND;
    check(FALSE, 0);
    load_status = EFI_SECURITY_VIOLATION;
    check(FALSE, 0);
    load_status = start_status = EFI_SUCCESS;
    check(FALSE, 0);
    start_status = EFI_ABORTED;
    child_hooks = TRUE;
    check(FALSE, 0);
    child_hooks = FALSE;
  }
  route_case = NULL;
}

// A card that the firmware has or has not routed the legacy VGA ranges to,
// with its framebuffer below and above 4 GiB. No failure is fatal.
static void check_routes(void) {
  for (unsigned i = 0; i < ARRAY_SIZE(route_cases) * 2; i++) {
    route_case = &route_cases[i / 2];
    gop_base = i & 1 ? HIGH : 0x80000000;
    check(FALSE, 0);
  }
  route_case = NULL;
}

// What the settings do until the handler is installed.
static void check_settings(void) {
  // A warning with as many lines as there can be.
  static const INI mistakes = { "[config]\nlogfile=1\nlogfile=2\nresolution=1920x1080\na\nb\nc\nd\ne", .mistake = TRUE };
  static const INI empty = { "" };
  static const INI unlogged = { "[config]\nlogfile=1" };
  // One prompt after the other, and both are in the log.
  gop_base = HIGH;
  ini = &mistakes;
  route_case = &route_cases[0];
  asks_display = "Display framebuffer above 4 GiB\n";
  check(FALSE, 0);
  assert(strstr(errors[0], "  Line 3: logfile=2\n") && strstr(errors[0], "  ... and 2 more\n"));
  assert(!strncmp(errors[1], asks_display, strlen(asks_display)));
  assert(strstr(log_text, "ReadConfiguration: Mistakes in UefiSeven.ini\r\n"));
  assert(strstr(log_text, "  Line 4: resolution=1920x1080\r\n    There is no setting with this name.\r\n"));
  assert(strstr(log_text, "PlanVideo: Display framebuffer above 4 GiB\r\n"));
  // A card without VGA registers has one prompt, wherever its framebuffer is.
  ini = &no_ini;
  route_case = NULL;
  asks_display = "Graphics card without VGA registers\n";
  check(FALSE, 0);
  gop_base = 0x80000000;
  check(FALSE, 0);
  // One that has them, but cannot be routed or shares them, loses nothing but
  // the stop screen. That is no question.
  asks_display = NULL;
  for (unsigned i = 0; i < ARRAY_SIZE(route_cases); i++) {
    route_case = &route_cases[i];
    if (route_case->route != ENABLES || route_case->second) check(FALSE, 0);
  }
  // Windows also starts without the log.
  route_case = &route_cases[0];
  ini = &unlogged;
  check(FALSE, 0);
  assert(said("Cannot open UefiSeven.log"));
  // And without its settings, if they cannot be read.
  ini = &empty;
  check(FALSE, 0);
  assert(said("Cannot read UefiSeven.ini (Bad Buffer Size). Every setting has its default value."));
  ini = &no_ini;
  f8 = TRUE;
  check(FALSE, 0);
  assert(said("text mode\nPress Enter to continue and then immediately press F8 again\n"));
  f8 = FALSE;
  route_case = NULL;
}

// Firmware keeps page zero and there is no handler. What Windows needs then.
static void check_boot_configuration(void) {
  static const BCD_CASE cases[] = {
    { "has the setting" },
    { "lacks it", TRUE },
    { "is missing", .read = EFI_NOT_FOUND, .explains = "  The file does not exist.\n" },
    { "is not understood", .read = EFI_VOLUME_CORRUPTED, .explains = "  The file is damaged or has a form that" },
    { "is empty", .read = EFI_BAD_BUFFER_SIZE, .explains = "  The file is damaged or has a form that" },
    { "is read-only", TRUE, .read = EFI_ACCESS_DENIED, .explains = "  The file or its drive is write-protected.\n" },
    { "is on a DVD", TRUE, .read = EFI_WRITE_PROTECTED, .explains = "  The file or its drive is write-protected.\n" },
    { "cannot be read", .read = EFI_DEVICE_ERROR, .explains = "  The firmware cannot read or write the file.\n" },
    { "has no space for a backup", TRUE, .backup = EFI_VOLUME_FULL, .explains = "  The drive is full.\n" },
    // After a failure the user learns why, unless there is a worse message.
    { "cannot be written", TRUE, .write = EFI_DEVICE_ERROR, .explains = "  The firmware cannot read or write the file.\n" },
    { "cannot grow", TRUE, .write = EFI_VOLUME_FULL, .explains = "  The drive is full.\n" },
    { "cannot be restored", TRUE, .write = EFI_VOLUME_FULL, .restore = EFI_DEVICE_ERROR,
      .explains = "  Reason  The firmware cannot read or write the file.\n" },
    { "cannot be restored at the next start", TRUE, .recover = EFI_WRITE_PROTECTED,
      .explains = "  Reason  The file or its drive is write-protected.\n" },
    { "is damaged, with an old backup", .old_backup = TRUE, .read = EFI_VOLUME_CORRUPTED, .explains = "  The file is damaged or" },
    { "is missing, with an old backup", .old_backup = TRUE, .read = EFI_NOT_FOUND, .explains = "  The file does not exist.\n" },
    { "is read-only, with an old backup", TRUE, TRUE, .read = EFI_ACCESS_DENIED, .explains = "  The file or its drive is write-protected.\n" },
    { "has a backup that is read-only", TRUE, TRUE, .backup = EFI_ACCESS_DENIED, .explains = "  The file or its drive is write-protected.\n" }
  };
  // To skip the first prompt does not allow anything.
  static const INI inis[] = {
    { NULL }, { "[config]\npage_zero_refused=continue", .skips = TRUE },
    { "[config]\nboot_configuration_change=allow", .allows = TRUE },
    { "[config]\npage_zero_refused=continue\nboot_configuration_change=allow", .skips = TRUE, .allows = TRUE },
    { "[config]\nboot_configuration_change=continue\nlogfile=0", .mistake = TRUE }
  };
  for (unsigned i = 0; i < ARRAY_SIZE(cases) * ARRAY_SIZE(inis) * 4; i++) {
    bcd = &cases[i / 4 / ARRAY_SIZE(inis)];
    ini = &inis[i / 4 % ARRAY_SIZE(inis)];
    change_answer = "ceEs"[i % 4];
    if (change_answer == 'E') {
      change_answer = 'e';
      answer = 's';
    }
    for (memory_map = FREE; memory_map <= NO_MAP; memory_map++) check(TRUE, 0);
    memory_map = FREE;
    answer = 'c';
    check(TRUE, 0x9000); // Windows starts with the handler that there is.
    check(FALSE, 0);     // And always if page zero is ours.
  }
  bcd = &good_bcd;
  change_answer = 'c';
  ini = &no_ini;
}

int main(void) {
  check(FALSE, 0);      // VBE failed. Keep the page until Launch returns.
  check(FALSE, 0x9000); // Keep the existing handler and release only our page.
  // Firmware that keeps the page. An empty vector does not imply ownership.
  // A handler is preserved, unless nobody may look for it. Without one the
  // user is asked. Only one value in the ini file prevents that.
  static const INI files[] = {
    { NULL }, { "[config]" },
    { "[config]\npage_zero_refused=continue", .skips = TRUE },
    { "[config]\npage_zero_refused=prompt\nreplace_existing_handler=1", .force = TRUE },
    { "[config]\npage_zero_refused=Continue\nreplace_existing_handler=1", .mistake = TRUE, .force = TRUE },
    { "page_zero_refused=continue\n", .mistake = TRUE },
    { "[config]\nx\npage_zero_refused=continue", .mistake = TRUE, .skips = TRUE },
  };
  for (page_zero = NO_PROTOCOL; page_zero <= UNMAPPED; page_zero++) {
    for (unsigned i = 0; i < ARRAY_SIZE(files) * 2; i++) {
      ini = &files[i / 2];
      answer = i & 1 ? 's' : 'c';
      check(TRUE, 0);
      check(TRUE, 0x9000);
    }
  }
  page_zero = NO_PROTOCOL;
  answer = 'c';
  ini = &no_ini;
  check_boot_configuration();
  lost = TRUE;
  check(FALSE, 0);      // Firmware goes on and gets the page back.
  lost = FALSE;
  gop = TRUE;
  static const INI quiet = { "[config]\nframebuffer_above_4g=continue\nno_vga_registers=continue\n" };
  ini = &quiet;
  check_routes();
  for (found_mode = 0; found_mode < 2; found_mode++) check_display();
  found_mode = 0;
  mode_stuck = TRUE;
  check(FALSE, 0);
  mode_stuck = FALSE;
  check_settings();

  // Replace a handler of the firmware on request, but not in its own page.
  static const INI replace = { "[config]\nno_vga_registers=continue\nreplace_existing_handler=1\n", .force = TRUE };
  ini = &replace;
  check(FALSE, 0x9000);
  check(TRUE, 0x9000);
  check(TRUE, 0);
  puts("Passed page-zero ownership and refusal, the boot configuration without it, INT 10h preservation at handoff, the video ROM fallback, the display record, the VGA route and the rollback.");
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
  return own_path = CopyMem(AllocatePool(sizeof(self)), self, sizeof(self));
}
CHAR16 *EFIAPI PathCleanUpDirectories(CHAR16 *p) { return p; }
BOOLEAN EFIAPI CompareGuid(CONST GUID *a, CONST GUID *b) { return !memcmp(a, b, sizeof(*a)); }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { return strlen(p); }
UINTN EFIAPI StrSize(CONST CHAR16 *p) { return (StrLen(p) + 1) * sizeof(*p); }
CHAR16 EFIAPI CharToUpper(CHAR16 c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
UINTN EFIAPI StrLen(CONST CHAR16 *p) {
  UINTN n = 0;
  while (p[n]) n++;
  return n;
}
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
