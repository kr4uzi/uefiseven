// Exercise UefiMain on the host, including the no-display path through Launch.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UefiSeven.h"

static IVT_ENTRY ivt[256], original;
static const CHAR16 self[] = L"\\EFI\\Boot\\bootx64.efi";
static BOOLEAN owned, requested, rejected, probed, launched;
static BOOLEAN high_gop, handler_page, pci_probed;

// The allocation must still request physical zero. Redirect only the
// subsequent IVT dereference to an ordinary, sanitizer-checked host buffer.
static UINTN ivt_base(void) { return requested ? (UINTN)ivt : IVT_ADDRESS; }
#define IVT_ADDRESS ivt_base()
#include "UefiSeven.c"
#undef IVT_ADDRESS

EFI_GUID gEfiFileInfoGuid, gEfiLoadedImageProtocolGuid, gEfiSimpleFileSystemProtocolGuid;
EFI_GUID gEfiLegacyRegionProtocolGuid, gEfiLegacyRegion2ProtocolGuid;
EFI_GUID gEfiGraphicsOutputProtocolGuid, gEfiEdidActiveProtocolGuid;
EFI_GUID gEfiUgaDrawProtocolGuid, gEfiConsoleControlProtocolGuid, gEfiPciIoProtocolGuid;
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;

static EFI_STATUS EFIAPI allocate(EFI_ALLOCATE_TYPE how, EFI_MEMORY_TYPE type,
                                  UINTN pages, EFI_PHYSICAL_ADDRESS *address) {
  if (how == AllocateMaxAddress) {
    assert(high_gop && owned && !handler_page && type == EfiReservedMemoryType && pages == 1);
    *address = 0x9d000;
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
    assert(high_gop && handler_page && !launched && owned && pages == 1);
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
  if (guid == &gEfiPciIoProtocolGuid) {
    assert(high_gop && handler_page);
    pci_probed = TRUE;
    return EFI_NOT_FOUND;
  }
  assert(guid == &gEfiGraphicsOutputProtocolGuid);
  probed = TRUE;
  return EFI_NOT_FOUND;
}

EFI_STATUS __wrap_Launch(CHAR16 *path, VOID (*wait)(BOOLEAN)) {
  const CHAR16 expected[] = L"\\EFI\\Boot\\bootx64.original.efi";
  assert(memcmp(path, expected, sizeof(expected)) == 0);
  assert(requested && !launched && owned == !rejected && !handler_page);
  assert(pci_probed == high_gop);
  assert(probed == (owned && original.Segment == 0));
  assert(memcmp(&ivt[0x10], &original, sizeof(original)) == 0);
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
  static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION info = {
    .HorizontalResolution = 1024, .VerticalResolution = 768, .PixelsPerScanLine = 1024
  };
  static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode = {
    .Info = &info, .MaxMode = 1, .SizeOfInfo = sizeof(info),
    .FrameBufferBase = 0x100000000ULL, .FrameBufferSize = 1024 * 768 * 4
  };
  static EFI_GRAPHICS_OUTPUT_PROTOCOL gop = { .Mode = &mode };
  static EFI_LOADED_IMAGE_PROTOCOL image;
  static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs = { .OpenVolume = open_volume };
  if (high_gop && guid == &gEfiGraphicsOutputProtocolGuid) *out = &gop;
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
                                 .HandleProtocol = protocol, .LocateHandleBuffer = locate };
  gBS = &services;
  gST = &system;
  rejected = deny;
  requested = probed = pci_probed = launched = FALSE;
  original = ivt[0x10] = (IVT_ENTRY){ .Segment = segment };
  assert(UefiMain(&system, &system) == EFI_ABORTED);
  assert(launched && !owned && memcmp(&ivt[0x10], &original, sizeof(original)) == 0);
}

int main(void) {
  check(FALSE, 0);      // VBE failed. Keep the page until Launch returns.
  check(FALSE, 0x9000); // Keep the existing handler and release only our page.
  check(TRUE, 0);       // An empty vector does not imply ownership.
  check(TRUE, 0x9000);  // Preserve the firmware-owned page and its handler.
  high_gop = TRUE;
  check(FALSE, 0);      // High GOP without a VGA decoder. Release only the unused handler.
  puts("Passed page-zero ownership and INT 10h preservation at handoff.");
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
BOOLEAN EFIAPI IsMtrrSupported(VOID) { abort(); }
RETURN_STATUS EFIAPI MtrrSetMemoryAttribute(PHYSICAL_ADDRESS a, UINT64 n, MTRR_MEMORY_CACHE_TYPE t) { abort(); }
UINTN EFIAPI UnicodeVSPrint(CHAR16 *b, UINTN n, CONST CHAR16 *s, VA_LIST args) { return 0; }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { abort(); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) {
  UINTN n = 0;
  while (p[n]) n++;
  return n;
}
UINTN EFIAPI AsciiPrint(CONST CHAR8 *s, ...) { abort(); }
UINTN EFIAPI Print(CONST CHAR16 *s, ...) { abort(); }
UINTN EFIAPI AsciiSPrint(CHAR8 *b, UINTN n, CONST CHAR8 *s, ...) { abort(); }
