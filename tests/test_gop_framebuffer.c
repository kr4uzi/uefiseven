// Host regression for the production GOP selection, PCI resource checks and SSDT patch.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef NULL
#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Pci22.h>
#include <Protocol/PciIo.h>
#include "Display.h"
#include "WinPeGop.h"

#define BYTES (800U * 600U * 4U)
static EFI_SYSTEM_TABLE systemTable;
static EFI_BOOT_SERVICES boot;
EFI_SYSTEM_TABLE *gST = &systemTable;
EFI_BOOT_SERVICES *gBS = &boot;
EFI_GUID gEfiPciIoProtocolGuid, gEfiGraphicsOutputProtocolGuid, gEfiAcpiTableProtocolGuid, gEfiAcpi20TableGuid;
DISPLAY_INFO mDisplayInfo;

static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION modeInfo[2];
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode;
static EFI_GRAPHICS_OUTPUT_PROTOCOL gop;
static EFI_PCI_IO_PROTOCOL pci;
static EFI_ACPI_TABLE_PROTOCOL acpi;
static PCI_TYPE00 config;
static EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR resource;
static UINT8 selectedBar;
static BOOLEAN duplicate;
static EFI_PHYSICAL_ADDRESS expected;
static unsigned installations;
static unsigned fills;
static UINT32 expectedBytes;
static EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER rsdp;
static EFI_ACPI_DESCRIPTION_HEADER dsdt;
static EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE fadt;
static struct {
  EFI_ACPI_DESCRIPTION_HEADER header;
  UINT8 entry[8];
} xsdt;
static const char *output;

