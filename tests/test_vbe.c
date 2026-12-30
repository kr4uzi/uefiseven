// Run the firmware display selection and VBE table builder without a physical ROM.
#include <assert.h>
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

extern BOOLEAN mLegacyVga;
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

static EFI_PCI_IO_PROTOCOL pci[2];
static PCI_TYPE00 devices[2];
static UINTN pci_count;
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
  if (index != (devices[io - pci].Hdr.VendorId == 0x1234 ? 0 : 2)) return EFI_UNSUPPORTED;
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
  assert(!memcmp(image + (UINT16)info->ModeListAddress, "\xf1\x00\xff\xff", 4));
  assert(memcmp(image, "VESA", 4) == 0);
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
  assert(mode->Width == width && mode->Height == height);
  assert(mode->BytesPerScanLine == pitch * 4 && mode->BytesPerScanLineLinear == pitch * 4);
  assert(mode->RedMaskPosLinear == red && mode->BlueMaskPosLinear == blue);
  assert(!memcmp(&mode->RedMaskSize, &mode->RedMaskSizeLinear, 8));
  assert(mode->RedMaskSize == 8 && mode->GreenMaskSize == 8 && mode->BlueMaskSize == 8);
  assert(mode->LfbAddress == 0x80000000);
  for (UINTN i = 0; i < sizeof(mode->Reserved); i++) assert(mode->Reserved[i] == 0);
  assert(!memcmp(image + 512, INT10H_HANDLER + 512, IMAGE_SIZE - 512));
  for (UINTN i = IMAGE_SIZE; i < sizeof(image); i++) assert(image[i] == 0x90);

  assert(BuildVbeImage(image, IMAGE_SIZE - 1, 0xc0000) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0001) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xffff0) == EFI_INVALID_PARAMETER);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0) == EFI_INVALID_PARAMETER);

  // A firmware mode change between preparation and handoff invalidates the snapshot.
  d.mode.FrameBufferBase = 0x100000000ULL;
  memset(image, 0x90, sizeof(image));
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0000) == EFI_UNSUPPORTED);
  assert(image[0] == 0x90);
}

#define VGA_PATH_OFFSET (IMAGE_SIZE - EDID_BLOCK_SIZE - 1)

static UINT8 vga_path(UINT8 *image) {
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_SUCCESS);
  return image[VGA_PATH_OFFSET];
}

static void test_vga_decoding(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  setup(&d, 1280, 800, 1280);
  gST->ConsoleOutHandle = &d;
  assert(PrepareVbeDisplay() == EFI_SUCCESS);
  assert(!vga_path(image));
  pci[0].Pci.Read = pci[1].Pci.Read = read_pci;
  PCI_TYPE00 vga = {
    .Hdr = { .VendorId = 0x1234, .DeviceId = 0x1111, .ClassCode = {0, 0, 3}, .Command = 3 },
    .Device = { .Bar = {0x80000008}, .SubsystemVendorID = 0x1af4, .SubsystemID = 0x1100 }
  };
  pci_count = 1;
  devices[0] = vga;
  assert(vga_path(image) == 1);
  mLegacyVga = TRUE;
  assert(vga_path(image) == 1);
  d.info[0].HorizontalResolution = 1272; // Padded GOP cannot be restored.
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET] && !vga_path(image));
  mLegacyVga = FALSE;
  d.info[0].HorizontalResolution = 1280;
  assert(vga_path(image) == 1);
  d.mode.FrameBufferBase = 0x90000000;
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET] && !vga_path(image));
  d.mode.FrameBufferBase = 0x80000000;
  devices[0].Hdr.ClassCode[1] = 0x80; // MMIO-only Bochs with the same PCI ID.
  assert(!vga_path(image));
  devices[0] = vga;
  devices[0].Hdr.Command = 2; // No I/O decoding.
  assert(!vga_path(image));
  devices[0] = vga;
  devices[0].Hdr.VendorId = 0x8086;
  assert(!vga_path(image));
  devices[0] = devices[1] = vga;
  pci_status = EFI_DEVICE_ERROR;
  assert(!vga_path(image));
  pci_status = EFI_SUCCESS;
  pci_count = 2;
  devices[1].Device.Bar[0] = 0x90000008;
  assert(!vga_path(image)); // Ambiguous legacy port routing.
  devices[1].Hdr.ClassCode[2] = 0;
  devices[1].Hdr.ClassCode[1] = 1;
  assert(!vga_path(image)); // PCI legacy VGA decoder.
  pci_count = 0;
}

