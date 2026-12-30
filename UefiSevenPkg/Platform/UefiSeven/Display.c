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

#include "Display.h"
#include "Util.h"
#include <Protocol/EdidActive.h>

STATIC EFI_HANDLE  mVbeOutput;


/**
  -----------------------------------------------------------------------------
  Local method implementations.
  -----------------------------------------------------------------------------
**/


/** Snapshot the active physical mode. GOP owns both Mode and Info. **/
BOOLEAN
ReadGopMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop
  )
{
  CONST EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE    *Mode;
  CONST EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;

  // SetMode may replace either pointer, even on an unsuccessful switch.
  ZeroMem (&mDisplayInfo, sizeof (mDisplayInfo));
  mDisplayInfo.Initialized = TRUE;
  if ((Gop == NULL) || (Gop->Mode == NULL)) {
    return FALSE;
  }

  Mode = Gop->Mode;
  if ((Mode->Info == NULL) || (Mode->SizeOfInfo < sizeof (*Info)) ||
      (Mode->Mode >= Mode->MaxMode)) {
    return FALSE;
  }

  Info = Mode->Info;
  mDisplayInfo.GOP                   = Gop;
  mDisplayInfo.Protocol              = GOP;
  mDisplayInfo.AdapterFound          = TRUE;
  mDisplayInfo.HorizontalResolution  = Info->HorizontalResolution;
  mDisplayInfo.VerticalResolution    = Info->VerticalResolution;
  mDisplayInfo.PixelFormat           = Info->PixelFormat;
  mDisplayInfo.PixelsPerScanLine     = Info->PixelsPerScanLine;
  mDisplayInfo.FrameBufferBase       = Mode->FrameBufferBase;
  mDisplayInfo.FrameBufferSize       = Mode->FrameBufferSize;
  return TRUE;
}


/**
  Scans the system for Graphics Output Protocol (GOP) and
  Universal Graphic Adapter (UGA) compatible adapters/GPUs.
  If one is found, vital information about its video mode is
  retrieved and stored for later use.

  @retval EFI_SUCCESS     An adapter was found and its current
                          mode parameters stored in mDisplayInfo
                          global variable.
  @retval other           No compatible adapters were found or
                          their mode parameters could not be
                          retrieved.

**/
EFI_STATUS
InitializeDisplay (
  VOID
  )
{
  EFI_STATUS    Status;
  UINT32        Temp1;
  UINT32        Temp2;

  // Sets AdapterFound = FALSE and Protocol = NONE
  ZeroMem (&mDisplayInfo, sizeof (DISPLAY_INFO));

  //
  // Try a GOP adapter first.
  //
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&mDisplayInfo.GOP);
  if (EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mDisplayInfo.GOP);
  }
  if (!EFI_ERROR (Status) && ReadGopMode (mDisplayInfo.GOP)) {
    return EFI_SUCCESS;
  }

  //
  // Try a UGA adapter.
  //
  mDisplayInfo.GOP = NULL;
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiUgaDrawProtocolGuid, (VOID **)&mDisplayInfo.UGA);
  if (EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&gEfiUgaDrawProtocolGuid, NULL, (VOID **)&mDisplayInfo.UGA);
  }
  if (!EFI_ERROR (Status)) {
    PrintDebug (L"Found a UGA display adapter\n");
    Status = mDisplayInfo.UGA->GetMode (
                                  mDisplayInfo.UGA,
                                  &mDisplayInfo.HorizontalResolution,
                                  &mDisplayInfo.VerticalResolution,
                                  &Temp1,
                                  &Temp2
                                  );
    if (EFI_ERROR (Status)) {
      PrintError (L"Unable to get current UGA mode (error: %r)\n", Status);
      mDisplayInfo.UGA = NULL;
      goto Exit;
    } else {
      PrintDebug (L"Received current UGA mode information\n");
    }

    mDisplayInfo.PixelFormat   = PixelBlueGreenRedReserved8BitPerColor; // default for UGA
    // TODO: find framebuffer base
    // TODO: find scanline length
    // https://github.com/coreos/grub/blob/master/grub-core%2Fvideo%2Fefi_uga.c
    mDisplayInfo.Protocol      = UGA;
    mDisplayInfo.AdapterFound  = TRUE;
  } else {
    PrintDebug (L"UGA display adapter not found\n");
  }

  Exit:

  if (!mDisplayInfo.AdapterFound) {
    PrintError (L"No display adapters found\n", Status);
  }

  mDisplayInfo.Initialized    = TRUE;

  return Status;
}


