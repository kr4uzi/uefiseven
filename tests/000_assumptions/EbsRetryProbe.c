/** @file
  Test-only probe for the assumption "the Windows 7 loader retries
  ExitBootServices() after the memory map changed during the first call".

  The probe runs first in the boot chain. It
    - registers a notification in EFI_EVENT_GROUP_BEFORE_EXIT_BOOT_SERVICES
      that allocates one page on its first run, which makes the caller's
      MapKey stale,
    - wraps gBS->ExitBootServices to report every call and its status,
    - starts \EFI\Boot\chain.efi from its own volume.

  All reports go to COM1 by port I/O, one marker per line. Nothing here is
  part of UefiSeven. Build with build_probe.sh. No EDK II library is linked.
**/

#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>

#define COM1_DATA         0x3F8
#define COM1_LINE_STATUS  0x3FD
#define COM1_TX_EMPTY     0x20

//
// UEFI 2.9. Not defined by the pinned EDK II (edk2-stable202108).
//
#define PROBE_BEFORE_EXIT_BOOT_SERVICES_GUID \
  { 0x8be0e274, 0x3970, 0x4b44, { 0x80, 0xc5, 0x1a, 0xb9, 0x50, 0x2f, 0x3b, 0xfc } }

EFI_GUID  gEfiLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
EFI_GUID  gEfiDevicePathProtocolGuid  = EFI_DEVICE_PATH_PROTOCOL_GUID;

STATIC EFI_GUID      mBeforeExitBootServicesGuid = PROBE_BEFORE_EXIT_BOOT_SERVICES_GUID;
STATIC CONST CHAR16  mNextImage[]                = L"\\EFI\\Boot\\chain.efi";

STATIC EFI_BOOT_SERVICES       *mBS;
STATIC EFI_EXIT_BOOT_SERVICES  mOriginalExitBootServices;
STATIC UINTN                   mExitCalls;
STATIC UINTN                   mBeforeNotifications;

STATIC
UINT8
IoRead8 (
  IN UINT16  Port
  )
{
  UINT8  Value;

  __asm__ __volatile__ ("inb %w1, %b0" : "=a" (Value) : "d" (Port));
  return Value;
}

STATIC
VOID
IoWrite8 (
  IN UINT16  Port,
  IN UINT8   Value
  )
{
  __asm__ __volatile__ ("outb %b0, %w1" : : "a" (Value), "d" (Port));
}

STATIC
VOID
SerialText (
  IN CONST CHAR8  *Text
  )
{
  UINTN  Wait;

  for ( ; *Text != 0; Text++) {
    //
    // Bounded, so a missing UART cannot hang the boot.
    //
    for (Wait = 0; Wait < 100000; Wait++) {
      if ((IoRead8 (COM1_LINE_STATUS) & COM1_TX_EMPTY) != 0) {
        break;
      }
    }

    IoWrite8 (COM1_DATA, (UINT8)*Text);
  }
}

STATIC
VOID
SerialNumber (
  IN UINT64  Value,
  IN UINTN   Base
  )
{
  CHAR8  Buffer[21];
  UINTN  Index;

  Index         = sizeof (Buffer) - 1;
  Buffer[Index] = 0;
  do {
    Buffer[--Index] = "0123456789ABCDEF"[Value % Base];
    Value          /= Base;
  } while (Value != 0);

  SerialText (&Buffer[Index]);
}

/**
  Write "\r\n<Marker> <Count><Label>0x<Value>\r\n". The leading line break
  separates the marker from any firmware console output on the same port.
**/
STATIC
VOID
Report (
  IN CONST CHAR8  *Marker,
  IN UINTN        Count,
  IN CONST CHAR8  *Label,
  IN UINT64       Value
  )
{
  SerialText ("\r\n");
  SerialText (Marker);
  if (Count != 0) {
    SerialText (" ");
    SerialNumber (Count, 10);
  }

  SerialText (Label);
  SerialText ("0x");
  SerialNumber (Value, 16);
  SerialText ("\r\n");
}

/**
  Runs inside ExitBootServices() before the firmware checks the MapKey.
  EDK II signals the group on every call, so only the first run allocates.
  A second allocation would make the retry fail as well.
**/
STATIC
VOID
EFIAPI
BeforeExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS            Status;
  EFI_PHYSICAL_ADDRESS  Page;

  mBeforeNotifications++;
  if (mBeforeNotifications > 1) {
    Report ("PROBE_BEFORE_EBS_REPEATED", mBeforeNotifications, " allocations=", 1);
    return;
  }

  //
  // The page is kept on purpose.
  //
  Page   = 0;
  Status = mBS->AllocatePages (AllocateAnyPages, EfiLoaderData, 1, &Page);
  Report ("PROBE_BEFORE_EBS_FIRED", mBeforeNotifications, " alloc=", Status);
}

