// Run the firmware display selection and VBE table builder without a physical ROM.
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"
#include "Int10hHandler.h"
#define IMAGE_SIZE sizeof(INT10H_HANDLER)
#include "Display.h"
#include <Protocol/EdidActive.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Protocol/PciIo.h>
#include "Filesystem.h"

extern UINT8 mVideoFlags;
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiPciIoProtocolGuid;
EFI_GUID gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiConsoleControlProtocolGuid;

static int pools; // not yet freed
VOID *EFIAPI AllocatePool(UINTN n) { pools++; return malloc(n); }
VOID EFIAPI FreePool(VOID *p) { pools--; free(p); }
VOID *EFIAPI CopyMem(VOID *d, CONST VOID *s, UINTN n) { return memcpy(d, s, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
VOID *EFIAPI ZeroMem(VOID *d, UINTN n) { return memset(d, 0, n); }
// The only messages are the prompts about the display. Each starts on a
// cleared screen and is kept without the carriage returns, which have to be
// there.
static char prompt[2048];
static unsigned prompts;
static BOOLEAN cleared;
static EFI_STATUS EFIAPI clear_screen(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out) { cleared = TRUE; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, CHAR16 *text) {
  unsigned n = 0;
  assert(cleared);
  cleared = FALSE;
  prompts++;
  for (; *text; text++) {
    if (*text == '\r') assert(*++text == '\n');
    else assert(*text != '\n');
    prompt[n++] = (char)*text;
  }
  prompt[n] = 0;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI set_attribute(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out, UINTN color) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI locate_protocol(EFI_GUID *guid, VOID *registration, VOID **out) { return EFI_NOT_FOUND; }
// No other output or firmware services are expected while formatting the tables.
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { abort(); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) { abort(); }
CHAR16 EFIAPI CharToUpper(CHAR16 c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) { abort(); }
EFI_STATUS WriteLogEntry(EFI_FILE_HANDLE h, CHAR8 *message) { abort(); }

// The mode to go back to. Only test_restored_modes looks at it.
static GOP_BACKUP backup;
#define PrepareVbeDisplay() PrepareVbeDisplay(&backup)

// Each handle has an independent GOP and one or more mock physical modes.
typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION info[3];
  EFI_PHYSICAL_ADDRESS base[3];
  EFI_EDID_ACTIVE_PROTOCOL edid;
  EFI_STATUS failure;
  unsigned queries, changes;
} OUTPUT;

static EFI_PCI_IO_PROTOCOL pci[2];
static PCI_TYPE00 devices[2];
static UINTN pci_count;
static unsigned unreadable; // The devices that cannot be read, one bit each.

static EFI_STATUS EFIAPI read_pci(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_WIDTH width,
                                  UINT32 offset, UINTN count, VOID *buffer) {
  assert(offset == 0 && width == EfiPciIoWidthUint32 && count * 4 == sizeof(PCI_TYPE00));
  if (unreadable >> (io - pci) & 1) return EFI_DEVICE_ERROR;
  memcpy(buffer, &devices[io - pci], sizeof(PCI_TYPE00));
  return EFI_SUCCESS;
}

static UINT64 vga_attributes, vga_supported;
static EFI_STATUS attributes_status, supported_status, bar_status;
static EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR bar;
static unsigned cards = 1; // The devices that have this BAR, one bit each.
static BOOLEAN has_bar(EFI_PCI_IO_PROTOCOL *io) { return (cards >> (io - pci)) & 1; }

// The plan is made from what the card can do. It changes nothing, so that
// the user can still decide against it. test_handoff.c enables the rest.
static EFI_STATUS EFIAPI attributes(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION op,
                                    UINT64 mask, UINT64 *result) {
  assert(has_bar(io) && !mask && result);
  if (op == EfiPciIoAttributeOperationSupported) {
    *result = vga_supported;
    return supported_status;
  }
  assert(op == EfiPciIoAttributeOperationGet);
  *result = vga_attributes;
  return attributes_status;
}

static EFI_STATUS EFIAPI get_bar(EFI_PCI_IO_PROTOCOL *io, UINT8 index, UINT64 *supports, VOID **resources) {
  assert(index < 6 && resources);
  if (!has_bar(io) || index != 2) return EFI_UNSUPPORTED;
  if (EFI_ERROR(bar_status)) return bar_status;
  if (supports) *supports = 0;
  UINT8 *data = AllocatePool(sizeof(bar) + 2);
  memcpy(data, &bar, sizeof(bar));
  data[sizeof(bar)] = ACPI_END_TAG_DESCRIPTOR;
  data[sizeof(bar) + 1] = 0;
  *resources = data;
  return EFI_SUCCESS;
}

static EFI_HANDLE outputs[3];
static UINTN count;
static UINT8 edid[128] = { 0, 255, 255, 255, 255, 255, 255, 0, [18] = 1, [19] = 4 };

static void checksum(void) {
  edid[127] = 0;
  for (unsigned i = 0; i < 127; i++) edid[127] -= edid[i];
}

static EFI_STATUS EFIAPI protocol(EFI_HANDLE handle, EFI_GUID *guid, VOID **out) {
  OUTPUT *display = handle;
  if (guid == &gEfiPciIoProtocolGuid) *out = handle;
  else if (guid == &gEfiGraphicsOutputProtocolGuid) *out = &display->gop;
  else if (guid == &gEfiEdidActiveProtocolGuid && display->edid.Edid) *out = &display->edid;
  else return EFI_UNSUPPORTED;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key,
                                UINTN *n, EFI_HANDLE **handles) {
  assert(type == ByProtocol);
  if (guid == &gEfiPciIoProtocolGuid) {
    if (!pci_count) return EFI_NOT_FOUND;
    *n = pci_count;
    *handles = AllocatePool(*n * sizeof(EFI_HANDLE));
    for (UINTN i = 0; i < *n; i++) (*handles)[i] = &pci[i];
    return EFI_SUCCESS;
  }
  assert(guid == &gEfiGraphicsOutputProtocolGuid);
  if (!count) return EFI_NOT_FOUND;
  *n = count;
  *handles = AllocatePool(count * sizeof(EFI_HANDLE));
  memcpy(*handles, outputs, count * sizeof(EFI_HANDLE));
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI query(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, UINT32 i,
                               UINTN *size, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info) {
  OUTPUT *d = (OUTPUT *)gop;
  assert(i < d->mode.MaxMode);
  d->queries++;
  *size = sizeof(**info);
  *info = AllocatePool(*size);
  **info = d->info[i];
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI set_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, UINT32 i) {
  OUTPUT *d = (OUTPUT *)gop;
  assert(i < d->mode.MaxMode);
  d->changes++;
  if (EFI_ERROR(d->failure)) return d->failure;
  d->mode.Mode = i;
  d->mode.Info = &d->info[i];
  d->mode.FrameBufferBase = d->base[i];
  d->mode.FrameBufferSize = d->info[i].PixelsPerScanLine * d->info[i].VerticalResolution * 4;
  return EFI_SUCCESS;
}

static void setup(OUTPUT *d, UINT32 width, UINT32 height, UINT32 pitch) {
  *d = (OUTPUT){
    .gop = { .Mode = &d->mode, .QueryMode = query, .SetMode = set_mode },
    .mode = { .MaxMode = 1, .SizeOfInfo = sizeof(d->info[0]) },
    .info = {{ .HorizontalResolution = width, .VerticalResolution = height,
               .PixelsPerScanLine = pitch, .PixelFormat = PixelBlueGreenRedReserved8BitPerColor }},
    .base = { 0x80000000 }
  };
  assert(set_mode(&d->gop, 0) == EFI_SUCCESS);
  d->changes = 0;
}

static void test_layout(UINT32 width, UINT32 height, UINT32 pitch,
                        EFI_GRAPHICS_PIXEL_FORMAT format, UINT8 red, UINT8 blue) {
  OUTPUT d;
  setup(&d, width, height, pitch);
  d.info[0].PixelFormat = format;
  gST->ConsoleOutHandle = &d;
  // Include the exact startup path that previously overwrote Mode and Info.
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(!d.changes && !d.queries);
  assert(d.mode.Info->HorizontalResolution == width && d.mode.Info->VerticalResolution == height);
  assert(d.mode.FrameBufferSize == pitch * height * 4);
  assert(mDisplayInfo.HorizontalResolution == width && mDisplayInfo.VerticalResolution == height);
  _Alignas(16) UINT8 image[IMAGE_SIZE + 16];
  memset(image, 0x90, sizeof(image));
  assert(BuildVbeImage(image, sizeof(image), 0x9d000) == EFI_SUCCESS);
  VBE_INFO_BASE *info = (VBE_INFO_BASE *)image;
  UINT32 addresses[] = {info->OemNameAddress, info->ModeListAddress, info->VendorNameAddress,
                        info->ProductNameAddress, info->ProductRevAddress};
  for (unsigned i = 0; i < 5; i++) {
    assert(addresses[i] >> 16 == 0x9d00 && (UINT16)addresses[i] < 256);
  }
  assert(!strcmp((char *)image + (UINT16)info->OemNameAddress, "UefiSeven"));
  // The list pointer names the terminator. The handler steps back to the
  // mode number if the record offers the mode.
  assert((UINT16)info->ModeListAddress >= 2 && !info->VideoMem64K);
  assert(!memcmp(image + (UINT16)info->ModeListAddress - 2, "\xf1\x00\xff\xff", 4));
  assert(memcmp(image, "VESA", 4) == 0);
  // The image holds what every display shares. The rest is in the record.
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
  assert(mode->ModeAttr == 0xfb && mode->BitsPerPixel == 32 && mode->MemoryModel == 6);
  assert(!mode->Width && !mode->Height && !mode->LfbAddress);
  assert(!mode->BytesPerScanLine && !mode->BytesPerScanLineLinear);
  assert(!mode->RedMaskPosLinear && !mode->BlueMaskPosLinear && mode->GreenMaskPosLinear == 8);
  assert(!memcmp(&mode->RedMaskSize, &mode->RedMaskSizeLinear, 8));
  assert(mode->RedMaskSize == 8 && mode->GreenMaskSize == 8 && mode->BlueMaskSize == 8);
  for (UINTN i = 0; i < sizeof(mode->Reserved); i++) assert(mode->Reserved[i] == 0);
  // The reserved page holds its record, which is empty so far.
  assert(!memcmp(image + 0x200, (UINT8[16]){0}, 16) && !memcmp(image + 0x210, "\x00\x02\x00\x9d", 4));
  assert(!memcmp(image + 0x214, INT10H_HANDLER + 0x214, IMAGE_SIZE - 0x214));
  for (UINTN i = IMAGE_SIZE; i < sizeof(image); i++) assert(image[i] == 0x90);

  VBE_RECORD record;
  BuildVbeRecord(&record, VBE_RECORD_MODE);
  assert(record.Width == width && record.Height == height && record.BytesPerScanLine == pitch * 4);
  assert(record.LfbAddress == 0x80000000 && record.VideoMem64K == (pitch * height * 4 - 1) / 65536 + 1);
  assert(record.Flags == (blue ? 1 : 3) && red + blue == 16);

  assert(BuildVbeImage(image, IMAGE_SIZE - 1, 0xc0000) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0001) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xffff0) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0) == EFI_INVALID_PARAMETER);
}