/**
  Calculates the x and y coordinates so that the given image
  would be displayed in screen center at the current resolution.
  Image width and height are given explicitly to allow for arbitrary
  calculations useful for sprites.

  @param[in] ImageWidth   Image width.
  @param[in] ImageHeight  Image height.
  @param[out] PositionX   Screen X coordinate of the top left corner
                          of the centered image.
  @param[out] PositionX   Screen Y coordinate of the top left corner
                          of the centered image.

  @retval EFI_SUCCESS     Screen center values were successfully
                          calculated for the current resolution
                          and specified image.
  @retval other           Either no graphics adapter was found,
                          the image was too big to fit on the
                          screen at current resolution or some
                          other problem was encountered.

**/
EFI_STATUS
CalculatePositionForCenter (
  IN  UINTN   ImageWidth,
  IN  UINTN   ImageHeight,
  OUT UINTN   *PositionX,
  OUT UINTN   *PositionY
  )
{
  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintDebug (L"No display adapters found, unable to calculate centered position\n");
    return EFI_DEVICE_ERROR;
  }

  if ((ImageWidth == 0) || (ImageHeight == 0)
    || (ImageWidth > mDisplayInfo.HorizontalResolution)
    || (ImageHeight > mDisplayInfo.VerticalResolution)
    )
  {
    PrintDebug (L"Wrong image size (%ux%u) for this screen resolution (%ux%u)\n",
      ImageWidth, ImageHeight, mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution);
    return EFI_INVALID_PARAMETER;
  }

  *PositionX = (mDisplayInfo.HorizontalResolution / 2) - (ImageWidth / 2);
  *PositionY = (mDisplayInfo.VerticalResolution / 2) - (ImageHeight / 2);

  if ((*PositionX + ImageWidth) > mDisplayInfo.HorizontalResolution) {
    *PositionX = mDisplayInfo.HorizontalResolution - ImageWidth;
  }
  if ((*PositionY + ImageHeight) > mDisplayInfo.VerticalResolution) {
    *PositionY = mDisplayInfo.VerticalResolution - ImageHeight;
  }

  //PrintDebug (L"Top left corner position for centered image: %u,%u\n", *PositionX, *PositionY);

  return EFI_SUCCESS;
}


/**
  -----------------------------------------------------------------------------
  Exported method implementations.
  -----------------------------------------------------------------------------
**/

/**
  Performs the initial scan for graphics adapters if one
  has not been performed yet and returns a simple TRUE/FALSE
  information if one has been found and information about
  it is ready for use in the global mDisplayInfo variable.

  @retval TRUE    An adapter has been found and its current
                  mode parameters stored in mDisplayInfo
                  global variable.
  @retval other   No compatible adapters were found or
                  their mode parameters could not be
                  retrieved.

**/
EFI_STATUS
EnsureDisplayAvailable (
  VOID
  )
{
  if (!mDisplayInfo.Initialized) {
    InitializeDisplay ();
  }
  return (mDisplayInfo.AdapterFound && (mDisplayInfo.Protocol != NONE)) ? EFI_SUCCESS : EFI_NOT_FOUND;
}


