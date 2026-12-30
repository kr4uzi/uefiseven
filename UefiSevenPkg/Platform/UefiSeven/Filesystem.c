/** @file

  Copyright (c) 2020, Seungjoo Kim
  Copyright (c) 2016, Dawid Ciecierski

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD License
  which accompanies this distribution.  The full text of the license may be found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include <IndustryStandard/PeImage.h>
#include "Filesystem.h"
#include "Util.h"


/**
  -----------------------------------------------------------------------------
  Exported method implementations.
  -----------------------------------------------------------------------------
**/


EFI_FILE_INFO *
GetFileInfo (
  IN  EFI_FILE_HANDLE    FileHandle
  )
{
  EFI_FILE_INFO   *FileInfo;
  UINTN           FileInfoSize;
  EFI_STATUS      Status;

  FileInfo      = NULL;
  FileInfoSize  = 0;
  Status        = FileHandle->GetInfo (FileHandle, &gEfiFileInfoGuid, &FileInfoSize, FileInfo);

  if (Status == EFI_BUFFER_TOO_SMALL) {
    FileInfo = AllocatePool (FileInfoSize);
    if (FileInfo == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
    } else {
      Status = FileHandle->GetInfo (FileHandle, &gEfiFileInfoGuid, &FileInfoSize, FileInfo);
    }
  }

  if (EFI_ERROR (Status)) {
    if (FileInfo != NULL) {
      FreePool (FileInfo);
      FileInfo = NULL;
    }
  }

  return FileInfo;
}


