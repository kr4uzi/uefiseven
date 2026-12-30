// Run the firmware display selection and VBE table builder without a physical ROM.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"
#include "Display.h"
#include <Protocol/EdidActive.h>
#include "Filesystem.h"

EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;
EFI_GUID gEfiGraphicsOutputProtocolGuid;
EFI_GUID gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiUgaDrawProtocolGuid;
EFI_GUID gEfiConsoleControlProtocolGuid;

VOID *EFIAPI AllocatePool(UINTN n) { return malloc(n); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI CopyMem(VOID *d, CONST VOID *s, UINTN n) { return memcpy(d, s, n); }
VOID *EFIAPI ZeroMem(VOID *d, UINTN n) { return memset(d, 0, n); }
// No output or firmware services are expected while formatting the tables.
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { abort(); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) { abort(); }
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) { abort(); }
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
UINTN EFIAPI AsciiSPrint(CHAR8 *b, UINTN n, CONST CHAR8 *s, ...) { abort(); }
UINTN EFIAPI UnicodeVSPrint(CHAR16 *b, UINTN n, CONST CHAR16 *s, VA_LIST args) { abort(); }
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

static EFI_HANDLE outputs[3];
static UINTN count;
static UINT8 edid[128];

static EFI_STATUS EFIAPI protocol(EFI_HANDLE handle, EFI_GUID *guid, VOID **out) {
  OUTPUT *display = handle;
  if (guid == &gEfiGraphicsOutputProtocolGuid) *out = &display->gop;
  else if (guid == &gEfiEdidActiveProtocolGuid && display->edid.Edid) *out = &display->edid;
  else return EFI_UNSUPPORTED;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key,
                                UINTN *n, EFI_HANDLE **handles) {
  assert(type == ByProtocol && guid == &gEfiGraphicsOutputProtocolGuid);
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

static void test_layout(UINT32 width, UINT32 height, UINT32 pitch, UINT32 x, UINT32 y,
                        EFI_GRAPHICS_PIXEL_FORMAT format, UINT8 red, UINT8 blue) {
  OUTPUT d;
  setup(&d, width, height, pitch);
  d.info[0].PixelFormat = format;
  gST->ConsoleOutHandle = &d;
  // Include the exact startup path that previously overwrote Mode and Info.
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(d.changes == 0);
  assert(d.mode.Info->HorizontalResolution == width && d.mode.Info->VerticalResolution == height);
  assert(d.mode.FrameBufferSize == pitch * height * 4);
  assert(mDisplayInfo.HorizontalResolution == width && mDisplayInfo.VerticalResolution == height);
  _Alignas(16) UINT8 image[528];
  EFI_PHYSICAL_ADDRESS end;
  memset(image, 0x90, sizeof(image));
  assert(ShimVesaInformation((UINTN)image, &end) == EFI_SUCCESS);
  assert(end == (UINTN)image + 512);
  assert(memcmp(image, "VESA", 4) == 0);
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
  assert(mode->Width == 1024 && mode->Height == 768);
  assert(mode->BytesPerScanLine == pitch * 4 && mode->BytesPerScanLineLinear == pitch * 4);
  assert(mode->RedMaskPosLinear == red && mode->BlueMaskPosLinear == blue);
  assert(mode->LfbAddress == 0x80000000 + (y * pitch + x) * 4);
  for (UINTN i = 0; i < sizeof(mode->Reserved); i++) assert(mode->Reserved[i] == 0);
  for (UINTN i = 512; i < sizeof(image); i++) assert(image[i] == 0x90);

  // A firmware mode change between preparation and handoff invalidates the snapshot.
  d.mode.FrameBufferBase = 0x100000000ULL;
  memset(image, 0x90, sizeof(image));
  assert(ShimVesaInformation((UINTN)image, &end) == EFI_UNSUPPORTED);
  assert(image[0] == 0x90);
}

static void test_outputs(void) {
  OUTPUT console, first, active;
  setup(&console, 1920, 1080, 1920);
  setup(&first, 1024, 768, 1024);
  setup(&active, 1366, 768, 1408);
  active.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  outputs[0] = gST->ConsoleOutHandle = &console;
  outputs[1] = &first;
  outputs[2] = &active;
  count = 3;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &console.gop && !first.queries && !active.queries);

  console.info[0].PixelFormat = PixelBltOnly;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &active.gop && active.queries && !console.changes);
  active.mode.FrameBufferBase = active.base[0] = 0x100000000ULL;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(mDisplayInfo.GOP == &first.gop);
  first.mode.SizeOfInfo--;
  assert(PrepareVbeDisplay(1024, 768) == EFI_UNSUPPORTED);
  assert(!CanDescribeVbeMode(1024, 768));
  count = 0;
}

static void test_switch(void) {
  OUTPUT d;
  setup(&d, 800, 600, 800);
  gST->ConsoleOutHandle = &d;
  d.mode.MaxMode = 3;
  d.info[1] = d.info[2] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = 1024, .VerticalResolution = 768, .PixelsPerScanLine = 1088
  };
  d.base[1] = 0x100000000ULL; // Valid QueryMode, invalid actual framebuffer.
  d.base[2] = 0x90000000;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(d.changes == 2 && d.mode.Mode == 2 && mDisplayInfo.FrameBufferBase == d.base[2]);
  d.info[2].PixelsPerScanLine = 0;
  d.info[0].HorizontalResolution = d.info[0].PixelsPerScanLine = 1280;
  d.info[0].VerticalResolution = 1024;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(d.mode.Mode == 0 && mDisplayInfo.HorizontalResolution == 1280);
  d.failure = EFI_DEVICE_ERROR;
  assert(PrepareVbeDisplay(1024, 768) == EFI_SUCCESS);
  assert(d.mode.Mode == 0 && mDisplayInfo.HorizontalResolution == 1280);
  d.mode.Info = NULL;
  assert(PrepareVbeDisplay(1024, 768) == EFI_NOT_FOUND);
  assert(!CanDescribeVbeMode(1024, 768));
}

int main(void) {
  EFI_SYSTEM_TABLE system = {0};
  EFI_BOOT_SERVICES services = { .HandleProtocol = protocol, .LocateHandleBuffer = locate };
  gST = &system;
  gBS = &services;
  test_layout(1920, 1080, 2048, 448, 156, PixelRedGreenBlueReserved8BitPerColor, 0, 16);
  test_layout(1366, 768, 1408, 171, 0, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_layout(1024, 768, 1088, 0, 0, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_outputs();
  test_switch();
  puts("Passed GOP selection, VBE fallback, layout, stride, color and handler boundary checks.");
  return 0;
}