// The 16 bytes as Int10hHandler.asm reads them. The first literal is also
// in test_int10h.py.
static void test_record_bytes(void) {
  VBE_RECORD record;
  mDisplayInfo.HorizontalResolution = 0x1122;
  mDisplayInfo.VerticalResolution = 0x3344;
  mDisplayInfo.PixelsPerScanLine = 0x5564 / 4;
  mDisplayInfo.FrameBufferBase = 0x778899aa;
  mDisplayInfo.FrameBufferSize = 0xbbccULL * 65536;
  mDisplayInfo.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  BuildVbeRecord(&record, VBE_RECORD_MODE);
  assert(!memcmp(&record, "\x22\x11\x44\x33\x64\x55\xaa\x99\x88\x77\xcc\xbb\x03\x00\x00\x2b", 16));
  BuildVbeRecord(&record, VBE_RECORD_MODE | VBE_RECORD_VGA);
  assert(!memcmp(&record, "\x22\x11\x44\x33\x64\x55\xaa\x99\x88\x77\xcc\xbb\x07\x00\x00\x27", 16));
  mDisplayInfo.PixelFormat = PixelRedGreenBlueReserved8BitPerColor;
  mDisplayInfo.FrameBufferSize = MAX_UINT32;  // more than the field can say
  BuildVbeRecord(&record, VBE_RECORD_MODE);
  assert(!memcmp(&record, "\x22\x11\x44\x33\x64\x55\xaa\x99\x88\x77\xff\xff\x01\x00\x00\xb6", 16));
  mDisplayInfo.FrameBufferSize = 0x10000;
  BuildVbeRecord(&record, VBE_RECORD_MODE);
  assert(record.VideoMem64K == 1);
  mDisplayInfo.FrameBufferSize++;
  BuildVbeRecord(&record, VBE_RECORD_MODE);
  assert(record.VideoMem64K == 2);
  // Nothing of the display is left without the linear mode.
  memset(&record, 0xa5, sizeof(record));
  BuildVbeRecord(&record, VBE_RECORD_VGA);
  assert(!memcmp(&record, "\0\0\0\0\0\0\0\0\0\0\0\0\x04\0\0\x56", 16));
  memset(&record, 0xa5, sizeof(record));
  BuildVbeRecord(&record, 0);
  assert(!memcmp(&record, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\x5a", 16));
}

// Scripted keyboard. Reading past the script means an unexpected prompt.
static const char *keys;
static unsigned shutdowns;
static jmp_buf powered_off;
// The firmware's watchdog in seconds. It resets the computer, also during a
// prompt, unless it is off while UefiSeven waits. Every wait arms it again.
static UINTN watchdog = 300;
static unsigned waits, rearmed;

static EFI_STATUS EFIAPI reset_keys(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, BOOLEAN extended) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI set_watchdog(UINTN seconds, UINT64 code, UINTN size, CHAR16 *data) {
  // The firmware reserves the codes up to 0xffff.
  assert(!seconds || (seconds == 300 && code > 0xffff));
  assert(!size && !data);
  rearmed += seconds != 0;
  watchdog = seconds;
  return EFI_SUCCESS;
}
// The first wait fails, which must not leave the watchdog off.
static EFI_STATUS EFIAPI wait_key(UINTN n, EFI_EVENT *events, UINTN *index) {
  assert(!watchdog && rearmed == waits);
  return waits++ ? EFI_SUCCESS : EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI read_key(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, EFI_INPUT_KEY *key) {
  assert(keys && *keys);
  *key = (EFI_INPUT_KEY){ .UnicodeChar = *keys++ };
  return EFI_SUCCESS;
}
static VOID EFIAPI reset_system(EFI_RESET_TYPE type, EFI_STATUS status, UINTN size, VOID *data) {
  assert(type == EfiResetShutdown);
  shutdowns++;
  longjmp(powered_off, 1);
}

// Of UefiSeven.ini only the two settings about the display count here.
static SETTINGS settings;
static void skip_prompts(BOOLEAN on) { settings.ContinueAbove4g = settings.ContinueWithoutVga = on; }

static UINT8 plan(const char *script) {
  UINT8 result = 0xa5;
  keys = script;
  assert(PlanVideo(&settings, &result) == EFI_SUCCESS && !*keys);
  assert(watchdog == 300 && rearmed == waits);
  return result;
}

// The record as the installation writes it and the handoff updates it.
static VBE_RECORD state;

static BOOLEAN intact(void) {
  UINT8 sum = 0;
  for (unsigned i = 0; i < sizeof(state); i++) sum += ((UINT8 *)&state)[i];
  return sum == 0x5a && !state.Reserved[0] && !state.Reserved[1];
}

static void install(UINT8 *image, EFI_PHYSICAL_ADDRESS target, UINT8 flags) {
  mVideoFlags = flags;
  assert(BuildVbeImage(image, IMAGE_SIZE, target) == EFI_SUCCESS);
  BuildVbeRecord(&state, flags);
  assert(intact());
}

// ExitBootServices. The image is not passed and so cannot change.
static void handoff(void) {
  RefreshVbeRecord(NULL, &state);
  assert(intact());
}

static BOOLEAN has_vga(void) { return (state.Flags & 4) != 0; }

static BOOLEAN contains(const char *text, const char *words) { return strstr(text, words) != NULL; }

// A record without the linear mode, which also names no framebuffer.
static BOOLEAN no_modes(void) {
  return !(state.Flags & ~4) && !memcmp(&state, (UINT8[12]){0}, 12);
}

// Mode 12h needs one unambiguous PCI VGA device to which the legacy ranges
// are or can be routed, wherever its framebuffer is. No adapter is known by
// its ID.
static BOOLEAN high;
static BOOLEAN reachable(void) {
  UINT8 image[IMAGE_SIZE];
  install(image, 0x9d000, plan(""));
  // The linear mode depends on nothing but the address.
  if (high) assert(no_modes());
  else assert((state.Flags & 3) == 3 && state.LfbAddress == 0x80100000);
  return has_vga();
}

// The user is asked if nobody's registers answer, and only then.
static BOOLEAN asks_about_vga(void) {
  UINT8 unused;
  prompts = 0;
  keys = "c";
  skip_prompts(FALSE);
  assert(PlanVideo(&settings, &unused) == EFI_SUCCESS);
  skip_prompts(TRUE);
  return prompts && contains(prompt, "without VGA registers");
}

static void test_vga_decoding(void) {
  OUTPUT d;
  setup(&d, 1366, 768, 1408);
  d.mode.FrameBufferBase += 0x100000; // GOP starts inside BAR 2.
  gST->ConsoleOutHandle = &d;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  pci[0] = pci[1] = (EFI_PCI_IO_PROTOCOL){
    .Pci.Read = read_pci, .Attributes = attributes, .GetBarAttributes = get_bar
  };
  pci_count = 1;
  devices[0] = (PCI_TYPE00){
    .Hdr = { .VendorId = 0x8086, .DeviceId = 0x0412, .ClassCode = {0, 0, 3}, .Command = 3 },
    .Device.Bar = {0, 0, 0x8000000c}
  };
  bar = (EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR){
    .Desc = ACPI_ADDRESS_SPACE_DESCRIPTOR, .Len = sizeof(bar) - 3, .ResType = ACPI_ADDRESS_SPACE_TYPE_MEM,
    .AddrSpaceGranularity = 64, .AddrRangeMin = 0x80000000, .AddrLen = 0x100000 + d.mode.FrameBufferSize
  };
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY | EFI_PCI_IO_ATTRIBUTE_VGA_IO;
  vga_supported = 0;
  skip_prompts(TRUE); // Nobody is asked here.
  if (high) {
    bar.AddrRangeMin += 0x100000000ULL;
    d.mode.FrameBufferBase += 0x100000000ULL;
  }
  assert(reachable() && !asks_about_vga());
  devices[0].Hdr.VendorId = devices[0].Hdr.DeviceId = 0xabcd; // No ID is special.
  assert(reachable());
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(!reachable());
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_IO_16;
  assert(!reachable());
  vga_attributes |= EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(reachable());
  // What the firmware has not enabled must be supported. One width will do.
  vga_attributes = 0;
  assert(!reachable() && asks_about_vga());
  vga_supported = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(!reachable());
  vga_supported |= EFI_PCI_IO_ATTRIBUTE_VGA_IO_16;
  assert(reachable());
  vga_supported ^= EFI_PCI_IO_ATTRIBUTE_VGA_IO_16 | EFI_PCI_IO_ATTRIBUTE_VGA_IO;
  assert(reachable());
  vga_supported ^= EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(!reachable());
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(reachable());
  attributes_status = EFI_DEVICE_ERROR;
  assert(!reachable());
  attributes_status = EFI_SUCCESS;
  supported_status = EFI_DEVICE_ERROR;
  assert(!reachable());
  supported_status = EFI_SUCCESS;
  bar_status = EFI_OUT_OF_RESOURCES;
  assert(!reachable());
  bar_status = EFI_SUCCESS;
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_IO;
  assert(!reachable());
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_MEM;
  bar.AddrLen--; // Last byte of the padded framebuffer lies outside the BAR.
  assert(!reachable());
  bar.AddrLen++;
  devices[0].Hdr.Command = 1;
  assert(!reachable());
  devices[0].Hdr.Command = 2; // No I/O decoding.
  assert(!reachable());
  vga_supported |= EFI_PCI_IO_ATTRIBUTE_IO; // But it can be enabled.
  assert(reachable());
  devices[0].Hdr.Command = 3;
  devices[0].Hdr.ClassCode[1] = 0x80; // Display controller without VGA ports.
  assert(!reachable() && asks_about_vga());
  // Windows also shows a picture with the registers of another card.
  devices[1] = devices[0];
  devices[1].Hdr.ClassCode[1] = 0;
  pci_count = 2;
  assert(!reachable() && !asks_about_vga());
  devices[1].Hdr.Command = 2; // Unless these do not answer either.
  assert(!reachable() && asks_about_vga());
  pci_count = 1;
  devices[0].Hdr.ClassCode[1] = 0;
  unreadable = 1;
  assert(!reachable() && asks_about_vga());
  devices[1] = devices[0];
  pci_count = 2;
  unreadable = 2; // What was found before does not count, whosever it is.
  assert(!reachable() && asks_about_vga());
  cards = 2;
  assert(!reachable() && asks_about_vga());
  cards = 1;
  unreadable = 0;
  assert(!reachable() && !asks_about_vga()); // Ambiguous legacy port routing.
  devices[1].Hdr.ClassCode[2] = 0;
  devices[1].Hdr.ClassCode[1] = 1;
  assert(!reachable() && !asks_about_vga()); // PCI legacy VGA decoder.
  devices[1].Hdr.Command = 2;
  assert(reachable()); // A second device that decodes no ports.
  devices[1] = devices[0];
  devices[1].Hdr.Command = 2;
  cards = 3;
  assert(!reachable() && !asks_about_vga()); // Two devices that claim the framebuffer.
  cards = 0;
  assert(!reachable() && !asks_about_vga()); // Neither does, but one decodes ports.
  // Only the other device decodes ports so far, in either order.
  cards = 2;
  assert(!reachable() && !asks_about_vga());
  devices[0].Hdr.Command = 2;
  assert(reachable());
  cards = 1;
  devices[1].Hdr.Command = 3;
  assert(!reachable() && !asks_about_vga());
  devices[0].Hdr.Command = 3;
  pci_count = 0;
  assert(!reachable() && asks_about_vga());
  pci_count = 1;
  assert(reachable());

  // Whatever the loader selects at the end, the registers are still those of
  // the same card. The linear mode follows the display.
  handoff();
  assert(has_vga() && (high ? no_modes() : (state.Flags & 3) == 3));
  d.info[0].PixelFormat = PixelBitMask;
  handoff();
  assert(has_vga() && no_modes());
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  assert(reachable());
  d.mode.FrameBufferBase += 0x100000000ULL;
  handoff();
  assert(has_vga() && no_modes());
  // Registers that could not be reached do not appear either.
  mVideoFlags = 0;
  handoff();
  assert(!has_vga());
  skip_prompts(FALSE);
  prompts = 0;
  pci_count = 0;
}

// Without an answer in the ini file the user is asked, whatever the card is.
// Shutting down installs nothing. Returns the plan after continuing.
static UINT8 ask(void) {
  UINT8 unused;
  skip_prompts(FALSE);
  prompts = shutdowns = waits = rearmed = 0;
  if (!setjmp(powered_off)) {
    keys = "xS";
    PlanVideo(&settings, &unused);
    abort();
  }
  assert(prompts == 1 && shutdowns == 1 && !*keys);
  assert(contains(prompt, "  S  Shut down\n  C  Continue\n"));
  UINT8 decided = plan("\rvc");
  assert(prompts == 2 && shutdowns == 1 && waits == 5);
  return decided;
}

// The text holds wherever the framebuffer is. Only the stop screen is certain.
static void check_no_vga_prompt(void) {
  assert(!strncmp(prompt, "Graphics card without VGA registers\n\n", 37));
  assert(contains(prompt, "will probably show no picture until a driver\nmade for this card"));
  assert(contains(prompt, "There will be no stop screen (blue screen)\neven then.\n\nUefiSeven cannot change that"));
  assert(contains(prompt, "turning off \"Above 4G Decoding\" in the\nfirmware setup does not help"));
  assert(!contains(prompt, "reliable fix") && !contains(prompt, "640x480"));
  assert(contains(prompt, "\n  C  Continue\n\nTo skip this prompt, set no_vga_registers=continue in UefiSeven.ini.\n"));
}

static void test_display_prompts(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  UINT8 *block = image + IMAGE_SIZE - EDID_BLOCK_SIZE;
  UINT8 unused;
  setup(&d, 1280, 800, 1280);
  gST->ConsoleOutHandle = &d;
  pci_count = 1;
  pci[0] = (EFI_PCI_IO_PROTOCOL){
    .Pci.Read = read_pci, .Attributes = attributes, .GetBarAttributes = get_bar
  };
  devices[0] = (PCI_TYPE00){
    .Hdr = { .VendorId = 0x8086, .DeviceId = 0x0412, .ClassCode = {0, 0, 3}, .Command = 3 },
    .Device.Bar = {0, 0, 0x0200000c, 1}
  };
  bar = (EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR){
    .Desc = ACPI_ADDRESS_SPACE_DESCRIPTOR, .Len = sizeof(bar) - 3, .ResType = ACPI_ADDRESS_SPACE_TYPE_MEM,
    .AddrSpaceGranularity = 64, .AddrRangeMin = 0x102000000ULL, .AddrLen = 0x1000000
  };
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY | EFI_PCI_IO_ATTRIBUTE_VGA_IO;
  vga_supported = 0;
  d.mode.FrameBufferBase = d.base[0] = bar.AddrRangeMin;
  d.mode.MaxMode = 2;
  d.info[1] = d.info[0];
  d.info[1].HorizontalResolution = d.info[1].PixelsPerScanLine = 1024;
  d.base[1] = d.base[0];
  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  assert(!CanDescribeVbeMode() && GopFrameFits(MAX_UINT64));
  assert(!prompts);

  // A VGA compatible card. Mode 12h may show a picture.
  assert(ask() == VBE_RECORD_VGA);
  assert(contains(prompt, "memory address above\n4 GiB") && contains(prompt, "not the amount of RAM or video memory"));
  assert(contains(prompt, "\"Above 4G Decoding\"") && contains(prompt, "\"Above 4G MMIO\""));
  assert(contains(prompt, "off is the reliable fix") && contains(prompt, "640x480"));
  assert(contains(prompt, "framebuffer_above_4g=continue") && !contains(prompt, "VGA registers"));
  // The ini setting answers in advance. Never advertise 0x02000000.
  skip_prompts(TRUE);
  install(image, 0x9d000, plan(""));
  assert(has_vga() && no_modes() && prompts == 2);
  d.mode.FrameBufferBase = 0x02000000; // The plan stands. Nothing is advertised at handoff.
  handoff();
  assert(has_vga() && no_modes());
  // A 64-bit BAR can still be assigned below 4 GiB. Then there is a linear
  // mode and nobody is asked.
  bar.AddrRangeMin = 0x02000000;
  skip_prompts(FALSE);
  install(image, 0x9d000, plan(""));
  assert(has_vga() && (state.Flags & 3) == 3 && prompts == 2);
  assert(state.LfbAddress == 0x02000000);
  bar.AddrRangeMin = d.mode.FrameBufferBase = d.base[0];

  // No VGA compatible card. Continuing offers nothing. Neither that nor the
  // firmware setting is said to bring a picture.
  devices[0].Hdr.ClassCode[1] = 0x80;
  assert(ask() == 0);
  check_no_vga_prompt();
  // The same card with its framebuffer below 4 GiB. Continuing offers the
  // linear mode.
  bar.AddrRangeMin = d.mode.FrameBufferBase = 0x02000000;
  assert(ask() == VBE_RECORD_MODE);
  check_no_vga_prompt();
  bar.AddrRangeMin = d.mode.FrameBufferBase = d.base[0];
  install(image, 0x9d000, 0);
  assert(!has_vga() && no_modes() && !memcmp(block, edid, 126));
  assert(((VBE_INFO_BASE *)image)->ModeListAddress >> 16 == 0x9d00);
  assert(!memcmp(image + 0x214, INT10H_HANDLER + 0x214, IMAGE_SIZE - 0x214 - EDID_BLOCK_SIZE));
  // The handler can be in the video ROM area. Only there is the record at
  // 0040:00F0.
  devices[0].Hdr.ClassCode[1] = 0;
  install(image, 0xc0000, plan("C"));
  assert(has_vga() && ((VBE_INFO_BASE *)image)->ModeListAddress >> 16 == 0xc000);
  assert(!memcmp(image + 0x210, "\xf0\x00\x40\x00", 4) && !memcmp(image + 0x200, (UINT8[16]){0}, 16));
  bar.AddrLen = MAX_UINT64; // The range would wrap.
  assert(plan("c") == 0 && prompts == 4);
  skip_prompts(TRUE);
  assert(plan("") == 0 && prompts == 4);
  bar.AddrLen = 0x1000000;

  // Each situation has one prompt and one setting that skips it. Without VGA
  // registers it does not matter where the framebuffer is.
  enum { MISSING, SHARED, OWN };
  devices[1] = devices[0];
  for (unsigned i = 0; i < 24; i++) {
    unsigned vga = i >> 3;
    BOOLEAN linear = i >> 1 & 1;
    pci_count = vga == SHARED ? 2 : 1;
    devices[0].Hdr.ClassCode[1] = vga == MISSING ? 0x80 : 0;
    bar.AddrRangeMin = d.mode.FrameBufferBase = linear ? 0x02000000 : d.base[0];
    settings.ContinueAbove4g = i >> 2 & 1;
    settings.ContinueWithoutVga = i & 1;
    BOOLEAN asks = vga ? !linear && !settings.ContinueAbove4g : !settings.ContinueWithoutVga;
    prompts = 0;
    assert(plan(asks ? "c" : "") == (linear ? VBE_RECORD_MODE : 0) + (vga == OWN ? VBE_RECORD_VGA : 0));
    assert(prompts == asks);
    if (asks) assert(contains(prompt, vga ? "framebuffer_above_4g=continue in" : "no_vga_registers=continue in"));
  }
  // A surface that wraps the address space is not a high framebuffer.
  prompts = 0;
  skip_prompts(FALSE);
  d.mode.FrameBufferBase = MAX_UINT64 - 1;
  assert(PlanVideo(&settings, &unused) == EFI_UNSUPPORTED && !prompts);
  d.edid.Edid = NULL;
  pci_count = 0;
}

static void test_outputs(void) {
  OUTPUT console, first, active;
  setup(&console, 1920, 1080, 1920);
  setup(&first, 1024, 768, 1024);
  setup(&active, 1366, 768, 1408);
  first.mode.FrameBufferBase = first.base[0] = 0x90000000;
  active.mode.FrameBufferBase = active.base[0] = 0xa0000000;
  active.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  outputs[0] = gST->ConsoleOutHandle = &console;
  outputs[1] = &first;
  outputs[2] = &active;
  count = 3;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &console.gop && !first.queries && !active.queries);

  console.info[0].PixelFormat = PixelBltOnly;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &active.gop && !active.changes && !console.changes);
  active.mode.FrameBufferBase = active.base[0] = 0x100000000ULL;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &first.gop);
  first.mode.SizeOfInfo--;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &active.gop);
  assert(!CanDescribeVbeMode());
  active.mode.SizeOfInfo--;
  assert(PrepareVbeDisplay() == EFI_UNSUPPORTED);
  assert(!CanDescribeVbeMode());
  count = 0;
}

