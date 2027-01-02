// Host tests for the production EFI file and image paths. No real image is executed.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Filesystem.h"
#include "Display.h"
#include "Util.h"

EFI_SYSTEM_TABLE *gST;
EFI_GUID gEfiGraphicsOutputProtocolGuid;
EFI_GUID gEfiEdidActiveProtocolGuid;
DISPLAY_INFO mDisplayInfo;
EFI_GUID gEfiFileInfoGuid;
EFI_GUID gEfiLoadedImageProtocolGuid;
EFI_GUID gBcdWindowsBootmgrGuid = { .Data1 = 0x9dea862c };
static EFI_LOADED_IMAGE_PROTOCOL child;
static UINT8 parent, disk;
EFI_HANDLE gImageHandle = &parent;
static EFI_BOOT_SERVICES services;
EFI_BOOT_SERVICES *gBS = &services;

VOID *EFIAPI AllocatePool(UINTN size) { return malloc(size); }
VOID *EFIAPI AllocateZeroPool(UINTN size) { return calloc(1, size); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI ZeroMem(VOID *dst, UINTN n) { return memset(dst, 0, n); }
VOID *EFIAPI CopyMem(VOID *dst, CONST VOID *src, UINTN n) { return memcpy(dst, src, n); }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { return strlen(p); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) {
  UINTN n = 0;
  while (p[n]) n++;
  return n;
}
UINTN EFIAPI StrSize(CONST CHAR16 *p) { return (StrLen(p) + 1) * sizeof(*p); }
BOOLEAN EFIAPI CompareGuid(CONST GUID *a, CONST GUID *b) {
  return memcmp(a, b, sizeof(*a)) == 0;
}
VOID EFIAPI PrintFuncNameMessage(MESSAGE_KIND kind, CONST CHAR8 *name,
                                CONST CHAR16 *format, ...) {}

static void test_paths(void) {
  VOID *path = NULL;
  const CHAR16 expected[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.original.efi";
  assert(ChangeExtension(L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", L"original.efi", &path) == EFI_SUCCESS);
  assert(memcmp(path, expected, sizeof(expected)) == 0);
  free(path);
  assert(ChangeExtension(L"\\EFI.old\\bootx64", L"original.efi", &path) == EFI_INVALID_PARAMETER);
  assert(ChangeExtension(L"", L"original.efi", &path) == EFI_INVALID_PARAMETER);
  assert(GetFilenameInSameDirectory(L"bootx64.efi", L"UefiSeven.ini", &path) == EFI_SUCCESS);
  assert(memcmp(path, L"UefiSeven.ini", sizeof(L"UefiSeven.ini")) == 0);
  free(path);
  assert(GetFilenameInSameDirectory(L"\\EFI\\Boot\\bootx64.efi", L"UefiSeven.log", &path) == EFI_SUCCESS);
  assert(memcmp(path, L"\\EFI\\Boot\\UefiSeven.log", sizeof(L"\\EFI\\Boot\\UefiSeven.log")) == 0);
  free(path);
}

static EFI_FILE_PROTOCOL file, volume;
static EFI_FILE_INFO info = { .Size = sizeof(info), .FileSize = 7 };
static EFI_STATUS open_status, truncate_status, flush_status;
static int closes, flushes;
static BOOLEAN short_io;

static EFI_STATUS EFIAPI open_file(EFI_FILE_PROTOCOL *root, EFI_FILE_PROTOCOL **out,
                                   CHAR16 *name, UINT64 mode, UINT64 attributes) {
  assert(root == &volume);
  if (!EFI_ERROR(open_status)) *out = &file;
  return open_status;
}
static EFI_STATUS EFIAPI get_info(EFI_FILE_PROTOCOL *f, EFI_GUID *guid, UINTN *n, VOID *out) {
  if (*n < sizeof(info)) {
    *n = sizeof(info);
    return EFI_BUFFER_TOO_SMALL;
  }
  memcpy(out, &info, sizeof(info));
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI set_info(EFI_FILE_PROTOCOL *f, EFI_GUID *guid, UINTN n, VOID *value) {
  assert(n == sizeof(info) && ((EFI_FILE_INFO *)value)->FileSize == 0);
  if (!EFI_ERROR(truncate_status)) info.FileSize = 0;
  return truncate_status;
}
static EFI_STATUS EFIAPI close_file(EFI_FILE_PROTOCOL *f) {
  closes++;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI transfer(EFI_FILE_PROTOCOL *f, UINTN *n, VOID *buffer) {
  assert(f == &file && *n != 0);
  if (short_io) (*n)--;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI flush_file(EFI_FILE_PROTOCOL *f) {
  flushes++;
  return flush_status;
}

static void test_files(void) {
  EFI_FILE_HANDLE log = NULL;
  VOID *data = &info; // Not owned by FileRead on failure.
  UINTN n = 42;
  volume.Open = open_file;
  file.GetInfo = get_info;
  file.SetInfo = set_info;
  file.Close = close_file;
  file.Read = transfer;
  file.Write = transfer;
  file.Flush = flush_file;
  open_status = EFI_NOT_FOUND;
  assert(FileRead(&volume, L"x", &data, &n) == EFI_NOT_FOUND);
  assert(data == NULL && n == 0 && closes == 0);
  open_status = EFI_SUCCESS;
  short_io = TRUE;
  assert(FileRead(&volume, L"x", &data, &n) == EFI_END_OF_FILE);
  assert(data == NULL && n == 0 && closes == 1);
  short_io = FALSE;
  assert(FileRead(&volume, L"x", &data, &n) == EFI_SUCCESS);
  assert(data != NULL && n == 7 && closes == 2);
  free(data);
  info.FileSize = 0x1000001; // Nothing that is read here is that large.
  assert(FileRead(&volume, L"x", &data, &n) == EFI_BAD_BUFFER_SIZE);
  assert(data == NULL && n == 0 && closes == 3);
  info.FileSize = 7;
  closes = 2;

  open_status = EFI_WRITE_PROTECTED;
  assert(OpenEmptyFile(&volume, L"x", &log) == EFI_WRITE_PROTECTED);
  assert(log == NULL && closes == 2);
  open_status = EFI_SUCCESS;
  info.Attribute = EFI_FILE_DIRECTORY;
  assert(OpenEmptyFile(&volume, L"x", &log) == EFI_ACCESS_DENIED);
  assert(log == NULL && closes == 3);
  info.Attribute = 0;
  truncate_status = EFI_DEVICE_ERROR;
  assert(OpenEmptyFile(&volume, L"x", &log) == EFI_DEVICE_ERROR);
  assert(log == NULL && closes == 4 && info.FileSize == 7);
  truncate_status = EFI_SUCCESS;
  assert(OpenEmptyFile(&volume, L"x", &log) == EFI_SUCCESS);
  assert(log == &file && info.FileSize == 0);
  assert(WriteLogEntry(log, "entry") == EFI_SUCCESS && flushes == 1);
  short_io = TRUE;
  assert(WriteLogEntry(log, "entry") == EFI_DEVICE_ERROR && flushes == 1);
  short_io = FALSE;
  flush_status = EFI_VOLUME_FULL;
  assert(WriteLogEntry(log, "entry") == EFI_VOLUME_FULL && flushes == 2);
  log->Close(log);
}

static EFI_STATUS load_status, protocol_status, start_status = EFI_ABORTED;
static int starts, lookups;
EFI_DEVICE_PATH_PROTOCOL *EFIAPI FileDevicePath(EFI_HANDLE device, CONST CHAR16 *path) {
  assert(device == &disk);
  return AllocateZeroPool(sizeof(EFI_DEVICE_PATH_PROTOCOL));
}
static EFI_STATUS EFIAPI load_image(BOOLEAN policy, EFI_HANDLE owner, EFI_DEVICE_PATH_PROTOCOL *path,
                                   VOID *src, UINTN n, EFI_HANDLE *out) {
  assert(owner == &parent);
  *out = &child; // Means nothing after any error but a policy rejection.
  return load_status;
}
static EFI_STATUS EFIAPI handle_protocol(EFI_HANDLE image, EFI_GUID *guid, VOID **out) {
  assert(image == &child);
  lookups++;
  *out = &child;
  return protocol_status;
}
static EFI_STATUS EFIAPI start_image(EFI_HANDLE image, UINTN *n, CHAR16 **data) {
  assert(image == &child);
  starts++;
  return start_status; // The caller must propagate a child's return status.
}

// Launch and check that the caller is told to unload the image, or not.
static void launch(EFI_STATUS expected, BOOLEAN loaded) {
  EFI_HANDLE image = &disk;
  assert(Launch(&disk, L"x", NULL, NULL, &image) == expected);
  assert(image == (loaded ? &child : NULL));
}

static void test_launch(void) {
  EFI_GUID contents[2] = {{0}, gBcdWindowsBootmgrGuid};
  services.LoadImage = load_image;
  services.HandleProtocol = handle_protocol;
  services.StartImage = start_image;
  child.ImageCodeType = EfiLoaderCode;
  child.ImageBase = contents;
  child.ImageSize = sizeof(contents);
  load_status = EFI_NOT_FOUND;
  launch(EFI_NOT_FOUND, FALSE);
  load_status = EFI_SECURITY_VIOLATION;
  launch(EFI_SECURITY_VIOLATION, TRUE);
  assert(lookups == 0);
  load_status = EFI_SUCCESS;
  protocol_status = EFI_DEVICE_ERROR;
  launch(EFI_DEVICE_ERROR, TRUE);
  protocol_status = EFI_SUCCESS;
  child.ImageSize = 4;
  launch(EFI_UNSUPPORTED, TRUE);
  child.ImageSize = sizeof(EFI_GUID);
  launch(EFI_UNSUPPORTED, TRUE);
  assert(starts == 0);
  child.ImageSize = sizeof(contents);
  launch(EFI_ABORTED, TRUE);
  start_status = EFI_SUCCESS;
  launch(EFI_SUCCESS, FALSE);
  assert(starts == 2 && !child.LoadOptions && !child.LoadOptionsSize);
  CHAR16 options[] = L"A B";
  EFI_HANDLE image;
  assert(Launch(&disk, L"x", options, NULL, &image) == EFI_SUCCESS);
  assert(starts == 3 && child.LoadOptions == options && child.LoadOptionsSize == sizeof(options));
}

static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION modes[2];
static EFI_STATUS set_status;
static UINTN mode_changes;

static EFI_STATUS EFIAPI query_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, UINT32 mode,
                                    UINTN *size, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **out) {
  assert(mode < 2);
  *size = sizeof(modes[0]);
  *out = AllocatePool(*size);
  **out = modes[mode];
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI set_mode(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, UINT32 mode) {
  mode_changes++;
  if (!EFI_ERROR(set_status)) {
    gop->Mode->Mode = mode;
    gop->Mode->Info = &modes[mode];
  }
  return set_status;
}

static void test_video(void) {
  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE active = {
    .MaxMode = 2, .Mode = 1, .SizeOfInfo = sizeof(modes[1]), .Info = &modes[1], .FrameBufferBase = 0x80000000, .FrameBufferSize = 1920 * 1080 * 4
  };
  EFI_GRAPHICS_OUTPUT_PROTOCOL gop = { .Mode = &active, .QueryMode = query_mode, .SetMode = set_mode };
  mDisplayInfo.GOP = &gop;
  modes[0] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
      .HorizontalResolution = 1024, .VerticalResolution = 768, .PixelsPerScanLine = 1024
  };
  modes[1] = (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION){
      .HorizontalResolution = 1920, .VerticalResolution = 1080, .PixelsPerScanLine = 1920
  };
  assert(SwitchVideoMode(123, 123) == EFI_UNSUPPORTED && mode_changes == 0);
  set_status = EFI_DEVICE_ERROR;
  assert(SwitchVideoMode(1024, 768) == EFI_DEVICE_ERROR && mode_changes == 1);
  assert(CanDescribeVbeMode());
  assert(mDisplayInfo.HorizontalResolution == 1920 && mDisplayInfo.VerticalResolution == 1080);
  set_status = EFI_SUCCESS;
  assert(SwitchVideoMode(1024, 768) == EFI_SUCCESS && mode_changes == 2);
  PrintVideoInfo(); // The sanitizer also checks all QueryMode allocations here.
  mDisplayInfo.FrameBufferSize = 1024 * 768 * 4;
  mDisplayInfo.FrameBufferBase = 0x100000000ULL - mDisplayInfo.FrameBufferSize;
  assert(CanDescribeVbeMode());
  mDisplayInfo.FrameBufferBase++;
  assert(!CanDescribeVbeMode());
  mDisplayInfo.FrameBufferBase = 0x80000000;
  mDisplayInfo.FrameBufferSize--;
  assert(!CanDescribeVbeMode());
  mDisplayInfo.FrameBufferSize++;
  mDisplayInfo.PixelFormat = PixelBltOnly;
  assert(!CanDescribeVbeMode());
  mDisplayInfo.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  mDisplayInfo.PixelsPerScanLine = 0;
  assert(!CanDescribeVbeMode());
  mDisplayInfo.PixelsPerScanLine = 16384;
  assert(!CanDescribeVbeMode());
  mDisplayInfo = (DISPLAY_INFO){0};
}

int main(void) {
  test_paths();
  test_files();
  test_launch();
  test_video();
  puts("Passed file, logging, image policy, GOP mode and framebuffer checks.");
  return 0;
}
