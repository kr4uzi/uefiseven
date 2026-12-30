// Exercise the firmware's table builder in a host buffer, without a physical ROM.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"
#include "Display.h"
#include "Filesystem.h"

EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;
EFI_GUID gEfiGraphicsOutputProtocolGuid;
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

static void test_layout(EFI_GRAPHICS_PIXEL_FORMAT format, UINT8 red, UINT8 blue) {
  _Alignas(16) UINT8 image[528];
  EFI_PHYSICAL_ADDRESS end;
  memset(image, 0x90, sizeof(image));
  mDisplayInfo = (DISPLAY_INFO){
    .Initialized = TRUE, .AdapterFound = TRUE, .Protocol = GOP,
    .HorizontalResolution = 1920, .VerticalResolution = 1080, .PixelFormat = format,
    .PixelsPerScanLine = 2048, .FrameBufferBase = 0x80000000, .FrameBufferSize = 2048 * 1080 * 4
  };
  assert(ShimVesaInformation((UINTN)image, &end) == EFI_SUCCESS);
  assert(end == (UINTN)image + 512);
  assert(memcmp(image, "VESA", 4) == 0);
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
  assert(mode->Width == 1024 && mode->Height == 768);
  assert(mode->BytesPerScanLine == 8192 && mode->BytesPerScanLineLinear == 8192);
  assert(mode->RedMaskPosLinear == red && mode->BlueMaskPosLinear == blue);
  // The active display has 128 padding pixels on each scanline.
  assert(mode->LfbAddress == 0x80000000 + 156 * 8192 + 448 * 4);
  for (UINTN i = 0; i < sizeof(mode->Reserved); i++) assert(mode->Reserved[i] == 0);
  for (UINTN i = 512; i < sizeof(image); i++) assert(image[i] == 0x90);
  mDisplayInfo.FrameBufferBase = 0x100000000ULL;
  assert(ShimVesaInformation((UINTN)image, &end) == EFI_UNSUPPORTED);
}

int main(void) {
  test_layout(PixelRedGreenBlueReserved8BitPerColor, 0, 16);
  test_layout(PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  puts("Passed VBE layout, stride, color, address and handler boundary checks.");
  return 0;
}