static void test_generic_vga(void) {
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
  assert(!mLegacyVga && !vga_path(image));
  mLegacyVga = TRUE;
  assert(vga_path(image) == 2);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0000) == EFI_SUCCESS && !image[VGA_PATH_OFFSET]);
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(!vga_path(image));
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_IO_16;
  assert(!vga_path(image));
  vga_attributes |= EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(vga_path(image) == 2);
  RefreshVbeMode(NULL, image);
  assert(image[VGA_PATH_OFFSET] == 2); // Generic VGA accepts padded GOP surfaces.
  // A loader can switch to a 24-bit pixel mask. Withhold the 32-bit
  // VBE tables, but keep the verified VGA route for a later stop.
  d.info[0].PixelFormat = PixelBitMask;
  RefreshVbeMode(NULL, image);
  assert(image[VGA_PATH_OFFSET] == 2);
  for (UINTN i = 0; i < VBE_ENTRY_OFFSET; i++) assert(!image[i]);
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  assert(vga_path(image) == 2);
  d.info[0].PixelFormat = PixelBltOnly;
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET]);
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  assert(vga_path(image) == 2);
  d.mode.FrameBufferSize++;
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET]); // Loader's surface now exceeds the selected BAR.
  d.mode.FrameBufferSize--;
  attributes_status = EFI_DEVICE_ERROR;
  assert(!vga_path(image));
  attributes_status = EFI_SUCCESS;
  bar_status = EFI_OUT_OF_RESOURCES;
  assert(!vga_path(image));
  bar_status = EFI_SUCCESS;
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_IO;
  assert(!vga_path(image));
  bar.ResType = ACPI_ADDRESS_SPACE_TYPE_MEM;
  bar.AddrLen--; // Last byte of the padded framebuffer lies outside the BAR.
  assert(!vga_path(image));
  bar.AddrLen++;
  devices[0].Hdr.Command = 1;
  assert(!vga_path(image));
  devices[0].Hdr.Command = 2;
  assert(!vga_path(image));
  devices[0].Hdr.Command = 3;
  devices[0].Hdr.ClassCode[1] = 0x80;
  assert(!vga_path(image));
  devices[0].Hdr.ClassCode[1] = 0;
  devices[1] = devices[0];
  pci_count = 2;
  assert(!vga_path(image));
  pci_count = 1;
  assert(vga_path(image) == 2);
  d.mode.FrameBufferBase = 0x90000000;
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET] && !vga_path(image));
  d.mode.FrameBufferBase = 0x80100000;
  devices[0].Hdr.VendorId = 0x1013;
  devices[0].Hdr.DeviceId = 0x00b8;
  assert(vga_path(image) == 3);
  d.info[0].PixelFormat = PixelBitMask;
  d.mode.FrameBufferBase += 4096;
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET]); // Withdraw both on a changed aperture.
  d.mode.FrameBufferBase -= 4096;
  d.info[0].PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  devices[0].Hdr.DeviceId = 0x00a0;
  assert(vga_path(image) == 2); // Other Cirrus chips get only standard VGA.
  devices[0].Hdr.VendorId = 0x1234;
  devices[0].Hdr.DeviceId = 0x1111;
  assert(!vga_path(image)); // A rejected QEMU device must not fall through.
  mLegacyVga = FALSE;
  pci_count = 0;
}