/**
  Creates a new string representing path to a file identical
  to the one specified as input but with a different extension.
  Extension lengths do not have to match, but have to be greater
  than zero.

  @param[in] FilePath     Pointer to a string representing a file
                          path that will be the base for the
                          new path.

  @param[in] NewExtension Pointer to a string representing new
                          file extension that will be swapped
                          for the original one.

  @param[out] NewFilePath Pointer to a memory location storing
                          a the location of the first character
                          in the resultant string.

  @retval EFI_SUCCESS     No problems were encountered during
                          execution.
  @retval other           The operation failed.

**/
EFI_STATUS
ChangeExtension (
  IN  CHAR16  *FilePath,
  IN  CHAR16  *NewExtension,
  OUT VOID    **NewFilePath
  )
{
  UINTN   DotIndex;
  UINTN   NewExtensionLen;

  if ((FilePath == NULL) || (NewExtension == NULL) || (NewFilePath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *NewFilePath = NULL;

  NewExtensionLen = StrLen (NewExtension);
  DotIndex = StrLen (FilePath);
  // Search just the last component. DotIndex includes the separating dot.
  while ((DotIndex > 0) && (FilePath[DotIndex - 1] != L'.')) {
    if (FilePath[DotIndex - 1] == L'\\') {
      return EFI_INVALID_PARAMETER;
    }
    DotIndex--;
  }
  if ((DotIndex < 2) || (FilePath[DotIndex - 2] == L'\\') || (NewExtensionLen == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  // Allocate enough to hold the new extension and null terminator.
  *NewFilePath = (CHAR16 *)AllocateZeroPool ((DotIndex + NewExtensionLen + 1) * sizeof (CHAR16));
  if (*NewFilePath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  // Copy the relevant strings and add the null terminator.
  CopyMem ((CHAR16 *)*NewFilePath, FilePath, (DotIndex) * sizeof (CHAR16));
  CopyMem (((CHAR16 *)*NewFilePath) + DotIndex, NewExtension, NewExtensionLen * sizeof (CHAR16));

  return EFI_SUCCESS;
}


// In the dedicated shim directory the Microsoft loader stays in its
// original location. All other installations retain the sibling lookup.
EFI_STATUS
GetBootManagerPath (
  IN  CHAR16  *FilePath,
  OUT VOID    **BootPath
  )
{
  STATIC CONST CHAR16  ShimPath[] = L"\\efi\\uefiseven\\uefiseven.efi";
  STATIC CONST CHAR16  WindowsPath[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
  UINTN                Index;
  CHAR16               Ch;

  if ((FilePath == NULL) || (BootPath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  // FAT filenames are case insensitive. Match the full ASCII path only.
  for (Index = 0; ; Index++) {
    Ch = FilePath[Index];
    if ((Ch >= L'A') && (Ch <= L'Z')) {
      Ch += L'a' - L'A';
    }
    if (Ch != ShimPath[Index]) {
      return ChangeExtension (FilePath, L"original.efi", BootPath);
    }
    if (Ch == 0) {
      break;
    }
  }

  *BootPath = AllocatePool (sizeof (WindowsPath));
  if (*BootPath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  CopyMem (*BootPath, WindowsPath, sizeof (WindowsPath));
  return EFI_SUCCESS;
}


UINTN
GetEndingSlashIndex (
  IN  CHAR16    *CurrentFilePath,
  IN  BOOLEAN   NoSlashPrefixed
  )
{
  UINTN   EndingSlashIndex;

  if ((CurrentFilePath == NULL) || (*CurrentFilePath == 0)) {
    return 0;
  }

  EndingSlashIndex = StrLen (CurrentFilePath) - 1;
  while ((CurrentFilePath[EndingSlashIndex] != L'\\') && (EndingSlashIndex != 0)) {
    EndingSlashIndex--;
  }
  if (NoSlashPrefixed) {
    while ((CurrentFilePath[EndingSlashIndex] == L'\\') && (EndingSlashIndex != 0)) {
      EndingSlashIndex--;
    }
  }

  return EndingSlashIndex;
}


EFI_STATUS
GetFilenameInSameDirectory (
  IN  CHAR16  *CurrentFilePath,
  IN  CHAR16  *NewFileName,
  OUT VOID    **NewFilePath
  )
{
  UINTN   EndingSlashIndex;
  UINTN   NewFileNameLen;

  if ((CurrentFilePath == NULL) || (NewFileName == NULL) || (NewFilePath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *NewFilePath = NULL;

  if ((*CurrentFilePath == 0) || (*NewFileName == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  EndingSlashIndex = GetEndingSlashIndex (CurrentFilePath, FALSE);
  // A loader path containing only a filename uses the volume root.
  if (CurrentFilePath[EndingSlashIndex] == L'\\') {
    EndingSlashIndex++;
  }

  NewFileNameLen = StrLen (NewFileName);

  *NewFilePath = (CHAR16 *)AllocateZeroPool ((EndingSlashIndex + NewFileNameLen + 1) * sizeof (CHAR16));
  if (*NewFilePath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem ((CHAR16 *)*NewFilePath, CurrentFilePath, (EndingSlashIndex) * sizeof (CHAR16));
  CopyMem (((CHAR16 *)*NewFilePath) + EndingSlashIndex, NewFileName, NewFileNameLen * sizeof (CHAR16));

  return EFI_SUCCESS;
}


CHAR16 *
GetBaseFilename (
  IN  CHAR16  *CurrentFilePath
  )
{
  INTN  EndingSlashIndex;

  if (CurrentFilePath == NULL) {
    return NULL;
  }

  EndingSlashIndex = GetEndingSlashIndex (CurrentFilePath, TRUE);

  if (EndingSlashIndex < 0) {
    return NULL;
  }

  return &CurrentFilePath[EndingSlashIndex];
}


/**
  Checks whether a file located at a specified path exists on the
  filesystem where the UefiSeven executable is located.

  Any error messages will only be printed on the debug console
  and only the error code returned to caller.

  @param[in] FilePath     Pointer to a string representing a file
                          path whose existence will be checked.

  @retval TRUE            File exists at the specified location.
  @retval FALSE           File does not exist or other problems
                          were encountered during execution.

**/
BOOLEAN
FileExists (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath
  )
{
  EFI_STATUS        Status;
  EFI_FILE_HANDLE   RequestedFile;

  if ((VolumeRoot == NULL) || (FilePath == NULL)) {
    return FALSE;
  }

  // Try to open file for reading.
  Status = VolumeRoot->Open (VolumeRoot, &RequestedFile, FilePath, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to open file '%s' for reading (error: %r)\n", FilePath, Status);
    return FALSE;
  } else {
    PrintDebug (L"Opened file '%s' for reading\n", FilePath);
    RequestedFile->Close (RequestedFile);
    return TRUE;
  }
}

/**
  Open a fresh log. Truncate an existing regular file in place so failure
  to reopen it cannot erase the previous log. Never delete a directory.
**/
EFI_STATUS
OpenLogFile (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath,
  OUT EFI_FILE_HANDLE   *Log
  )
{
  EFI_FILE_HANDLE  File;
  EFI_FILE_INFO    *Info;
  EFI_STATUS       Status;

  if ((VolumeRoot == NULL) || (FilePath == NULL) || (Log == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Log = NULL;
  Status = VolumeRoot->Open (VolumeRoot, &File, FilePath,
                             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Info = GetFileInfo (File);
  if (Info == NULL) {
    Status = EFI_DEVICE_ERROR;
  } else {
    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
      Status = EFI_ACCESS_DENIED;
    } else if (Info->FileSize != 0) {
      Info->FileSize = 0;
      Status = File->SetInfo (File, &gEfiFileInfoGuid, (UINTN)Info->Size, Info);
    }
    FreePool (Info);
  }

  if (EFI_ERROR (Status)) {
    File->Close (File);
  } else {
    *Log = File;
  }
  return Status;
}


/** The only writer owns the handle and advances sequentially. **/
EFI_STATUS
WriteLogEntry (
  IN EFI_FILE_HANDLE  Log,
  IN CHAR8            *Message
  )
{
  EFI_STATUS  Status;
  UINTN       Expected;
  UINTN       Written;

  Expected = AsciiStrLen (Message);
  Written = Expected;
  Status = Log->Write (Log, &Written, Message);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Written != Expected) {
    return EFI_DEVICE_ERROR;
  }
  return Log->Flush (Log);
}


BOOLEAN
FileDelete (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath
  )
{
  EFI_STATUS        Status;
  EFI_FILE_HANDLE   RequestedFile;
  EFI_FILE_INFO     *FileInfo;

  if ((VolumeRoot == NULL) || (FilePath == NULL)) {
    return FALSE;
  }

  // Try to open file for deletion.
  Status = VolumeRoot->Open (VolumeRoot, &RequestedFile, FilePath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to open file '%s' for deletion (error: %r)\n", FilePath, Status);
    return FALSE;
  } else {
    PrintDebug (L"Opened file '%s' for deletion\n", FilePath);
    FileInfo = GetFileInfo (RequestedFile);
    if (FileInfo != NULL) {
      // Delete if its not directory.
      if ((FileInfo->Attribute & EFI_FILE_DIRECTORY) == 0) {
        RequestedFile->Delete (RequestedFile);
      }
      FreePool (FileInfo);
    }
    return TRUE;
  }
}

BOOLEAN
FileWrite (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath,
  IN  UINT8             *Buffer,
  IN  UINTN             BufferSize
  )
{
  EFI_STATUS        Status;
  EFI_FILE_HANDLE   RequestedFile;
  EFI_FILE_INFO     *FileInfo;

  if ((VolumeRoot == NULL) || (FilePath == NULL) || (Buffer == NULL) || (BufferSize == 0)) {
    return FALSE;
  }

  // Try to open file for writing.
  Status = VolumeRoot->Open (VolumeRoot, &RequestedFile, FilePath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to open file '%s' for writing (error: %r)\n", FilePath, Status);
    return FALSE;
  } else {
    PrintDebug (L"Opened file '%s' for writing\n", FilePath);
    FileInfo = GetFileInfo (RequestedFile);
    if (FileInfo != NULL) {
      // Write if its not directory.
      if ((FileInfo->Attribute & EFI_FILE_DIRECTORY) == 0) {
        RequestedFile->Write (RequestedFile, &BufferSize, Buffer);
        RequestedFile->Close (RequestedFile);
      }
      FreePool (FileInfo);
    }
    return TRUE;
  }
}


/**
  Reads a file located at a specified path on the filesystem
  where the UefiSeven executable is located into a buffer.

  Any error messages will only be printed on the debug console
  and only the error code returned to caller.

  @param[in] FilePath       Pointer to a string representing a file
                            path that will be the base for the
                            new path.

  @param[out] FileContents  Pointer to a memory location string
                            the contents of the file if no problems
                            were encountered over the course of
                            execution; NULL otherwise.

  @param[out] FileBytes     Number of bytes read off the disk if
                            no problems were encountered over
                            the course of execution; NULL otherwise.

  @retval EFI_SUCCESS       No problems were encountered over the
                            course of execution.
  @retval other             The operation failed.

**/
EFI_STATUS
FileRead (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath,
  OUT VOID              **FileContents,
  OUT UINTN             *FileBytes
  )
{
  EFI_STATUS              Status;
  EFI_FILE_HANDLE         File = NULL;
  EFI_FILE_INFO           *FileInfo;
  UINTN                   Size;

  if ((VolumeRoot == NULL) || (FilePath == NULL) || (FileContents == NULL) || (FileBytes == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *FileContents = NULL;
  *FileBytes = 0;
  // Try to open file for reading.
  Status = VolumeRoot->Open (VolumeRoot, &File, FilePath, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to open file '%s' for reading (error: %r)\n", FilePath, Status);
    goto Exit;
  } else {
    PrintDebug (L"Opened file '%s' for reading\n", FilePath);
  }

  // First gather information on total file size.
  FileInfo = GetFileInfo (File);
  if (FileInfo == NULL) {
    Status = EFI_UNSUPPORTED;
    goto Exit;
  }
  if ((FileInfo->FileSize == 0) || (FileInfo->FileSize > MAX_UINTN) ||
      ((FileInfo->Attribute & EFI_FILE_DIRECTORY) != 0)) {
    FreePool (FileInfo);
    Status = EFI_BAD_BUFFER_SIZE;
    goto Exit;
  }
  Size = (UINTN)FileInfo->FileSize;
  FreePool (FileInfo);

  // Allocate a buffer...
  *FileContents = AllocatePool (Size);
  if (*FileContents == NULL) {
    PrintDebug (L"Unable to allocate %u bytes for file contents\n", Size);
    Status = EFI_OUT_OF_RESOURCES;
    goto Exit;
  } else {
    PrintDebug (L"Allocated %u bytes for file contents\n", Size);
  }

  // ... and read the entire file into it.
  *FileBytes = Size;
  Status = File->Read (File, FileBytes, *FileContents);
  if (!EFI_ERROR (Status) && (*FileBytes != Size)) {
    Status = EFI_END_OF_FILE;
  }
  if (EFI_ERROR (Status)) {
    PrintDebug (L"Unable to read file contents (error: %r)\n", Status);
    goto Exit;
  } else {
    PrintDebug (L"Read file contents success\n");
  }

  Exit:

  // Cleanup.
  if (EFI_ERROR (Status) && (*FileContents != NULL)) {
    FreePool (*FileContents);
    *FileContents = NULL;
    *FileBytes = 0;
  }
  if (File != NULL) {
    File->Close (File);
  }

  return Status;
}


EFI_STATUS
CheckBootMgrGuid (
  IN UINT8  *ImageBase,
  IN UINTN  ImageSize
  )
{
  EFI_STATUS  Status;
  UINTN       Offset;

  //
  // EfiGuard: Check for the BCD Bootmgr GUID, { 9DEA862C-5CDD-4E70-ACC1-F32B344D4795 },
  //           which is present in bootmgfw/bootmgr (and on Win >= 8 also winload.[exe|efi])
  //

  Status = EFI_UNSUPPORTED;

  if ((ImageBase == NULL) || (ImageSize < sizeof (EFI_GUID))) {
    return Status;
  }

  for (Offset = 0; Offset <= ImageSize - sizeof (EFI_GUID); Offset += sizeof (VOID *)) {
    if (CompareGuid ((CONST EFI_GUID *)(ImageBase + Offset), &gBcdWindowsBootmgrGuid)) {
      PrintDebug (L"Found %g\n", &gBcdWindowsBootmgrGuid);
      Status = EFI_SUCCESS;
      break;
    }
  }

  return Status;
}


// shim 16.1's loader-proto.c initializes ImageBase and ImageSize but
// leaves ImageCodeType zero. Only for handles created by that loader,
// check the application subsystem in the authenticated PE image itself.
STATIC
BOOLEAN
IsLoaderApplication (
  IN EFI_HANDLE                 Handle,
  IN EFI_LOADED_IMAGE_PROTOCOL  *Image
  )
{
  STATIC EFI_GUID       ShimLoadedImageGuid = {
    0x6e6baeb8, 0x7108, 0x4179, { 0x94, 0x9d, 0xa3, 0x49, 0x34, 0x15, 0xec, 0x97 }
  };
  VOID                  *ShimImage;
  EFI_IMAGE_DOS_HEADER  Dos;
  EFI_IMAGE_NT_HEADERS64 Pe;

  if (Image->ImageCodeType == EfiLoaderCode) {
    return TRUE;
  }
  if ((Image->ImageCodeType != EfiReservedMemoryType) || (Image->ImageBase == NULL) ||
      (Image->ImageSize < sizeof (Dos) + sizeof (Pe)) ||
      EFI_ERROR (gBS->HandleProtocol (Handle, &ShimLoadedImageGuid, &ShimImage))) {
    return FALSE;
  }

  CopyMem (&Dos, Image->ImageBase, sizeof (Dos));
  if ((Dos.e_magic != EFI_IMAGE_DOS_SIGNATURE) || (Dos.e_lfanew < sizeof (Dos)) ||
      (Dos.e_lfanew > Image->ImageSize - sizeof (Pe))) {
    return FALSE;
  }
  CopyMem (&Pe, (UINT8 *)Image->ImageBase + Dos.e_lfanew, sizeof (Pe));
  return (Pe.Signature == EFI_IMAGE_NT_SIGNATURE) &&
         (Pe.FileHeader.Machine == IMAGE_FILE_MACHINE_X64) &&
         (Pe.FileHeader.SizeOfOptionalHeader >= sizeof (Pe.OptionalHeader)) &&
         (Pe.OptionalHeader.Magic == EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC) &&
         (Pe.OptionalHeader.Subsystem == EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION);
}


EFI_STATUS
Launch (
  IN  CHAR16  *FilePath,
  IN  VOID    (*WaitForEnterCallback) (BOOLEAN)
  )
{
  EFI_STATUS                  Status;
  EFI_DEVICE_PATH_PROTOCOL    *FilePathOnDevice;
  EFI_HANDLE                  FileImageHandle = NULL;
  EFI_LOADED_IMAGE_PROTOCOL   *FileImageInfo;

  if ((FilePath == NULL) || (mUefiSevenImageInfo == NULL) || (mUefiSevenImage == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Try to load the image first.
  //
  FilePathOnDevice = FileDevicePath (mUefiSevenImageInfo->DeviceHandle, FilePath);
  if (FilePathOnDevice == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  // This is an exact file path. BootPolicy is for firmware boot-manager
  // searches and is unsupported by shim's LoadImage implementation.
  Status = gBS->LoadImage (FALSE, mUefiSevenImage, FilePathOnDevice, NULL, 0, &FileImageHandle);
  FreePool (FilePathOnDevice);
  if (EFI_ERROR (Status)) {
    // A policy rejection can still return an allocated, non-startable image.
    if ((Status == EFI_SECURITY_VIOLATION) && (FileImageHandle != NULL)) {
      gBS->UnloadImage (FileImageHandle);
    }
    PrintError (L"Unable to load '%s' (error: %r)\n", FilePath, Status);
    return Status;
  }
  PrintDebug (L"Loaded '%s'\n", FilePath);

  //
  // Make sure this is a valid EFI loader and fill in the options.
  //
  Status = gBS->HandleProtocol (FileImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&FileImageInfo);
  if (EFI_ERROR (Status)) {
    gBS->UnloadImage (FileImageHandle);
    return Status;
  }
  if ((FileImageInfo->ImageSize > MAX_UINTN)
    || !IsLoaderApplication (FileImageHandle, FileImageInfo)
    || EFI_ERROR (CheckBootMgrGuid ((UINT8 *)FileImageInfo->ImageBase, (UINTN)FileImageInfo->ImageSize))
    )
  {
    PrintError (L"Expected a Windows boot manager image\n");
    gBS->UnloadImage (FileImageHandle);
    return EFI_UNSUPPORTED;
  } else {
    PrintDebug (L"Found the Windows boot manager GUID\n");
  }

  if (WaitForEnterCallback != NULL) {
    WaitForEnterCallback (TRUE);
  }

  //
  // Launch!
  //
  Status = gBS->StartImage (FileImageHandle, NULL, NULL);
  if (EFI_ERROR (Status)) {
    PrintError (L"Unable to start image (error: %r)\n", Status);
  }

  return Status;
}