/** Validate both queried and active modes before using 16-bit VBE fields. **/
STATIC
BOOLEAN
UsableLayout (
  IN UINT32                     Width,
  IN UINT32                     Height,
  IN UINT32                     PixelsPerScanLine,
  IN EFI_GRAPHICS_PIXEL_FORMAT  Format
  )
{
  return (Width != 0) && (Height != 0) &&
         (PixelsPerScanLine >= Width) && (PixelsPerScanLine <= MAX_UINT16 / 4) &&
         (Height <= MAX_UINT16) &&
         ((Format == PixelBlueGreenRedReserved8BitPerColor) ||
          (Format == PixelRedGreenBlueReserved8BitPerColor));
}


/** Try an exact timing, or any usable mode if no timing was supplied. **/
EFI_STATUS
SwitchVideoMode (
  IN UINTN  Width,
  IN UINTN  Height
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL          *Gop;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  EFI_STATUS                            Result;
  UINTN                                 Size;
  UINT32                                Index;
  UINT32                                MaxMode;
  UINT32                                Original;
  BOOLEAN                               Match;
  BOOLEAN                               AnyMode;

  Gop = mDisplayInfo.GOP;
  if (!ReadGopMode (Gop) || (Gop->QueryMode == NULL) || (Gop->SetMode == NULL)) {
    return EFI_UNSUPPORTED;
  }
  AnyMode = (Width == 0) && (Height == 0);
  if (CanDescribeVbeMode () && (AnyMode || MatchCurrentResolution (Width, Height))) {
    return EFI_SUCCESS;
  }

  Result = EFI_UNSUPPORTED;
  MaxMode = Gop->Mode->MaxMode;
  // Restore a usable high GOP mode too if no mode fits the VBE address.
  Original = GopFrameFits (MAX_UINT64) ? Gop->Mode->Mode : MaxMode;
  for (Index = 0; Index < MaxMode; Index++) {
    Info = NULL;
    Size = 0;
    if (EFI_ERROR (Gop->QueryMode (Gop, Index, &Size, &Info)) || (Info == NULL)) {
      continue;
    }
    Match = (Size >= sizeof (*Info)) &&
            (AnyMode || ((Info->HorizontalResolution == Width) && (Info->VerticalResolution == Height))) &&
            UsableLayout (Info->HorizontalResolution, Info->VerticalResolution,
                          Info->PixelsPerScanLine, Info->PixelFormat);
    FreePool (Info);
    if (!Match) {
      continue;
    }

    // Only the active mode reports the actual framebuffer address and size.
    Result = Gop->SetMode (Gop, Index);
    if (!ReadGopMode (Gop)) {
      Result = EFI_DEVICE_ERROR;
      break;
    }
    if (!EFI_ERROR (Result)) {
      if (CanDescribeVbeMode () && (AnyMode || MatchCurrentResolution (Width, Height))) {
        return EFI_SUCCESS;
      }
      Result = EFI_UNSUPPORTED;
    }
  }
  if ((Original < MaxMode) && !CanDescribeVbeMode ()) {
    Gop->SetMode (Gop, Original);
    ReadGopMode (Gop);
  }
  return Result;
}


/** Validate the whole visible surface, including scanline padding. **/
BOOLEAN
GopFrameFits (
  IN UINT64  LastAddress
  )
{
  UINT32 Pitch;
  UINT32 Bytes;

  if ((mDisplayInfo.Protocol != GOP) ||
      !UsableLayout (mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution,
                     mDisplayInfo.PixelsPerScanLine, mDisplayInfo.PixelFormat)) {
    return FALSE;
  }

  // Both factors fit in 16 bits.
  Pitch = mDisplayInfo.PixelsPerScanLine * 4;
  Bytes = Pitch * mDisplayInfo.VerticalResolution;
  return (mDisplayInfo.FrameBufferBase != 0) &&
         (mDisplayInfo.FrameBufferBase <= LastAddress) &&
         (Bytes - 1 <= LastAddress - mDisplayInfo.FrameBufferBase) &&
         (mDisplayInfo.FrameBufferSize >= Bytes);
}


