# WinPE 3.1 console and desktop on a GOP framebuffer

**Experimental; validate in disposable VMs first.** This targets the English
WinPE 3.1 x64 desktop on CSM-free UEFI systems. It uses firmware-described
GOP and PCI resources, rather than identifying a particular display device.
The normal builds and WinPE image leave this feature out.

In the control run, Windows reached `wpeinit` and reported success on COM1
while the screen still showed *Starting Windows*. The experimental build
can draw the console and other windows after Windows takes over the machine.

## How the display survives handoff

1. UefiSeven selects a 1024×768 GOP mode. It accepts a page-aligned, 32-bit
   BGR surface with 4096 bytes per scanline. The entire surface must fall
   inside one enabled display controller's firmware-assigned memory BAR;
   the framebuffer can start at an offset within any BAR, below or above
   4 GiB. UefiSeven does not modify PCI resource assignments. A surface
   extending above 4 GiB requires DSDT revision 2 or higher, because the
   DSDT determines the AML interpreter's integer width (ACPI §5.2.11).
   UefiSeven refuses a mapping without that guarantee.
2. UefiSeven publishes a small ACPI SSDT whose private QWordMemory
   descriptor carries the complete 64-bit physical address. The descriptor
   is not a second device resource claim (_CRS); PCI already owns the BAR.
   It starts the Microsoft boot manager. It keeps the normal page-zero allocation, skips VGA ROM writes
   and never installs an INT 10h vector. It makes no GOP calls after
   `ExitBootServices`.