static void test_console_splitter(void) {
  OUTPUT console, physical;
  UINT8 image[IMAGE_SIZE];
  setup(&console, 1280, 800, 1280);
  setup(&physical, 1280, 800, 1280);
  outputs[0] = gST->ConsoleOutHandle = &console;
  outputs[1] = &physical;
  count = 2;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &physical.gop);
  install(image, 0x9d000, VBE_RECORD_MODE);
  assert(state.Width == 1280 && state.Height == 800 && state.BytesPerScanLine == 5120);
  assert(state.Flags == 3);

  // The loader reprograms the output, leaving the console's copy unchanged.
  setup(&physical, 1024, 768, 1024);
  physical.info[0].PixelFormat = PixelRedGreenBlueReserved8BitPerColor;
  handoff();
  assert(state.Width == 1024 && state.Height == 768 && state.BytesPerScanLine == 4096);
  assert(state.Flags == 1 && console.info[0].HorizontalResolution == 1280);
  assert(state.VideoMem64K == 48);
  // Whatever happened to the record since the installation is put right.
  VBE_RECORD good = state;
  memset(&state, 0xa5, sizeof(state));
  handoff();
  assert(!memcmp(&state, &good, sizeof(state)));
  // Do not fall back to a valid-looking but stale splitter snapshot.
  physical.info[0].PixelsPerScanLine = 1;
  assert(PrepareVbeDisplay() == EFI_UNSUPPORTED);
  count = 0;
}