BOOLEAN
CanDescribeVbeMode (
  VOID
  )
{
  return GopFrameFits (MAX_UINT32);
}


/** Only use the active EDID from the same handle as the framebuffer. **/
STATIC
CONST UINT8 *
ActiveEdid (
  IN EFI_HANDLE  Handle
  )
{
  STATIC CONST UINT8        Header[] = { 0, 255, 255, 255, 255, 255, 255, 0 };
  EFI_EDID_ACTIVE_PROTOCOL  *Edid;
  EFI_STATUS                Status;
  UINTN                     Index;
  UINT8                     Sum;

  Edid = NULL;
  Status = gBS->HandleProtocol (Handle, &gEfiEdidActiveProtocolGuid, (VOID **)&Edid);
  if (EFI_ERROR (Status) || (Edid == NULL) || (Edid->Edid == NULL) ||
      (Edid->SizeOfEdid < EDID_BLOCK_SIZE) || (Edid->Edid[18] != 1) ||
      (CompareMem (Edid->Edid, Header, sizeof (Header)) != 0)) {
    return NULL;
  }

  Sum = 0;
  for (Index = 0; Index < EDID_BLOCK_SIZE; Index++) {
    Sum += Edid->Edid[Index];
  }
  return (Sum == 0) ? Edid->Edid : NULL;
}


STATIC
EFI_GRAPHICS_OUTPUT_PROTOCOL *
OutputGop (
  IN EFI_HANDLE  Handle
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;

  Gop = NULL;
  if ((Handle == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop))) {
    return NULL;
  }
  return Gop;
}


/** Cache the base block for INT 10h without advertising unavailable extensions. **/
VOID
CopyVbeEdid (
  OUT UINT8  *Block
  )
{
  CONST UINT8  *Data;

  if ((mVbeOutput == NULL) || (OutputGop (mVbeOutput) != mDisplayInfo.GOP)) {
    return;
  }
  Data = ActiveEdid (mVbeOutput);
  if (Data != NULL) {
    CopyMem (Block, Data, EDID_BLOCK_SIZE);
    Block[127] += Block[126];
    Block[126] = 0;
  }
}


/** Use the preferred timing if the monitor supplies a progressive one. **/
STATIC
BOOLEAN
TryVbeOutput (
  IN EFI_HANDLE  Handle
  )
{
  CONST UINT8  *Data;
  UINTN        Width;
  UINTN        Height;

  if (!ReadGopMode (OutputGop (Handle))) {
    return FALSE;
  }

  Width = Height = 0;
  Data = ActiveEdid (Handle);
  // EDID 1.x, preferred timing flag, nonzero pixel clock and no interlace.
  if ((Data != NULL) && ((Data[24] & BIT1) != 0) && ((Data[54] | Data[55]) != 0) &&
      ((Data[71] & BIT7) == 0)) {
    Width  = Data[56] | ((Data[58] & 0xF0) << 4);
    Height = Data[59] | ((Data[61] & 0xF0) << 4);
  }
  if ((Width != 0) && (Height != 0)) {
    SwitchVideoMode (Width, Height);
  }
  if (!CanDescribeVbeMode ()) {
    SwitchVideoMode (0, 0);
    if (!CanDescribeVbeMode ()) {
      // Remember the first high output but prefer any usable linear VBE
      // mode. Only the PCI checks in BuildVbeImage can enable planar VGA.
      if ((mVbeOutput == NULL) && GopFrameFits (MAX_UINT64)) {
        mVbeOutput = Handle;
      }
      return FALSE;
    }
  }
  mVbeOutput = Handle;
  return TRUE;
}


/** Prefer the console. A console splitter may be BLT-only, so also check
    physical outputs, trying those with active EDID before the others. **/