static void test_high_framebuffer(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  setup(&d, 1280, 800, 1280);
  gST->ConsoleOutHandle = &d;
  pci_count = 1;
  pci[0] = (EFI_PCI_IO_PROTOCOL){
    .Pci.Read = read_pci, .Attributes = attributes, .GetBarAttributes = get_bar
  };
  devices[0] = (PCI_TYPE00){
    .Hdr = { .VendorId = 0x1234, .DeviceId = 0x1111, .ClassCode = {0, 0, 3}, .Command = 3 },
    .Device = { .Bar = {0x0200000c, 1}, .SubsystemVendorID = 0x1af4, .SubsystemID = 0x1100 }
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
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  assert(!CanDescribeVbeMode() && GopFrameFits(MAX_UINT64));
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0000) == EFI_UNSUPPORTED);
  assert(vga_path(image) == 1);
  assert(!memcmp(image, (UINT8[512]){0}, 512)); // Never advertise 0x02000000.
  assert(set_mode(&d.gop, 1) == EFI_SUCCESS);
  RefreshVbeMode(NULL, image);
  assert(image[VGA_PATH_OFFSET] == 1 && !memcmp(image, (UINT8[512]){0}, 512));
  d.mode.FrameBufferBase += 0x100000000ULL; // Same low bits, different adapter address.
  RefreshVbeMode(NULL, image);
  assert(!image[VGA_PATH_OFFSET]);
  d.mode.FrameBufferBase = 0x02000000; // Do not partially populate a missing controller table.
  RefreshVbeMode(NULL, image);
  assert(!memcmp(image, (UINT8[512]){0}, 512));

  d.mode.FrameBufferBase = d.base[0];
  devices[0].Device.Bar[1] = 2;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  devices[0].Device.Bar[1] = 1;
  vga_attributes = EFI_PCI_IO_ATTRIBUTE_VGA_MEMORY;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  vga_attributes |= EFI_PCI_IO_ATTRIBUTE_VGA_IO;
  // A 64-bit BAR can still be assigned below 4 GiB. Prefer linear VBE.
  devices[0].Device.Bar[1] = 0;
  d.mode.FrameBufferBase = 0x02000000;
  assert(vga_path(image) == 1 && ((VBE_MODE_INFO *)(image + 256))->LfbAddress == 0x02000000);
  devices[0].Device.Bar[1] = 1;
  d.mode.FrameBufferBase = d.base[0];
  devices[0].Hdr.ClassCode[1] = 0x80;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  devices[0].Hdr.ClassCode[1] = 0;
  devices[0].Hdr.VendorId = 0x8086;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  mLegacyVga = TRUE;
  assert(vga_path(image) == 2);
  RefreshVbeMode(NULL, image);
  assert(image[VGA_PATH_OFFSET] == 2 && !memcmp(image, (UINT8[512]){0}, 512));
  bar.AddrLen = MAX_UINT64;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  d.mode.FrameBufferBase = MAX_UINT64 - 1;
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_UNSUPPORTED);
  mLegacyVga = FALSE;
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
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
  setup(&console, 1280, 800, 1280);
  setup(&physical, 1280, 800, 1280);
  outputs[0] = gST->ConsoleOutHandle = &console;
  outputs[1] = &physical;
  count = 2;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && mDisplayInfo.GOP == &physical.gop);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_SUCCESS);
  assert(mode->Width == 1280 && mode->Height == 800 && mode->BytesPerScanLine == 5120);

  // The loader reprograms the output, leaving the console's copy unchanged.
  setup(&physical, 1024, 768, 1024);
  physical.info[0].PixelFormat = PixelRedGreenBlueReserved8BitPerColor;
  RefreshVbeMode(NULL, image);
  assert(mode->Width == 1024 && mode->Height == 768 && mode->BytesPerScanLine == 4096);
  assert(mode->RedMaskPos == 0 && mode->BlueMaskPos == 16 && console.info[0].HorizontalResolution == 1280);
  assert(((VBE_INFO_BASE *)image)->VideoMem64K == 48);
  // Do not fall back to a valid-looking but stale splitter snapshot.
  physical.info[0].PixelsPerScanLine = 1;
  assert(PrepareVbeDisplay() == EFI_UNSUPPORTED);
  count = 0;
}

