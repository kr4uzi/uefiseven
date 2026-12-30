// Host tests for the production EFI file and image paths. No real image is executed.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Filesystem.h"
#include "Util.h"

EFI_GUID gEfiFileInfoGuid;
EFI_GUID gEfiLoadedImageProtocolGuid;
EFI_GUID gBcdWindowsBootmgrGuid = { .Data1 = 0x9dea862c };
static EFI_LOADED_IMAGE_PROTOCOL parent, child;
EFI_LOADED_IMAGE_PROTOCOL *mUefiSevenImageInfo = &parent;
EFI_HANDLE mUefiSevenImage = &parent;
static EFI_BOOT_SERVICES services;
EFI_BOOT_SERVICES *gBS = &services;

VOID *EFIAPI AllocatePool(UINTN size) { return malloc(size); }
VOID *EFIAPI AllocateZeroPool(UINTN size) { return calloc(1, size); }
VOID EFIAPI FreePool(VOID *p) { free(p); }
VOID *EFIAPI CopyMem(VOID *dst, CONST VOID *src, UINTN n) { return memcpy(dst, src, n); }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { return strlen(p); }
UINTN EFIAPI StrLen(CONST CHAR16 *p) {
  UINTN n = 0;
  while (p[n]) n++;
  return n;
}
BOOLEAN EFIAPI CompareGuid(CONST GUID *a, CONST GUID *b) {
  return memcmp(a, b, sizeof(*a)) == 0;
}
VOID EFIAPI PrintFuncNameMessage(CONST BOOLEAN error, CONST CHAR8 *name,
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

  open_status = EFI_WRITE_PROTECTED;
  assert(OpenLogFile(&volume, L"x", &log) == EFI_WRITE_PROTECTED);
  assert(log == NULL && closes == 2);
  open_status = EFI_SUCCESS;
  info.Attribute = EFI_FILE_DIRECTORY;
  assert(OpenLogFile(&volume, L"x", &log) == EFI_ACCESS_DENIED);
  assert(log == NULL && closes == 3);
  info.Attribute = 0;
  truncate_status = EFI_DEVICE_ERROR;
  assert(OpenLogFile(&volume, L"x", &log) == EFI_DEVICE_ERROR);
  assert(log == NULL && closes == 4 && info.FileSize == 7);
  truncate_status = EFI_SUCCESS;
  assert(OpenLogFile(&volume, L"x", &log) == EFI_SUCCESS);
  assert(log == &file && info.FileSize == 0);
  assert(WriteLogEntry(log, "entry") == EFI_SUCCESS && flushes == 1);
  short_io = TRUE;
  assert(WriteLogEntry(log, "entry") == EFI_DEVICE_ERROR && flushes == 1);
  short_io = FALSE;
  flush_status = EFI_VOLUME_FULL;
  assert(WriteLogEntry(log, "entry") == EFI_VOLUME_FULL && flushes == 2);
  log->Close(log);
}

static EFI_STATUS load_status, protocol_status;
static int starts, unloads, lookups;
EFI_DEVICE_PATH_PROTOCOL *EFIAPI FileDevicePath(EFI_HANDLE device, CONST CHAR16 *path) {
  return AllocateZeroPool(sizeof(EFI_DEVICE_PATH_PROTOCOL));
}
static EFI_STATUS EFIAPI load_image(BOOLEAN policy, EFI_HANDLE owner, EFI_DEVICE_PATH_PROTOCOL *path,
                                   VOID *src, UINTN n, EFI_HANDLE *out) {
  if (load_status == EFI_SUCCESS || load_status == EFI_SECURITY_VIOLATION) *out = &child;
  return load_status;
}
static EFI_STATUS EFIAPI unload_image(EFI_HANDLE image) {
  assert(image == &child);
  unloads++;
  return EFI_SUCCESS;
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
  return EFI_ABORTED; // The caller must propagate a child's return status.
}

static void test_launch(void) {
  EFI_GUID contents[2] = {{0}, gBcdWindowsBootmgrGuid};
  services.LoadImage = load_image;
  services.UnloadImage = unload_image;
  services.HandleProtocol = handle_protocol;
  services.StartImage = start_image;
  child.ImageCodeType = EfiLoaderCode;
  child.ImageBase = contents;
  child.ImageSize = sizeof(contents);
  load_status = EFI_NOT_FOUND;
  assert(Launch(L"x", NULL) == EFI_NOT_FOUND);
  assert(lookups == 0 && starts == 0 && unloads == 0);
  load_status = EFI_SECURITY_VIOLATION;
  assert(Launch(L"x", NULL) == EFI_SECURITY_VIOLATION);
  assert(lookups == 0 && starts == 0 && unloads == 1);
  load_status = EFI_SUCCESS;
  protocol_status = EFI_DEVICE_ERROR;
  assert(Launch(L"x", NULL) == EFI_DEVICE_ERROR);
  assert(starts == 0 && unloads == 2);
  protocol_status = EFI_SUCCESS;
  child.ImageSize = 4;
  assert(Launch(L"x", NULL) == EFI_UNSUPPORTED);
  child.ImageSize = sizeof(EFI_GUID);
  assert(Launch(L"x", NULL) == EFI_UNSUPPORTED);
  assert(starts == 0 && unloads == 4);
  child.ImageSize = sizeof(contents);
  assert(Launch(L"x", NULL) == EFI_ABORTED);
  assert(starts == 1);
}

int main(void) {
  test_paths();
  test_files();
  test_launch();
  puts("Passed file paths, reads, logging and EFI image policy checks.");
  return 0;
}