EFI_STATUS
PrepareVbeDisplay (
  VOID
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Output;
  EFI_PHYSICAL_ADDRESS          ConsoleBase;
  BOOLEAN                       Splitter = FALSE;
  EFI_HANDLE                    *Handles;
  EFI_STATUS                    Status;
  UINTN                         Count;
  UINTN                         Index;
  UINTN                         Pass;

  mVbeOutput = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    TryVbeOutput (gST->ConsoleOutHandle);
    return (mVbeOutput != NULL) ? EFI_SUCCESS : Status;
  }

  // The console splitter can retain a stale mode when a loader programs
  // the physical display directly. Prefer the GOP backing that console.
  ConsoleBase = ReadGopMode (OutputGop (gST->ConsoleOutHandle)) ? mDisplayInfo.FrameBufferBase : 0;
  for (Index = 0; (ConsoleBase != 0) && (Index < Count); Index++) {
    Output = OutputGop (Handles[Index]);
    if ((Handles[Index] != gST->ConsoleOutHandle) && (Output != NULL) && (Output->Mode != NULL) &&
        (Output->Mode->FrameBufferBase == ConsoleBase)) {
      Splitter = TRUE;
      if (TryVbeOutput (Handles[Index])) {
        goto Found;
      }
    }
  }
  if (!Splitter && TryVbeOutput (gST->ConsoleOutHandle)) {
    goto Found;
  }
  for (Pass = 0; Pass < 2; Pass++) {
    for (Index = 0; Index < Count; Index++) {
      if ((Handles[Index] != gST->ConsoleOutHandle) && (Handles[Index] != mVbeOutput) &&
          ((ActiveEdid (Handles[Index]) != NULL) == (Pass == 0)) && TryVbeOutput (Handles[Index])) {
        goto Found;
      }
    }
  }
  FreePool (Handles);
  if ((mVbeOutput != NULL) && ReadGopMode (OutputGop (mVbeOutput)) && GopFrameFits (MAX_UINT64)) {
    return EFI_SUCCESS;
  }
  return EFI_UNSUPPORTED;

Found:
  FreePool (Handles);
  return EFI_SUCCESS;
}


/**
  Prints important information about the currently running video
  mode. Initializes adapters if they have not yet been detected.

**/
VOID
PrintVideoInfo (
  VOID
  )
{
  UINT32                                MaxMode;
  UINT32                                i;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *ModeInfo;
  UINTN                                 SizeOfInfo;
  EFI_STATUS                            Status;

  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintDebug (L"No display adapters found, unable to print display information\n");
    return;
  }

  PrintDebug (L"Current mode:\n");
  PrintDebug (L"  HorizontalResolution = %u\n", mDisplayInfo.HorizontalResolution);
  PrintDebug (L"  VerticalResolution = %u\n", mDisplayInfo.VerticalResolution);
  PrintDebug (L"  PixelFormat = %u\n", mDisplayInfo.PixelFormat);
  PrintDebug (L"  PixelsPerScanLine = %u\n", mDisplayInfo.PixelsPerScanLine);
  PrintDebug (L"  FrameBufferBase = %Lx\n", mDisplayInfo.FrameBufferBase);
  PrintDebug (L"  FrameBufferSize = %u\n", mDisplayInfo.FrameBufferSize);

  // Query available modes.
  if ((mDisplayInfo.Protocol == GOP) && (mDisplayInfo.GOP->QueryMode != NULL)) {
    MaxMode = mDisplayInfo.GOP->Mode->MaxMode;
    PrintDebug (L"Available modes (MaxMode = %u):\n", MaxMode);
    for (i = 0; i < MaxMode; i++) {
      Status = mDisplayInfo.GOP->QueryMode (mDisplayInfo.GOP, i, &SizeOfInfo, &ModeInfo);
      if (!EFI_ERROR (Status) && (ModeInfo != NULL)) {
        if (SizeOfInfo >= sizeof (*ModeInfo)) {
          PrintDebug (L"  Mode%u: %ux%u\n", i, ModeInfo->HorizontalResolution, ModeInfo->VerticalResolution);
        }
        FreePool (ModeInfo);
      }
    }
  }
}