STATIC
EFI_STATUS
EFIAPI
ReportingExitBootServices (
  IN EFI_HANDLE  ImageHandle,
  IN UINTN       MapKey
  )
{
  EFI_STATUS  Status;
  UINTN       Call;

  Call = ++mExitCalls;
  Report ("PROBE_EBS_ENTER", Call, " key=", MapKey);
  Status = mOriginalExitBootServices (ImageHandle, MapKey);
  Report ("PROBE_EBS_CALL", Call, " status=", Status);
  return Status;
}

STATIC
VOID
SetExitBootServices (
  IN EFI_EXIT_BOOT_SERVICES  Function
  )
{
  UINT32  Crc;

  mBS->ExitBootServices = Function;
  mBS->Hdr.CRC32        = 0;
  Crc                   = 0;
  mBS->CalculateCrc32 (mBS, mBS->Hdr.HeaderSize, &Crc);
  mBS->Hdr.CRC32 = Crc;
}

/**
  Append a file path node for mNextImage to the device path of Device.
**/
STATIC
EFI_STATUS
NextImagePath (
  IN  EFI_HANDLE                Device,
  OUT EFI_DEVICE_PATH_PROTOCOL  **Path
  )
{
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  UINT8                     *Buffer;
  UINTN                     PrefixSize;
  UINTN                     FileNodeSize;
  UINTN                     Index;

  Status = mBS->HandleProtocol (Device, &gEfiDevicePathProtocolGuid, (VOID **)&DevicePath);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Node = DevicePath; Node->Type != END_DEVICE_PATH_TYPE;) {
    Node = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)Node + (Node->Length[0] | (Node->Length[1] << 8)));
  }

  PrefixSize   = (UINTN)((UINT8 *)Node - (UINT8 *)DevicePath);
  FileNodeSize = sizeof (EFI_DEVICE_PATH_PROTOCOL) + sizeof (mNextImage);
  Status       = mBS->AllocatePool (
                        EfiBootServicesData,
                        PrefixSize + FileNodeSize + sizeof (EFI_DEVICE_PATH_PROTOCOL),
                        (VOID **)&Buffer
                        );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Path = (EFI_DEVICE_PATH_PROTOCOL *)Buffer;
  for (Index = 0; Index < PrefixSize; Index++) {
    *Buffer++ = ((UINT8 *)DevicePath)[Index];
  }

  *Buffer++ = MEDIA_DEVICE_PATH;
  *Buffer++ = MEDIA_FILEPATH_DP;
  *Buffer++ = (UINT8)FileNodeSize;
  *Buffer++ = (UINT8)(FileNodeSize >> 8);
  for (Index = 0; Index < sizeof (mNextImage); Index++) {
    *Buffer++ = ((UINT8 *)mNextImage)[Index];
  }

  *Buffer++ = END_DEVICE_PATH_TYPE;
  *Buffer++ = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  *Buffer++ = sizeof (EFI_DEVICE_PATH_PROTOCOL);
  *Buffer++ = 0;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ProbeMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                 Status;
  EFI_EVENT                  Event;
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  EFI_DEVICE_PATH_PROTOCOL   *Path;
  EFI_HANDLE                 NextImage;

  mBS = SystemTable->BootServices;
  Report ("PROBE_START", 0, " uefi=", SystemTable->Hdr.Revision);

  Status = mBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
  if (!EFI_ERROR (Status)) {
    Status = NextImagePath (Image->DeviceHandle, &Path);
  }

  if (!EFI_ERROR (Status)) {
    Status = mBS->LoadImage (FALSE, ImageHandle, Path, NULL, 0, &NextImage);
    mBS->FreePool (Path);
  }

  Report ("PROBE_NEXT_LOADED", 0, " status=", Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Firmware older than UEFI 2.9 accepts the unknown group and never signals it.
  //
  Event  = NULL;
  Status = mBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  BeforeExitBootServices,
                  NULL,
                  &mBeforeExitBootServicesGuid,
                  &Event
                  );
  Report ("PROBE_REGISTERED", 0, " status=", Status);

  mOriginalExitBootServices = mBS->ExitBootServices;
  SetExitBootServices (ReportingExitBootServices);

  Status = mBS->StartImage (NextImage, NULL, NULL);

  //
  // Only reached when the chain returned with boot services still running.
  //
  Report ("PROBE_NEXT_RETURNED", 0, " status=", Status);
  SetExitBootServices (mOriginalExitBootServices);
  if (Event != NULL) {
    mBS->CloseEvent (Event);
  }

  return Status;
}