static void test_native_edid(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  UINT8 *block = image + IMAGE_SIZE - EDID_BLOCK_SIZE;
  UINT8 installed[IMAGE_SIZE];
  setup(&d, 1280, 720, 1280);
  gST->ConsoleOutHandle = &d;
  d.mode.MaxMode = 2;
  d.info[1] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = 1920, .VerticalResolution = 1080, .PixelsPerScanLine = 2048
  };
  d.base[1] = 0x90000000;
  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  edid[24] = BIT1;
  edid[54] = 1;
  edid[56] = 0x80;
  edid[58] = 0x70;
  edid[59] = 0x38;
  edid[61] = 0x40;
  edid[126] = 1;
  checksum();
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.changes == 1);
  install(image, 0xc0000, VBE_RECORD_MODE);
  assert(state.Width == 1920 && state.Height == 1080 && state.BytesPerScanLine == 8192);
  assert(state.LfbAddress == 0x90000000 && !memcmp(block, edid, 126));
  memcpy(installed, image, IMAGE_SIZE);
  assert(!block[126] && block[127] == (UINT8)(edid[127] + 1) && edid[126] == 1);

  // The boot manager selected a different physical surface before handoff.
  // The callback cannot query firmware protocols at this point.
  assert(set_mode(&d.gop, 0) == EFI_SUCCESS);
  EFI_BOOT_SERVICES *saved = gBS;
  gBS = NULL;
  handoff();
  assert(state.Width == 1280 && state.Height == 720 && state.BytesPerScanLine == 5120);
  assert(state.LfbAddress == 0x80000000 && state.VideoMem64K == 57);
  d.mode.FrameBufferBase = 0x100000000ULL;
  handoff();
  assert(no_modes() && !has_vga());
  // A withdrawn mode does not return if the handoff is signalled again.
  assert(set_mode(&d.gop, 0) == EFI_SUCCESS);
  handoff();
  assert(no_modes() && !memcmp(image, installed, IMAGE_SIZE));
  gBS = saved;

  // Invalid or unavailable EDID must not reuse a block or force a mode.
  edid[127]++;
  for (int i = 0; i < 4; i++) {
    if (i == 1) { edid[0] = 1; checksum(); }
    if (i == 2) { edid[0] = 0; checksum(); d.edid.SizeOfEdid = 127; }
    if (i == 3) d.edid.Edid = NULL;
    assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
    install(image, 0x9d000, VBE_RECORD_MODE);
    assert(state.Width == 1280 && state.Height == 720 && state.LfbAddress == 0x80000000);
    assert(!memcmp(block, (UINT8[128]){0}, 128));
  }

  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  d.failure = EFI_DEVICE_ERROR;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  install(image, 0x9d000, VBE_RECORD_MODE);
  assert(state.Width == 1280 && state.Height == 720);
  d.failure = EFI_SUCCESS;
  // A preferred mode can have an unrepresentable address after SetMode.
  d.info[2] = d.info[0];
  d.base[2] = d.base[0];
  d.mode.MaxMode = 3;
  assert(set_mode(&d.gop, 2) == EFI_SUCCESS);
  d.base[1] = 0x100000000ULL;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 2);
  d.base[1] = 0x90000000;
  assert(set_mode(&d.gop, 0) == EFI_SUCCESS);
  edid[71] = BIT7; // interlaced
  checksum();
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
}

