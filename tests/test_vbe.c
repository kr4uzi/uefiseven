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

extern FRAMEBUFFER_ABOVE_4G mFramebufferAbove4g;
extern VIDEO_PLAN mVideoPlan;
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiPciIoProtocolGuid;
EFI_GUID gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiUgaDrawProtocolGuid;
EFI_GUID gEfiConsoleControlProtocolGuid;

VOID *EFIAPI AllocatePool(UINTN n) { return malloc(n); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI CopyMem(VOID *d, CONST VOID *s, UINTN n) { return memcpy(d, s, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
VOID *EFIAPI ZeroMem(VOID *d, UINTN n) { return memset(d, 0, n); }
INTN EFIAPI AsciiStrCmp(CONST CHAR8 *a, CONST CHAR8 *b) { return strcmp(a, b); }
// The only message is the prompt for a high framebuffer. Without a console
// it is formatted and dropped.
static const CHAR16 *prompt;
static unsigned prompts;
UINTN EFIAPI UnicodeVSPrint(CHAR16 *b, UINTN n, CONST CHAR16 *s, VA_LIST args) {
  assert(!memcmp(s, L"%s", sizeof(L"%s")));
  prompt = VA_ARG(args, CONST CHAR16 *);
  prompts++;
  *b = 0;
  return 0;
}
// No other output or firmware services are expected while formatting the tables.
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { abort(); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) { abort(); }
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) { abort(); }
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
UINTN EFIAPI AsciiSPrint(CHAR8 *b, UINTN n, CONST CHAR8 *s, ...) { abort(); }
EFI_STATUS WriteLogEntry(EFI_FILE_HANDLE h, CHAR8 *message) { abort(); }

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
static unsigned pci_lookups;
static EFI_STATUS pci_status;

static EFI_STATUS EFIAPI read_pci(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_WIDTH width,
                                  UINT32 offset, UINTN count, VOID *buffer) {
  assert(offset == 0 && width == EfiPciIoWidthUint32 && count * 4 == sizeof(PCI_TYPE00));
  if (!EFI_ERROR(pci_status)) memcpy(buffer, &devices[io - pci], sizeof(PCI_TYPE00));
  return pci_status;
}

static UINT64 vga_attributes;
static EFI_STATUS attributes_status, bar_status;
static EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR bar;

static EFI_STATUS EFIAPI attributes(EFI_PCI_IO_PROTOCOL *io, EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION op,
                                    UINT64 mask, UINT64 *result) {
  assert(op == EfiPciIoAttributeOperationGet && !mask && result);
  *result = vga_attributes;
  return attributes_status;
}

static EFI_STATUS EFIAPI get_bar(EFI_PCI_IO_PROTOCOL *io, UINT8 index, UINT64 *supports, VOID **resources) {
  assert(index < 6 && resources);
  if (index != 2) return EFI_UNSUPPORTED;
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
    pci_lookups++;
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
  assert(BuildVbeImage(image, sizeof(image), 0x9d000, VideoLinear) == EFI_SUCCESS);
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
  UINT8 other[IMAGE_SIZE];
  assert(BuildVbeImage(other, IMAGE_SIZE, 0x9d000, VideoNone) == EFI_SUCCESS);
  assert(!memcmp(image, other, IMAGE_SIZE));

  VBE_RECORD record;
  BuildVbeRecord(&record, VideoLinear);
  assert(record.Width == width && record.Height == height && record.BytesPerScanLine == pitch * 4);
  assert(record.LfbAddress == 0x80000000 && record.VideoMem64K == (pitch * height * 4 - 1) / 65536 + 1);
  assert(record.Flags == (blue ? 1 : 3) && red + blue == 16);

  assert(BuildVbeImage(image, IMAGE_SIZE - 1, 0xc0000, VideoLinear) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0001, VideoLinear) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xffff0, VideoLinear) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0, VideoLinear) == EFI_INVALID_PARAMETER);

  // A firmware mode change between preparation and handoff invalidates the snapshot.
  d.mode.FrameBufferBase = 0x100000000ULL;
  memset(image, 0x90, sizeof(image));
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0000, VideoLinear) == EFI_UNSUPPORTED);
  assert(image[0] == 0x90);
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
  BuildVbeRecord(&record, VideoLinear);
  assert(!memcmp(&record, "\x22\x11\x44\x33\x64\x55\xaa\x99\x88\x77\xcc\xbb\x03\x00\x00\x2b", 16));
  mDisplayInfo.PixelFormat = PixelRedGreenBlueReserved8BitPerColor;
  mDisplayInfo.FrameBufferSize = MAX_UINT32;  // more than the field can say
  BuildVbeRecord(&record, VideoLinear);
  assert(!memcmp(&record, "\x22\x11\x44\x33\x64\x55\xaa\x99\x88\x77\xff\xff\x01\x00\x00\xb6", 16));
  mDisplayInfo.FrameBufferSize = 0x10000;
  BuildVbeRecord(&record, VideoLinear);
  assert(record.VideoMem64K == 1);
  mDisplayInfo.FrameBufferSize++;
  BuildVbeRecord(&record, VideoLinear);
  assert(record.VideoMem64K == 2);
  // Nothing of the display is left without the linear mode.
  memset(&record, 0xa5, sizeof(record));
  BuildVbeRecord(&record, VideoMode12h);
  assert(!memcmp(&record, "\0\0\0\0\0\0\0\0\0\0\0\0\x04\0\0\x56", 16));
  memset(&record, 0xa5, sizeof(record));
  BuildVbeRecord(&record, VideoNone);
  assert(!memcmp(&record, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\x5a", 16));
}

// Scripted keyboard. Reading past the script means an unexpected prompt.
static const char *keys;
static unsigned shutdowns;
static jmp_buf powered_off;

static EFI_STATUS EFIAPI reset_keys(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in, BOOLEAN extended) { return EFI_SUCCESS; }
static EFI_STATUS EFIAPI wait_key(UINTN n, EFI_EVENT *events, UINTN *index) { return EFI_SUCCESS; }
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

static VIDEO_PLAN plan(const char *script) {
  VIDEO_PLAN result;
  keys = script;
  assert(PlanVideo(&result) == EFI_SUCCESS && !*keys);
  return result;
}

// The record as the installation writes it and the handoff updates it.
static VBE_RECORD state;

static BOOLEAN intact(void) {
  UINT8 sum = 0;
  for (unsigned i = 0; i < sizeof(state); i++) sum += ((UINT8 *)&state)[i];
  return sum == 0x5a && !state.Reserved[0] && !state.Reserved[1];
}

static void install(UINT8 *image, EFI_PHYSICAL_ADDRESS target, VIDEO_PLAN decided) {
  mVideoPlan = decided;
  assert(BuildVbeImage(image, IMAGE_SIZE, target, decided) == EFI_SUCCESS);
  BuildVbeRecord(&state, decided);
  assert(intact());
}

// ExitBootServices. The image is not passed and so cannot change.
static void handoff(void) {
  RefreshVbeRecord(NULL, &state);
  assert(intact());
}

static BOOLEAN is_armed(void) { return (state.Flags & 4) != 0; }

// Whether the installation that asks nobody arms mode 12h.
static UINT8 armed(UINT8 *image) {
  install(image, 0x9d000, plan(""));
  return is_armed();
}

static BOOLEAN contains(const CHAR16 *text, const char *words) {
  for (; *text; text++) {
    size_t i = 0;
    while (words[i] && text[i] == (CHAR16)words[i]) i++;
    if (!words[i]) return TRUE;
  }
  return FALSE;
}

// A record without the linear mode, which also names no framebuffer.
static BOOLEAN no_modes(void) {
  return !(state.Flags & ~4) && !memcmp(&state, (UINT8[12]){0}, 12);
}

static void test_policy(void) {
  for (int vga = 0; vga < 2; vga++) {
    for (int choice = FramebufferPrompt; choice <= FramebufferContinue; choice++) {
      assert(DecideVideo(TRUE, vga, choice) == VideoLinear);
      assert(DecideVideo(FALSE, TRUE, choice) == VideoMode12h);
    }
  }
  assert(DecideVideo(FALSE, FALSE, FramebufferPrompt) == VideoAsk);
  assert(DecideVideo(FALSE, FALSE, FramebufferContinue) == VideoNone);
  assert(ParseFramebufferAbove4g("continue") == FramebufferContinue);
  const char *other[] = { NULL, "", "prompt", "Continue", "continue1", "relocate", "1" };
  for (unsigned i = 0; i < sizeof(other) / sizeof(*other); i++) {
    assert(ParseFramebufferAbove4g(other[i]) == FramebufferPrompt);
  }
}

// Mode 12h needs a high framebuffer and one unambiguous
// PCI VGA device with routed legacy ranges. No adapter is known by its ID.
static void test_vga_decoding(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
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
  // A usable linear mode leaves mode 12h and the PCI bus alone, whatever is installed.
  pci_lookups = 0;
  assert(plan("") == VideoLinear && !armed(image) && !pci_lookups);
  assert(state.LfbAddress == 0x80100000 && state.Flags == 3);
  // The same card with its framebuffer above 4 GiB. A card that fails a
  // check below gets no modes and no prompt.
  mFramebufferAbove4g = FramebufferContinue;
  bar.AddrRangeMin += 0x100000000ULL;
  d.mode.FrameBufferBase += 0x100000000ULL;
  assert(plan("") == VideoMode12h && pci_lookups == 1);
  assert(armed(image) == 1 && no_modes());
  devices[0].Hdr.VendorId = devices[0].Hdr.DeviceId = 0xabcd; // No ID is special.
  assert(armed(image) == 1);
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(!armed(image) && no_modes());
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_IO_16;
  assert(!armed(image));
  vga_attributes |= EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(armed(image) == 1);
  handoff();
  assert(is_armed()); // Padded GOP surfaces are fine.
  // A loader can switch to a 24-bit pixel mask. Keep the verified VGA
  // route for a later stop.
  d.info[0].PixelFormat = PixelBitMask;
  handoff();
  assert(is_armed() && no_modes());
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  assert(armed(image) == 1);
  d.info[0].PixelFormat = PixelBltOnly;
  handoff();
  assert(!is_armed());
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  assert(armed(image) == 1);
  d.mode.FrameBufferSize++;
  handoff();
  assert(!is_armed()); // Loader's surface now exceeds the selected BAR.
  d.mode.FrameBufferSize--;
  attributes_status = EFI_DEVICE_ERROR;
  assert(!armed(image));
  attributes_status = EFI_SUCCESS;
  bar_status = EFI_OUT_OF_RESOURCES;
  assert(!armed(image));
  bar_status = EFI_SUCCESS;
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_IO;
  assert(!armed(image));
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_MEM;
  bar.AddrLen--; // Last byte of the padded framebuffer lies outside the BAR.
  assert(!armed(image));
  bar.AddrLen++;
  devices[0].Hdr.Command = 1;
  assert(!armed(image));
  devices[0].Hdr.Command = 2; // No I/O decoding.
  assert(!armed(image));
  devices[0].Hdr.Command = 3;
  devices[0].Hdr.ClassCode[1] = 0x80; // Display controller without VGA ports.
  assert(!armed(image));
  devices[0].Hdr.ClassCode[1] = 0;
  pci_status = EFI_DEVICE_ERROR;
  assert(!armed(image));
  pci_status = EFI_SUCCESS;
  devices[1] = devices[0];
  pci_count = 2;
  assert(!armed(image)); // Ambiguous legacy port routing.
  devices[1].Hdr.ClassCode[2] = 0;
  devices[1].Hdr.ClassCode[1] = 1;
  assert(!armed(image)); // PCI legacy VGA decoder.
  devices[1].Hdr.Command = 2;
  assert(armed(image) == 1); // A second device that decodes no ports.
  pci_count = 1;
  assert(armed(image) == 1);
  d.mode.FrameBufferBase += 0x10000000;
  handoff();
  assert(!is_armed() && !armed(image));
  mFramebufferAbove4g = FramebufferPrompt;
  pci_count = 0;
}

static void test_high_framebuffer(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  UINT8 *block = image + IMAGE_SIZE - EDID_BLOCK_SIZE;
  VIDEO_PLAN unused;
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
  d.mode.FrameBufferBase = d.base[0] = bar.AddrRangeMin;
  d.mode.MaxMode = 2;
  d.info[1] = d.info[0];
  d.info[1].HorizontalResolution = d.info[1].PixelsPerScanLine = 1024;
  d.base[1] = d.base[0];
  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  assert(!CanDescribeVbeMode() && GopFrameFits(MAX_UINT64));
  assert(mFramebufferAbove4g == FramebufferPrompt && !prompts);

  // A VGA compatible card gets mode 12h without a question. Never advertise 0x02000000.
  assert(armed(image) == 1 && no_modes() && !prompts);
  // A planned linear mode is not built from a surface that is high by now.
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000, VideoLinear) == EFI_UNSUPPORTED);
  assert(armed(image) == 1);
  assert(set_mode(&d.gop, 1) == EFI_SUCCESS);
  handoff();
  assert(is_armed() && no_modes());
  d.mode.FrameBufferBase += 0x100000000ULL; // Same low bits, different adapter address.
  handoff();
  assert(!is_armed());
  d.mode.FrameBufferBase = 0x02000000; // The plan stands. Nothing is advertised at handoff.
  handoff();
  assert(no_modes());
  // A 64-bit BAR can still be assigned below 4 GiB. Prefer linear VBE alone.
  bar.AddrRangeMin = 0x02000000;
  assert(!armed(image) && !prompts);
  assert(state.LfbAddress == 0x02000000);
  bar.AddrRangeMin = d.mode.FrameBufferBase = d.base[0];

  // No VGA compatible card. Shutting down installs nothing.
  devices[0].Hdr.ClassCode[1] = 0x80;
  if (!setjmp(powered_off)) {
    keys = "xS";
    PlanVideo(&unused);
    abort();
  }
  assert(prompts == 1 && shutdowns == 1 && !*keys);
  assert(contains(prompt, "memory address above\n4 GiB") && contains(prompt, "not the amount of RAM or video memory"));
  assert(contains(prompt, "\"Above 4G Decoding\"") && contains(prompt, "\"Above 4G MMIO\""));
  assert(contains(prompt, "  S  Shut down") && contains(prompt, "  C  Continue"));
  assert(contains(prompt, "framebuffer_above_4g=continue"));
  // Continuing offers no modes and keeps mode 12h off.
  assert(plan("\rvc") == VideoNone && prompts == 2 && shutdowns == 1);
  install(image, 0x9d000, VideoNone);
  assert(!is_armed() && no_modes() && !memcmp(block, edid, 126));
  assert(((VBE_INFO_BASE *)image)->ModeListAddress >> 16 == 0x9d00);
  assert(!memcmp(image + 0x214, INT10H_HANDLER + 0x214, IMAGE_SIZE - 0x214 - EDID_BLOCK_SIZE));
  // The record arms mode 12h for a VGA compatible card, wherever the
  // handler is.
  devices[0].Hdr.ClassCode[1] = 0;
  install(image, 0xc0000, plan(""));
  assert(is_armed() && ((VBE_INFO_BASE *)image)->ModeListAddress >> 16 == 0xc000);
  // Only there is the record at 0040:00F0.
  assert(!memcmp(image + 0x210, "\xf0\x00\x40\x00", 4) && !memcmp(image + 0x200, (UINT8[16]){0}, 16));
  install(image, 0xc0000, VideoNone);
  assert(!is_armed() && no_modes());
  bar.AddrLen = MAX_UINT64; // The range would wrap.
  assert(plan("c") == VideoNone && prompts == 3);
  // The ini setting answers in advance.
  mFramebufferAbove4g = ParseFramebufferAbove4g("continue");
  assert(!armed(image) && no_modes() && prompts == 3);
  handoff();
  assert(!is_armed() && no_modes());
  mFramebufferAbove4g = ParseFramebufferAbove4g("relocate");
  assert(plan("c") == VideoNone && prompts == 4 && shutdowns == 1);
  // A surface that wraps the address space is not a high framebuffer.
  d.mode.FrameBufferBase = MAX_UINT64 - 1;
  assert(PlanVideo(&unused) == EFI_UNSUPPORTED && prompts == 4);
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
  install(image, 0x9d000, VideoLinear);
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
  install(image, 0xc0000, VideoLinear);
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
  assert(no_modes() && !is_armed());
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
    install(image, 0x9d000, VideoLinear);
    assert(state.Width == 1280 && state.Height == 720 && state.LfbAddress == 0x80000000);
    assert(!memcmp(block, (UINT8[128]){0}, 128));
  }

  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  d.failure = EFI_DEVICE_ERROR;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  install(image, 0x9d000, VideoLinear);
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
  EFI_SYSTEM_TABLE system = { .ConIn = &input, .RuntimeServices = &runtime };
  EFI_BOOT_SERVICES services = { .HandleProtocol = protocol, .LocateHandleBuffer = locate,
                                 .WaitForEvent = wait_key,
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
  test_policy();
  test_vga_decoding();
  test_high_framebuffer();
  test_outputs();
  test_console_splitter();
  test_native_edid();
  test_switch();
  puts("Passed GOP selection, display policy, VBE fallback, layout, stride, color and handler boundary checks.");
  return 0;
}