static void test_native_edid(void) {
  OUTPUT d;
  UINT8 image[IMAGE_SIZE];
  UINT8 *block = image + IMAGE_SIZE - EDID_BLOCK_SIZE;
  VBE_MODE_INFO *mode = (VBE_MODE_INFO *)(image + 256);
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
  assert(BuildVbeImage(image, IMAGE_SIZE, 0xc0000) == EFI_SUCCESS);
  assert(mode->Width == 1920 && mode->Height == 1080 && mode->BytesPerScanLine == 8192);
  assert(mode->LfbAddress == 0x90000000 && !memcmp(block, edid, 126));
  assert(!block[126] && block[127] == (UINT8)(edid[127] + 1) && edid[126] == 1);

  // The boot manager selected a different physical surface before handoff.
  // The callback cannot query firmware protocols at this point.
  assert(set_mode(&d.gop, 0) == EFI_SUCCESS);
  EFI_BOOT_SERVICES *saved = gBS;
  gBS = NULL;
  RefreshVbeMode(NULL, image);
  assert(mode->Width == 1280 && mode->Height == 720 && mode->BytesPerScanLine == 5120);
  assert(mode->LfbAddress == 0x80000000 && !memcmp(block, edid, 126));
  d.mode.FrameBufferBase = 0x100000000ULL;
  RefreshVbeMode(NULL, image);
  assert(!mode->ModeAttr && !mode->LfbAddress && !((VBE_INFO_BASE *)image)->ModeListAddress);
  assert(set_mode(&d.gop, 0) == EFI_SUCCESS);
  gBS = saved;

  // Invalid or unavailable EDID must not reuse a block or force a mode.
  edid[127]++;
  for (int i = 0; i < 4; i++) {
    if (i == 1) { edid[0] = 1; checksum(); }
    if (i == 2) { edid[0] = 0; checksum(); d.edid.SizeOfEdid = 127; }
    if (i == 3) d.edid.Edid = NULL;
    assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
    assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_SUCCESS);
    assert(mode->Width == 1280 && mode->Height == 720 && mode->LfbAddress == 0x80000000);
    assert(!memcmp(block, (UINT8[128]){0}, 128));
  }

  d.edid = (EFI_EDID_ACTIVE_PROTOCOL){ sizeof(edid), edid };
  d.failure = EFI_DEVICE_ERROR;
  assert(PrepareVbeDisplay() == EFI_SUCCESS && d.mode.Mode == 0);
  assert(BuildVbeImage(image, IMAGE_SIZE, 0x9d000) == EFI_SUCCESS);
  assert(mode->Width == 1280 && mode->Height == 720);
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

int main(void) {
  EFI_SYSTEM_TABLE system = {0};
  EFI_BOOT_SERVICES services = { .HandleProtocol = protocol, .LocateHandleBuffer = locate };
  gST = &system;
  gBS = &services;
  test_layout(1024, 600, 1024, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_layout(1920, 1080, 2048, PixelRedGreenBlueReserved8BitPerColor, 0, 16);
  test_layout(1366, 768, 1408, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  test_layout(1024, 768, 1088, PixelBlueGreenRedReserved8BitPerColor, 16, 0);
  checksum();
  test_vga_decoding();
  test_generic_vga();
  test_high_framebuffer();
  test_outputs();
  test_console_splitter();
  test_native_edid();
  test_switch();
  puts("Passed GOP selection, VBE fallback, layout, stride, color and handler boundary checks.");
  return 0;
}