/** Compare the requested timing with the current GOP snapshot. **/
BOOLEAN
MatchCurrentResolution (
  IN UINTN  Width,
  IN UINTN  Height
  )
{
  return (mDisplayInfo.HorizontalResolution == Width) && (mDisplayInfo.VerticalResolution == Height);
}


/**
  Allocates resources for a new in-memory image of the specified
  width and height.

  @param[in] Width        Desired image width.
  @param[in] Height       Desired image height.

  @retval IMAGE *         Pointer to a zero-initialized memory
                          location ready to receive pixel data
                          up to the width and height specified.

**/
IMAGE *
CreateImage (
  IN  UINTN   Width,
  IN  UINTN   Height
  )
{
  IMAGE   *Image;

  if ((Width == 0) || (Height == 0)) {
    return NULL;
  }

  Image = (IMAGE *)AllocatePool (sizeof (IMAGE));
  if (Image == NULL) {
    return NULL;
  }

  Image->Width      = Width;
  Image->Height     = Height;
  Image->PixelData  = (EFI_UGA_PIXEL *)AllocateZeroPool (Width * Height * sizeof (EFI_UGA_PIXEL));
  if (Image->PixelData == NULL) {
    DestroyImage (Image);
    return NULL;
  }

  return Image;
}


/**
  Releases all resouces held by the specified image.

  @param[in] Image        Image whose memory resources are to
                          be released.

**/
VOID
DestroyImage (
  IN  IMAGE   *Image
  )
{
  if (Image != NULL) {
    if (Image->PixelData != NULL) {
      FreePool (Image->PixelData);
    }
    FreePool (Image);
  }
}