VOID *EFIAPI AllocatePool(UINTN n) { return malloc(n); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI ZeroMem(VOID *p, UINTN n) { return memset(p, 0, n); }
VOID *EFIAPI CopyMem(VOID *p, CONST VOID *s, UINTN n) { return memcpy(p, s, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
UINT16 EFIAPI ReadUnaligned16(CONST UINT16 *p) { UINT16 n; memcpy(&n, p, 2); return n; }
UINT32 EFIAPI ReadUnaligned32(CONST UINT32 *p) { UINT32 n; memcpy(&n, p, 4); return n; }
UINT64 EFIAPI ReadUnaligned64(CONST UINT64 *p) { UINT64 n; memcpy(&n, p, 8); return n; }
UINT32 EFIAPI WriteUnaligned32(UINT32 *p, UINT32 n) { memcpy(p, &n, 4); return n; }
UINT64 EFIAPI WriteUnaligned64(UINT64 *p, UINT64 n) { memcpy(p, &n, 8); return n; }
UINT8 EFIAPI CalculateCheckSum8(CONST UINT8 *p, UINTN n) {
  UINT8 sum = 0;
  while (n--) sum -= *p++;
  return sum;
}

VOID EFIAPI PrintFuncNameMessage(CONST BOOLEAN error, CONST CHAR8 *func, CONST CHAR16 *format, ...) {
  (void)error; (void)func; (void)format;
}

EFI_STATUS EFIAPI EfiGetSystemConfigurationTable(EFI_GUID *guid, VOID **table) {
  assert(guid == &gEfiAcpi20TableGuid);
  *table = &rsdp;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI locate(EFI_LOCATE_SEARCH_TYPE type, EFI_GUID *guid, VOID *key,
                                UINTN *count, EFI_HANDLE **handles) {
  assert(type == ByProtocol);
  *count = 1;
  *handles = AllocatePool(sizeof(**handles));
  if (guid == &gEfiPciIoProtocolGuid) **handles = &pci;
  else { assert(guid == &gEfiGraphicsOutputProtocolGuid); **handles = &gop; }
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI handle(EFI_HANDLE h, EFI_GUID *guid, VOID **out) {
  if ((h == &pci && guid == &gEfiPciIoProtocolGuid) ||
      (h == &gop && guid == &gEfiGraphicsOutputProtocolGuid)) {
    *out = h;
    return EFI_SUCCESS;
  }
  return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI protocol(EFI_GUID *guid, VOID *key, VOID **out) {
  assert(guid == &gEfiAcpiTableProtocolGuid);
  *out = &acpi;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_config(EFI_PCI_IO_PROTOCOL *p, EFI_PCI_IO_PROTOCOL_WIDTH width,
                                    UINT32 offset, UINTN count, VOID *buf) {
  assert(p == &pci && width == EfiPciIoWidthUint32 && offset == 0 && count == sizeof(config)/4);
  memcpy(buf, &config, sizeof(config));
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI get_bar(EFI_PCI_IO_PROTOCOL *p, UINT8 bar, UINT64 *flags, VOID **out) {
  assert(p == &pci && flags == NULL);
  if (bar != selectedBar && !(duplicate && bar == selectedBar + 1)) return EFI_UNSUPPORTED;
  *out = malloc(sizeof(resource));
  memcpy(*out, &resource, sizeof(resource));
  return EFI_SUCCESS;
}
// No query or mode switch is allowed in the experimental selection path.
static EFI_STATUS EFIAPI query(EFI_GRAPHICS_OUTPUT_PROTOCOL *g, UINT32 i, UINTN *size,
                              EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info) {
  (void)g; (void)i; (void)size; (void)info;
  assert(!"Unexpected GOP QueryMode");
  return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI set(EFI_GRAPHICS_OUTPUT_PROTOCOL *g, UINT32 i) {
  (void)g; (void)i;
  assert(!"Unexpected GOP SetMode");
  return EFI_UNSUPPORTED;
}
static EFI_STATUS EFIAPI blt(EFI_GRAPHICS_OUTPUT_PROTOCOL *g, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *p,
                            EFI_GRAPHICS_OUTPUT_BLT_OPERATION op, UINTN sx, UINTN sy, UINTN dx,
                            UINTN dy, UINTN w, UINTN h, UINTN delta) {
  assert(g == &gop && op == EfiBltVideoFill && p->Red == 0 && p->Green == 0 && p->Blue == 0);
  assert(!sx && !sy && !dx && !dy && !delta);
  assert(w == mode.Info->HorizontalResolution && h == mode.Info->VerticalResolution);
  fills++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI install(EFI_ACPI_TABLE_PROTOCOL *p, VOID *table, UINTN size, UINTN *key) {
  assert(p == &acpi);
  EFI_ACPI_DESCRIPTION_HEADER *h = table;
  assert(h->Length == size && CalculateCheckSum8(table, size) == 0);
  unsigned matches = 0;
  for (UINTN i = sizeof(*h); i + sizeof(resource) <= size; i++) {
    EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR r;
    memcpy(&r, (UINT8*)table + i, sizeof(r));
    if (r.Desc == ACPI_ADDRESS_SPACE_DESCRIPTOR && r.Len == sizeof(r)-3 &&
        r.ResType == ACPI_ADDRESS_SPACE_TYPE_MEM && r.AddrLen == expectedBytes) {
      assert(r.AddrRangeMin == expected && r.AddrRangeMax == expected + expectedBytes - 1);
      matches++;
    }
  }
  assert(matches == 1);
  matches = 0;
  static const char magic[8] = {'U','7','F','B','v','2',0,0};
  for (UINTN i = sizeof(*h); i + 24 <= size; i++) {
    UINT8 *p = (UINT8*)table + i;
    if (!memcmp(p, magic, sizeof(magic))) {
      assert(ReadUnaligned32((UINT32*)(p+8)) == mode.Info->HorizontalResolution);
      assert(ReadUnaligned32((UINT32*)(p+12)) == mode.Info->VerticalResolution);
      assert(ReadUnaligned32((UINT32*)(p+16)) == mode.Info->PixelsPerScanLine);
      assert(ReadUnaligned32((UINT32*)(p+20)) == mode.Info->PixelFormat);
      matches++;
    }
  }
  assert(matches == 1);
  *key = ++installations;
  if (output != NULL) {
    FILE *f = fopen(output, "wb");
    assert(f && fwrite(table, 1, size, f) == size);
    assert(fclose(f) == 0);
  }
  return EFI_SUCCESS;
}
static void reset(UINT64 base) {
  expected = base;
  expectedBytes = BYTES;
  dsdt = (EFI_ACPI_DESCRIPTION_HEADER){
    .Signature = EFI_ACPI_2_0_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE,
    .Length = sizeof(dsdt), .Revision = 2 };
  fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE){
    .Header = { .Signature = EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE,
                .Length = sizeof(fadt) },
    .XDsdt = (UINTN)&dsdt };
  xsdt.header = (EFI_ACPI_DESCRIPTION_HEADER){
    .Signature = EFI_ACPI_2_0_EXTENDED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE,
    .Length = sizeof(xsdt.header) + sizeof(xsdt.entry) };
  UINT64 address = (UINTN)&fadt;
  memcpy(xsdt.entry, &address, sizeof(address));
  rsdp = (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER){
    .Signature = EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER_SIGNATURE,
    .Revision = 2, .Length = sizeof(rsdp), .XsdtAddress = (UINTN)&xsdt };
  output = NULL;
  duplicate = FALSE;
  selectedBar = 4; // nonzero BAR, unrelated PCI vendor and non-VGA class
  memset(&config, 0, sizeof(config));
  config.Hdr.VendorId = 0x8086;
  config.Hdr.DeviceId = 0x1234;
  config.Hdr.ClassCode[2] = PCI_CLASS_DISPLAY;
  config.Hdr.ClassCode[1] = PCI_CLASS_DISPLAY_OTHER;
  config.Hdr.Command = EFI_PCI_COMMAND_MEMORY_SPACE;
  resource = (EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR){
    .Desc = ACPI_ADDRESS_SPACE_DESCRIPTOR, .Len = sizeof(resource)-3,
    .ResType = ACPI_ADDRESS_SPACE_TYPE_MEM, .AddrRangeMin = base - 0x100000,
    .AddrLen = 0x800000, .AddrSpaceGranularity = 64 };
  modeInfo[0] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = 800, .VerticalResolution = 600, .PixelsPerScanLine = 800,
    .PixelFormat = PixelBlueGreenRedReserved8BitPerColor };
  modeInfo[1] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
    .HorizontalResolution = 1024, .VerticalResolution = 768, .PixelsPerScanLine = 1024,
    .PixelFormat = PixelBlueGreenRedReserved8BitPerColor };
  mode = (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE){
    .MaxMode = 2, .Mode = 0, .Info = modeInfo,
    .SizeOfInfo = sizeof(*modeInfo), .FrameBufferBase = base, .FrameBufferSize = BYTES };
  ReadGopMode(&gop);
}
static void pass(UINT64 base, UINT32 width, UINT32 height, UINT32 stride,
                 EFI_GRAPHICS_PIXEL_FORMAT format, const char *filename) {
  EFI_ACPI_TABLE_PROTOCOL *a = NULL;
  UINTN key;
  reset(base);
  modeInfo[0].HorizontalResolution = width;
  modeInfo[0].VerticalResolution = height;
  modeInfo[0].PixelsPerScanLine = stride;
  modeInfo[0].PixelFormat = format;
  expectedBytes = width && height ? stride * height * 4 : 0;
  mode.FrameBufferSize = expectedBytes;
  resource.AddrLen = (UINT64)expectedBytes + 0x100000;
  output = filename;
  assert(PrepareWinPeGopDisplay() == EFI_SUCCESS && mode.Mode == 0);
  assert(InstallWinPeGop(&a, &key) == EFI_SUCCESS && a == &acpi);
}
static void reject(void) {
  EFI_ACPI_TABLE_PROTOCOL *a = NULL;
  UINTN key;
  unsigned before = installations;
  assert(PrepareWinPeGopDisplay() == EFI_UNSUPPORTED);
  assert(InstallWinPeGop(&a, &key) == EFI_UNSUPPORTED);
  assert(installations == before);
}
int main(int argc, char **argv) {
  assert(argc == 3);
  systemTable.ConsoleOutHandle = &gop;
  boot.LocateHandleBuffer = locate;
  boot.HandleProtocol = handle;
  boot.LocateProtocol = protocol;
  gop.Mode = &mode;
  gop.QueryMode = query;
  gop.SetMode = set;
  gop.Blt = blt;
  pci.Pci.Read = read_config;
  pci.GetBarAttributes = get_bar;
  acpi.InstallAcpiTable = install;
  pass(0x80000000, 800, 600, 832, PixelBlueGreenRedReserved8BitPerColor, argv[1]);
  pass(0x102000000ULL, 1920, 1080, 1920, PixelRedGreenBlueReserved8BitPerColor, argv[2]);
  pass(0x800000000ULL, 1366, 768, 1408, PixelBlueGreenRedReserved8BitPerColor, NULL);
  pass(0x800000000ULL, 3840, 2160, 3840, PixelRedGreenBlueReserved8BitPerColor, NULL);
  pass(0x80000000, 8, 8, 8, PixelBlueGreenRedReserved8BitPerColor, NULL);
  reset(0x102000000ULL); resource.AddrLen = BYTES; reject();
  reset(0x102000000ULL); resource.ResType = ACPI_ADDRESS_SPACE_TYPE_IO; reject();
  reset(0x102000000ULL); config.Hdr.Command = 0; reject();
  reset(0x102000000ULL); config.Hdr.ClassCode[2] = PCI_CLASS_NETWORK; reject();
  reset(0x102000000ULL); duplicate = TRUE; reject();
  reset(0x102000000ULL); mode.FrameBufferSize = BYTES - 1; reject();
  reset(0x102000000ULL); modeInfo[0].PixelsPerScanLine--; reject();
  reset(0x102000000ULL); modeInfo[0].HorizontalResolution = 0; reject();
  reset(0x102000000ULL); modeInfo[0].VerticalResolution = 0; reject();
  reset(0x102000000ULL); modeInfo[0].PixelsPerScanLine = MAX_UINT32; reject();
  reset(0x102000000ULL); modeInfo[0].VerticalResolution = MAX_UINT32; reject();
  reset(0x102000000ULL); modeInfo[0].PixelFormat = PixelBltOnly; reject();
  reset(0x102000000ULL); mode.FrameBufferBase++; reject();
  reset(MAX_UINT64 - 0xFFF); reject();
  reset(0x102000000ULL); dsdt.Revision = 1; reject();
  reset(0xFFFFF000ULL); dsdt.Revision = 1; reject(); // surface crosses 4 GiB
  reset(0x102000000ULL); dsdt.Signature = 0; reject();
  reset(0x102000000ULL); rsdp.XsdtAddress = 0; reject();
  reset(0x80000000); dsdt.Revision = 1;
  assert(PrepareWinPeGopDisplay() == EFI_SUCCESS);
  assert(LockWinPeGopMode() == EFI_SUCCESS && gop.SetMode != set);
  assert(LockWinPeGopMode() == EFI_ALREADY_STARTED);
  assert(gop.SetMode(&gop, 1) == EFI_UNSUPPORTED && mode.Mode == 0 && fills == 0);
  assert(gop.SetMode(&gop, 0) == EFI_SUCCESS && mode.Mode == 0 && fills == 1);
  UnlockWinPeGopMode();
  assert(gop.SetMode == set);
  UnlockWinPeGopMode();
  puts("Passed native GOP preservation, dynamic geometry, boot-time mode lock, low/high PCI resources and rejection tests");
  return 0;
}