static void test_switch(void) {
  OUTPUT d;
  setup(&d, 800, 600, 0);
  gST->ConsoleOutHandle = &d;
  d.mode.MaxMode = 3;
  d.info[1] = d.info[2] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = 1024, .VerticalResolution = 768, .PixelsPerScanLine = 1088
  };
  d.base[1] = 0x100000000ULL; // Valid QueryMode, invalid actual framebuffer.
  d.base[2] = 0x90000000;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(d.changes == 2 && d.mode.Mode == 2 && mDisplayInfo.FrameBufferBase == d.base[2]);
  d.info[2].PixelsPerScanLine = 0;
  d.info[0].HorizontalResolution = d.info[0].PixelsPerScanLine = 1280;
  d.info[0].VerticalResolution = 1024;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(d.mode.Mode == 0 && mDisplayInfo.HorizontalResolution == 1280);
  d.failure = EFI_DEVICE_ERROR;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(d.mode.Mode == 0 && mDisplayInfo.HorizontalResolution == 1280);
  d.mode.Info = NULL;
  assert(PrepareVbeDisplay() == EFI_NOT_FOUND);
  assert(!CanDescribeVbeMode());
}

// An output that firmware has left in mode 0, which VBE cannot describe.
// Mode 1 can be tried, but its framebuffer is known only afterwards.
static void setup_blt_only(OUTPUT *d, EFI_PHYSICAL_ADDRESS base) {
  setup(d, 1024, 768, 1024);
  d->mode.MaxMode = 2;
  d->info[1] = d->info[0];
  d->info[0].PixelFormat = PixelBltOnly;
  d->base[1] = base;
}