/**
  Converts bytes of a bitmap file into a memory representation
  useful for other graphics in-memory operations.

  Any error messages will only be printed on the debug console
  and only the error code returned to caller.

  @param[in] FileData       Pointer to the first byte of file contents.
  @param[in] FileSizeBytes  Total number of bytes available at the
                            specified location.
  @param[out] Result        Pointer to a mermory location holding
                            the address of the image structure
                            and data representing the specified bmp file.

  @retval EFI_SUCCESS       File data was interpreted successfully.
  @retval other             Either the file contained no valid or
                            supported image, no memory could be
                            allocated to hold pixel data or some other
                            problem was encountered.

**/
EFI_STATUS
BmpFileToImage (
  IN  UINT8   *FileData,
  IN  UINTN   FileSizeBytes,
  OUT VOID    **Result
  )
{
  BMP_HEADER      *BmpHeader;
  UINT8           *BmpCurrentPixel;
  UINT8           *BmpCurrentLine;
  UINTN           LineSizeBytes;
  EFI_UGA_PIXEL   *TargetPixel;
  UINTN           x;
  UINTN           y;

  // Sanity checks.
  if (Result == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((FileData == NULL) || (FileSizeBytes < sizeof (BMP_HEADER))) {
    PrintDebug (L"File too small or does not exist\n");
    return EFI_INVALID_PARAMETER;
  }

  BmpHeader = (BMP_HEADER *)FileData;
  if ((BmpHeader->Signature[0] != 'B')
    || (BmpHeader->Signature[1] != 'M')
    || (BmpHeader->CompressionType != 0)  // only support uncompressed...
    || (BmpHeader->BitPerPixel != 24)     // ...24 bits per pixel images
    || (BmpHeader->Width < 1)
    || (BmpHeader->Height < 1)
    )
  {
    return EFI_INVALID_PARAMETER;
  }

  *Result = CreateImage (BmpHeader->Width, BmpHeader->Height);
  if (*Result == NULL) {
    PrintDebug (L"Unable to allocate enough memory for image size %ux%u\n",
      BmpHeader->Width, BmpHeader->Height);
    return EFI_OUT_OF_RESOURCES;
  }

  // Calculate line size and adjust with padding to multiple of 4 bytes.
  LineSizeBytes = BmpHeader->Width * 3; // 24 bits = 3 bytes
  LineSizeBytes += ((LineSizeBytes % 4) != 0)
                      ? (4 - (LineSizeBytes % 4))
                      : 0;

  // Check if we have enough pixel data.
  if (BmpHeader->PixelDataOffset + BmpHeader->Height * LineSizeBytes > FileSizeBytes) {
    PrintDebug (L"Not enough pixel data (%u bytes, expected %u)\n",
      FileSizeBytes, BmpHeader->PixelDataOffset + BmpHeader->Height * LineSizeBytes);
    DestroyImage ((IMAGE *)*Result);
    return EFI_INVALID_PARAMETER;
  }

  // Fill in pixel values.
  BmpCurrentLine = FileData + BmpHeader->PixelDataOffset;
  for (y = 0; y < BmpHeader->Height; y++) {
    BmpCurrentPixel = BmpCurrentLine;
    BmpCurrentLine += LineSizeBytes;
    // jump to the right pixel line; BMP PixelArray is bottom-to-top...
    TargetPixel = ((IMAGE *)*Result)->PixelData + BmpHeader->Width * (BmpHeader->Height - y - 1);
    // ...but thankfully left-to-right
    for (x = 0; x < BmpHeader->Width; x++) {
      TargetPixel->Blue     = *BmpCurrentPixel++;
      TargetPixel->Green    = *BmpCurrentPixel++;
      TargetPixel->Red      = *BmpCurrentPixel++;
      TargetPixel->Reserved = 0;
      TargetPixel++;
    }
  }

  PrintDebug (L"Successfully imported image size %ux%u from bmp file\n",
    ((IMAGE *)*Result)->Width, ((IMAGE *)*Result)->Height);

  return EFI_SUCCESS;
}


/**
  Clears screen in both text and graphics modes.

**/
VOID
ClearScreen (
  VOID
  )
{
  EFI_UGA_PIXEL   FillColor;

  ZeroMem (&FillColor, sizeof (EFI_UGA_PIXEL));

  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintDebug (L"No display adapters found, unable to clear screen\n");
    return;
  }

  SwitchToGraphics (FALSE);

  if (mDisplayInfo.Protocol == GOP) {
    mDisplayInfo.GOP->Blt (
                        mDisplayInfo.GOP,
                        (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)&FillColor,
                        EfiBltVideoFill,
                        0, 0, 0, 0,
                        mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution, 0
                        );
  } else if (mDisplayInfo.Protocol == UGA) {
    mDisplayInfo.UGA->Blt (
                        mDisplayInfo.UGA,
                        &FillColor,
                        EfiUgaVideoFill,
                        0, 0, 0, 0,
                        mDisplayInfo.HorizontalResolution, mDisplayInfo.VerticalResolution, 0
                        );
  }
}


VOID
DrawImage (
  IN  IMAGE   *Image,
  IN  UINTN   DrawWidth,
  IN  UINTN   DrawHeight,
  IN  UINTN   ScreenX,
  IN  UINTN   ScreenY,
  IN  UINTN   SpriteX,
  IN  UINTN   SpriteY
  )
{
  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintDebug (L"No display adapters found, unable to draw image\n");
    return;
  }

  if ((Image == NULL) || (DrawWidth == 0) || (DrawHeight == 0)) {
    PrintDebug (L"No image to draw\n");
    return;
  }
  if (((ScreenX + DrawWidth) > mDisplayInfo.HorizontalResolution)
    || ((ScreenY + DrawHeight) > mDisplayInfo.VerticalResolution)
    )
  {
    PrintDebug (L"Image too big to draw on screen\n");
    return;
  }

  SwitchToGraphics (FALSE);

  if (mDisplayInfo.Protocol == GOP) {
    mDisplayInfo.GOP->Blt (
                        mDisplayInfo.GOP,
                        (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Image->PixelData,
                        EfiBltBufferToVideo,
                        SpriteX, SpriteY, ScreenX, ScreenY,
                        DrawWidth, DrawHeight, 0
                        );
  } else if (mDisplayInfo.Protocol == UGA) {
    mDisplayInfo.UGA->Blt (
                        mDisplayInfo.UGA,
                        (EFI_UGA_PIXEL *)Image->PixelData,
                        EfiUgaBltBufferToVideo,
                        SpriteX, SpriteY, ScreenX, ScreenY,
                        DrawWidth, DrawHeight, 0
                        );
  }
}