3. WinPE's in-box WmiAcpi driver exposes the table's method. The only
   request is a row number from 0 through 767 and 4096 bytes of pixels.
   The method accepts no address, cannot read pixels back and rejects
   other request sizes. See the [Microsoft ACPI WMI sample](https://github.com/microsoft/Windows-driver-samples/tree/main/wmi/wmiacpi).
4. After `wpeinit`, `startnet.cmd` launches `U7Console.exe` in the background.
   It renders into an offscreen bitmap and sends changed scanlines.
   Windows handles keyboard input, mouse movement and window focus.

## Choose a display mode

- `--gop-console` attaches to the parent command prompt, reads its cells with
  `ReadConsoleOutputW` and draws up to 80 columns and 32 rows in monochrome.
- `--gop-desktop` starts the same helper with `--desktop` as a GUI process.
  It needs no console window or `CONOUT$` handle. In the test VM
  it centers the 800×600 desktop on the 1024×768 surface. Windows reports
  success for a screen `BitBlt` here, but the result contains almost no
  pixels. The helper collects up to 128 visible, non-minimized windows,
  asks each to repaint through `PrintWindow` in stacking order, and draws
  the mouse pointer at its Windows position.

The desktop mode is a reconstruction of GDI windows. It can miss custom
controls, overlays or accelerated content. An application that cannot
repaint on request may appear blank. The helper skips windows that fail
a responsiveness check, although a subsequent repaint can still block.
Both modes need the user-mode helper
inside the WIM, so they cannot show early boot errors or crash screens.
There is no custom kernel driver, testsigning switch or change to `vga.sys`,
`winload.efi` or `ntoskrnl.exe`.

The method relies on the graphics address, mode and ownership staying
fixed. It runs synchronously and the first full repaint takes several
seconds under emulation. Use the specified VM with one adapter, no
hotplug and no additional display driver. Do not install this build on
hardware or a general-purpose Windows installation. A display driver
that manages mode changes and resource lifetimes would be needed there.

## Reproduce

Prepare [EDK II](../../build_uefiseven.txt) and the
[WinPE image prerequisites](../../README.md#optional-windows-pe-31-boot-test).
Also install `acpica-tools`, `gcc-mingw-w64-x86-64-posix`, `openssl`,
`sbsigntool`, `qemu-system-x86`, `ovmf`, `virt-fw-vars` (virt-firmware)
and `tesseract-ocr-eng` with the `tesseract` executable. Use an OVMF build
without its own INT 10h handler and with Microsoft Windows Production PCA
2011 in its Microsoft variable store. The reference environment used
Debian 13 OVMF 2025.02 and QEMU 10.0.13.

Run from the repository root. The build test compiles the opt-in
`UEFI7_PE_GOP=1` application, builds the helper and exercises the ACPI
method in ACPICA's simulated memory. CI also launches paused QEMU guests
to verify that the non-VGA check rejects standard VGA alone and alongside
the Bochs display. These checks need no Windows media.

```sh
bash tests/test_gop.sh ../edk2
out=../edk2/Build/WinPeGop
bash tests/sign_efi.sh "$out/RELEASE_GCC5/X64/UefiSeven.efi" "$out/signed"
```

For the desktop test, install ImageMagick for OCR scaling and run the
following in the same shell. The saved screenshot is the unscaled QEMU
display. The test types `notepad` at the prompt, types into the editor,
switches to the console and back with Alt+Tab, then opens Find with Ctrl+F.

```sh
python3 tests/create_pe31.py "$out/signed/UefiSeven.signed.efi" "$out/desktop.img" \
    --gop-desktop "$out/U7Console.exe"
python3 tests/smoke_gop.py "$out/desktop.img" "$out/signed/UefiSeven.cer" \
    --notepad --screenshot "$out/notepad.ppm"
```

### Test without VGA hardware

Install `libhivex-bin` for `hivexsh` and reuse the desktop image above.

```sh
python3 tests/smoke_gop.py "$out/desktop.img" "$out/signed/UefiSeven.cer" \
    --no-vga --quietboot --notepad --screenshot "$out/notepad-no-vga.ppm"
```

`--no-vga` selects `-vga none -device bochs-display,id=display0,romfile=`.
QMP must report a single Bochs display of PCI class 0380 with only memory
BARs 0 and 2. There is no VGA adapter or video option ROM.

With the original BCD, WinPE reached the prompt and Notepad accepted
input, but the animated Windows logo kept overwriting a 200×200 area
in the middle of the screen. Omit `--quietboot` to reproduce the failed
Find dialog check. The test checks the bottom row twice, three seconds apart.

`--quietboot` verifies the pinned AIK BCD hash and enables the Windows
loader's quietboot setting (26000041) on the disposable disk copy.
The source image, WIM and host boot configuration stay untouched.
This suppresses boot graphics and can hide early boot diagnostics.

### Test a framebuffer above 4 GiB without VGA

Stock QEMU 10.0.13 uses a 32-bit VRAM BAR for bochs-display and a revision-1
DSDT for Q35. For this test only, apply `tests/qemu-high-bochs.patch` to
the QEMU 10.0.13 source, build qemu-system-x86_64, and put that binary first
on PATH. The fixture gives the display a 64-bit VRAM BAR, preserves the
GOP driver's expected MMIO resource index, and exposes revision-2 AML
integers. The test uses stock OVMF and asks it to allocate a 64-bit MMIO
window; a separate test device ensures the high framebuffer has nonzero
low address bits. None of the fixture changes is part of UefiSeven.

```sh
PATH=/path/to/patched-qemu/build:$PATH python3 tests/smoke_gop.py \
    "$out/desktop.img" "$out/signed/UefiSeven.cer" \
    --no-vga --high-framebuffer --quietboot --notepad \
    --screenshot "$out/notepad-high.ppm"
```

In addition to the desktop checks, this test verifies that no VGA
adapter is present, the BAR is 64-bit and above 4 GiB, its address matches
the firmware GOP log and does not move during the desktop test.
QEMU coverage is not a guarantee that the address and mode remain stable
on arbitrary physical GPUs.

### Console only

For the console-only test, use a separate image. This test types `ver`
and checks for the Windows version and a second prompt.

```sh
python3 tests/create_pe31.py "$out/signed/UefiSeven.signed.efi" "$out/pe.img" \
    --gop-console "$out/U7Console.exe"
python3 tests/smoke_gop.py "$out/pe.img" "$out/signed/UefiSeven.cer" \
    --screenshot "$out/console.ppm"
```

The signing directory, disk and screenshot must be new. The test adds the
disposable certificate only to a private copy of OVMF variables. Set
`OVMF_DIR` if `OVMF_CODE_4M.secboot.fd` and `OVMF_VARS_4M.ms.fd` are outside
`/usr/share/OVMF`. It uses a copy of the disk with networking off. QEMU
receives no extra ACPI table. The firmware log must show `SecureBoot=1`
and a successful SSDT install. Both tests check COM1 for a successful
`wpeinit`, require an empty INT 10h vector and read the display with OCR.
