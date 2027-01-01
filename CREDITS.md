# Credits

UefiSeven builds on the work of others.

## Research

- **Geoff Chappell** documented the x86 BIOS emulator in the Windows HAL:
  which parts of the first megabyte it shadows, how it treats port I/O, and
  how the HAL resets the display through INT 10h. UefiSeven's choice of
  handler location and of where to keep the current video mode follows from
  his analysis. See <https://www.geoffchappell.com/studies/windows/km/hal/api/x86bios/index.htm>
  and [docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md).

## Code and projects

- The original **VgaShim** project, from which UefiSeven descends.
- The **OVMF** project, whose VBE shim introduced the idea of a minimal
  INT 10h handler for Windows 7.
- The **EDK II** project, which provides the build environment and libraries.