// Only the selected output may be in another mode than firmware had chosen,
// and only until it is restored.
static void test_restored_modes(void) {
  OUTPUT useless, high, linear;
  setup_blt_only(&useless, 0);
  setup_blt_only(&high, 0x100000000ULL);
  setup_blt_only(&linear, 0x80000000);
  outputs[0] = gST->ConsoleOutHandle = &useless;
  outputs[1] = &high;
  outputs[2] = &linear;

  // Nothing is usable.
  count = 1;
  assert(PrepareVbeDisplay() == EFI_UNSUPPORTED && !backup.Output);
  assert(useless.mode.Mode == 0 && useless.changes == 2);
  // The high output is the best one and stays in its usable mode.
  count = 2;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &high.gop);
  assert(useless.mode.Mode == 0 && high.mode.Mode == 1);
  RestoreGopMode(&backup);
  assert(high.mode.Mode == 0 && high.changes == 2);
  // It goes back to its mode when a better output turns up.
  count = 3;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &linear.gop);
  assert(useless.mode.Mode == 0 && high.mode.Mode == 0 && linear.mode.Mode == 1);
  RestoreGopMode(&backup);
  assert(linear.mode.Mode == 0 && linear.changes == 2);
  RestoreGopMode(&backup); // once
  assert(linear.changes == 2);

  // A mode that is usable as found is not set again, now or later.
  assert(set_mode(&linear.gop, 1) == EFI_SUCCESS);
  linear.changes = 0;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &linear.gop);
  RestoreGopMode(&backup);
  assert(!linear.changes && linear.mode.Mode == 1);
  // Neither is one that no switch has left.
  setup_blt_only(&useless, 0);
  useless.failure = EFI_DEVICE_ERROR;
  count = 1;
  assert(PrepareVbeDisplay() == EFI_UNSUPPORTED && useless.changes == 1);
  count = 0;
}