VOID
DrawImageCentered (
  IN  IMAGE   *Image
  )
{
  EFI_STATUS  Status;
  UINTN       PositionX;
  UINTN       PositionY;

  if (Image == NULL) {
    return;
  }

  if (EFI_ERROR (EnsureDisplayAvailable ())) {
    PrintDebug (L"No display adapters found, unable to draw centered image\n");
    return;
  }

  Status = CalculatePositionForCenter (Image->Width, Image->Height, &PositionX, &PositionY);
  if (!EFI_ERROR (Status)) {
    DrawImage (Image, Image->Width, Image->Height, PositionX, PositionY, 0, 0);
  }
}


VOID
AnimateImage (
  IN  IMAGE   *Image
  )
{
  EFI_STATUS  Status;
  UINTN       NumFrames;
  UINTN       Frame;
  UINTN       MsPerFrame = 20;
  UINTN       PositionX;
  UINTN       PositionY;

  if (Image == NULL) {
    return;
  }

  if (Image->Width == Image->Height) {
    // animation called by mistake, just show on screen
    DrawImageCentered (Image);
  } else if (Image->Width > Image->Height) {
    // frames are stacked left-to-right
    Status = CalculatePositionForCenter (Image->Height, Image->Height, &PositionX, &PositionY);
    if (EFI_ERROR (Status)) {
      return;
    }
    NumFrames = Image->Width / Image->Height;
    for (Frame = 0; Frame < NumFrames; Frame++) {
      DrawImage (Image, Image->Height, Image->Height, PositionX, PositionY, Frame * Image->Height, 0);
      gBS->Stall (MsPerFrame * 1000);
    }
  } else {
    // frames are stacked top-to-bottom
    Status = CalculatePositionForCenter (Image->Width, Image->Width, &PositionX, &PositionY);
    if (EFI_ERROR (Status)) {
      return;
    }
    NumFrames = Image->Height / Image->Width;
    for (Frame = 0; Frame < NumFrames; Frame++) {
      DrawImage (Image, Image->Width, Image->Width, PositionX, PositionY, 0, Frame * Image->Width);
      gBS->Stall (MsPerFrame * 1000);
    }
  }
}


VOID
SwitchToMode (
  IN  EFI_CONSOLE_CONTROL_SCREEN_MODE   NewMode,
  IN  BOOLEAN                           Force
  )
{
  EFI_CONSOLE_CONTROL_SCREEN_MODE   CurrentMode;
  EFI_STATUS                        Status;
  EFI_CONSOLE_CONTROL_PROTOCOL      *ConsoleControl;

  if ((NewMode != EfiConsoleControlScreenText) && (NewMode != EfiConsoleControlScreenGraphics)) {
    return;
  }

  Status = gBS->LocateProtocol (&gEfiConsoleControlProtocolGuid, NULL, (VOID **)&ConsoleControl);
  if (!EFI_ERROR (Status)) {
    Status = ConsoleControl->GetMode (ConsoleControl, &CurrentMode, NULL, NULL);
    if (Force || (!EFI_ERROR (Status) && (CurrentMode != NewMode))) {
      ConsoleControl->SetMode (ConsoleControl, NewMode);
    }
  }
}


VOID
SwitchToText (
  IN  BOOLEAN   Force
  )
{
  SwitchToMode (EfiConsoleControlScreenText, Force);
}


VOID
SwitchToGraphics (
  IN  BOOLEAN   Force
  )
{
  SwitchToMode (EfiConsoleControlScreenGraphics, Force);
}
