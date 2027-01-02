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


UINTN
GetEndingSlashIndex (
  IN  CHAR16  *CurrentFilePath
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
  EndingSlashIndex = GetEndingSlashIndex (CurrentFilePath);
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


/** Cut a file off or extend it. Fails for a directory. **/
EFI_STATUS
SetFileSize (
  IN EFI_FILE_HANDLE  File,
  IN UINTN            Size
  )
{
  EFI_FILE_INFO  *Info;
  EFI_STATUS     Status = EFI_SUCCESS;

  Info = GetFileInfo (File);
  if (Info == NULL) {
    return EFI_DEVICE_ERROR;
  }
  if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
    Status = EFI_ACCESS_DENIED;
  } else if (Info->FileSize != Size) {
    Info->FileSize = Size;
    // Zero leaves a time as it is. Firmware refuses an invalid one, even if it
    // comes from the file itself.
    ZeroMem (&Info->CreateTime, sizeof (Info->CreateTime));
    ZeroMem (&Info->LastAccessTime, sizeof (Info->LastAccessTime));
    ZeroMem (&Info->ModificationTime, sizeof (Info->ModificationTime));
    Status = File->SetInfo (File, &gEfiFileInfoGuid, (UINTN)Info->Size, Info);
  }
  FreePool (Info);
  return Status;
}


/**
  Open a new file for writing. Truncate an existing regular file in place so
  failure to reopen it cannot erase it. Never delete a directory.
**/
EFI_STATUS
OpenEmptyFile (
  IN  EFI_FILE_HANDLE   VolumeRoot,
  IN  CHAR16            *FilePath,
  OUT EFI_FILE_HANDLE   *EmptyFile
  )
{
  EFI_FILE_HANDLE  File;
  EFI_STATUS       Status;

  if ((VolumeRoot == NULL) || (FilePath == NULL) || (EmptyFile == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *EmptyFile = NULL;
  Status = VolumeRoot->Open (VolumeRoot, &File, FilePath,
                             EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = SetFileSize (File, 0);
  if (EFI_ERROR (Status)) {
    File->Close (File);
  } else {
    *EmptyFile = File;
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


// Every file that is read here is much smaller. The limit keeps a damaged
// volume from using up the memory.
#define FILE_READ_MAX_SIZE  SIZE_16MB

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
  if ((FileInfo->FileSize == 0) || (FileInfo->FileSize > FILE_READ_MAX_SIZE) ||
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


/** Load and start the Windows boot manager. It changes LoadOptions in place.
    Image receives the handle of an image that can still be loaded
    afterwards. The caller unloads it. **/
EFI_STATUS
Launch (
  IN  EFI_HANDLE  Device,
  IN  CHAR16      *FilePath,
  IN  CHAR16      *LoadOptions OPTIONAL,
  IN  VOID        (*WaitForEnterCallback) (BOOLEAN),
  OUT EFI_HANDLE  *Image
  )
{
  EFI_STATUS                  Status;
  EFI_DEVICE_PATH_PROTOCOL    *FilePathOnDevice;
  EFI_LOADED_IMAGE_PROTOCOL   *ImageInfo;

  //
  // Try to load the image first.
  //
  *Image = NULL;
  FilePathOnDevice = FileDevicePath (Device, FilePath);
  if (FilePathOnDevice == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = gBS->LoadImage (TRUE, gImageHandle, FilePathOnDevice, NULL, 0, Image);
  FreePool (FilePathOnDevice);
  if (EFI_ERROR (Status)) {
    // Only a policy rejection still returns an allocated, non-startable image.
    if (Status != EFI_SECURITY_VIOLATION) {
      *Image = NULL;
    }
    PrintError (L"Unable to load '%s' (error: %r)\n", FilePath, Status);
    return Status;
  }
  PrintDebug (L"Loaded '%s'\n", FilePath);

  //
  // Make sure this is a valid EFI loader.
  //
  Status = gBS->HandleProtocol (*Image, &gEfiLoadedImageProtocolGuid, (VOID **)&ImageInfo);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((ImageInfo->ImageCodeType != EfiLoaderCode) || (ImageInfo->ImageSize > MAX_UINTN) ||
      EFI_ERROR (CheckBootMgrGuid ((UINT8 *)ImageInfo->ImageBase, (UINTN)ImageInfo->ImageSize))) {
    PrintError (L"Expected a Windows boot manager image\n");
    return EFI_UNSUPPORTED;
  }
  PrintDebug (L"Found the Windows boot manager GUID\n");

  if (LoadOptions != NULL) {
    PrintDebug (L"Load options: %s\n", LoadOptions);
    ImageInfo->LoadOptions     = LoadOptions;
    ImageInfo->LoadOptionsSize = (UINT32)StrSize (LoadOptions);
  }

  if (WaitForEnterCallback != NULL) {
    WaitForEnterCallback (TRUE);
  }

  //
  // Launch!
  //
  Status = gBS->StartImage (*Image, NULL, NULL);
  if (EFI_ERROR (Status)) {
    // Firmware can refuse to start an image, which then stays loaded.
    PrintError (L"Unable to start image (error: %r)\n", Status);
  } else {
    // Firmware has unloaded the application when it returned.
    *Image = NULL;
  }

  return Status;
}