// The one free page of the window, if any. Then the requests seen and the
// pages that are allocated.
static EFI_PHYSICAL_ADDRESS free_low_page;
static unsigned page_requests, pages_held;

static EFI_STATUS EFIAPI allocate_page(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type, UINTN pages,
                                       EFI_PHYSICAL_ADDRESS *address) {
  assert(how == AllocateAddress && type == EfiReservedMemoryType && pages == 1);
  assert(*address >= 0x90000 && *address <= 0x9f000 && !(*address & 0xfff));
  // Top down, one page at a time.
  assert(*address == 0x9f000 - page_requests * 0x1000);
  page_requests++;
  if (*address != free_low_page) return EFI_NOT_FOUND;
  pages_held++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI free_page(EFI_PHYSICAL_ADDRESS address, UINTN pages) {
  assert(!"the handler page is never handed back here");
  return EFI_SUCCESS;
}

// Windows runs the handler on a copy of 0x90000-0x9FFFF. Its 16 pages are
// requested by address from the top. Without a free one the caller takes
// the video ROM fallback.
static void test_handler_page(void) {
  static const EFI_PHYSICAL_ADDRESS free_pages[] = { 0x9f000, 0x97000, 0x90000 };
  EFI_PHYSICAL_ADDRESS page;
  for (unsigned i = 0; i < 3; i++) {
    free_low_page = free_pages[i];
    page = page_requests = pages_held = 0;
    assert(ReserveHandlerPage(&page) == EFI_SUCCESS && page == free_low_page);
    assert(page_requests == (0x9f000 - free_low_page) / 0x1000 + 1 && pages_held == 1);
  }
  free_low_page = page_requests = pages_held = 0;
  assert(ReserveHandlerPage(&page) == EFI_NOT_FOUND && page_requests == 16 && !pages_held);
}

int main(void) {
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL input = { .Reset = reset_keys, .ReadKeyStroke = read_key };
  EFI_RUNTIME_SERVICES runtime = { .ResetSystem = reset_system };
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL console = {
    .OutputString = output, .SetAttribute = set_attribute, .ClearScreen = clear_screen
  };
  EFI_SYSTEM_TABLE system = { .ConIn = &input, .ConOut = &console, .RuntimeServices = &runtime };
  EFI_BOOT_SERVICES services = { .HandleProtocol = protocol, .LocateHandleBuffer = locate,
                                 .LocateProtocol = locate_protocol,
                                 .WaitForEvent = wait_key, .SetWatchdogTimer = set_watchdog,
                                 .AllocatePages = allocate_page, .FreePages = free_page };
  gST = &system;
  gBS = &services;
  test_layout(1024, 600, 1024, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_layout(1920, 1080, 2048, PixelRedGreenBlueReserved8BitPerColor, 0, 16);
  test_layout(1366, 768, 1408, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_layout(1024, 768, 1088, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  checksum();
  test_record_bytes();
  test_handler_page();
  test_vga_decoding();
  high = TRUE;
  test_vga_decoding();
  test_display_prompts();
  test_outputs();
  test_console_splitter();
  test_native_edid();
  test_switch();
  test_restored_modes();
  assert(!pools);
  puts("Passed GOP selection, display policy, VBE fallback, layout, stride, color and handler boundary checks.");
  return 0;
}
