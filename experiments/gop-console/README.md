# WinPE 3.1 command prompt on a GOP framebuffer

**Disposable QEMU guests only.** This experiment targets the English WinPE
3.1 x64 command prompt on Q35 with standard VGA and UEFI firmware without
CSM. The normal builds and WinPE image leave this feature out.

In the control run, Windows reached `wpeinit` and reported success on COM1
while the screen still showed *Starting Windows*. The experimental build
can draw the live console after Windows takes over the machine.

## How the display survives handoff

1. UefiSeven selects a 1024×768 GOP mode. It accepts a page-aligned, 32-bit
   BGR surface with 4096 bytes per scanline, wholly below 4 GiB. Its base
   must match BAR0 on QEMU's standard VGA adapter (PCI 1234:1111).
2. UefiSeven publishes a small ACPI SSDT and starts the Microsoft boot
   manager. It keeps the normal page-zero allocation, skips VGA ROM writes
   and never installs an INT 10h vector. It makes no GOP calls after
   `ExitBootServices`.
3. WinPE's in-box WmiAcpi driver exposes the table's method. The only
   request is a row number from 0 through 767 and 4096 bytes of pixels.
   The method accepts no address, cannot read pixels back and rejects
   other request sizes. See the [Microsoft ACPI WMI sample](https://github.com/microsoft/Windows-driver-samples/tree/main/wmi/wmiacpi).
4. After `wpeinit`, `startnet.cmd` starts U7Console.exe in the existing
   console. It reads the visible cells with `ReadConsoleOutputW`, renders
   text into an offscreen GDI bitmap and sends changed scanlines. The
   original shell and Windows keyboard handling stay in control.

This is a monochrome mirror of one console, up to 80 columns and 32 rows.
It cannot show Setup windows, the desktop, a crash screen or early boot
errors. It requires the user-mode helper inside the WIM. There is no
custom kernel driver, testsigning switch or change to `vga.sys`,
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
method in ACPICA's simulated memory. It runs in CI without Windows media.

```sh
bash tests/test_gop.sh ../edk2
out=../edk2/Build/WinPeGop
bash tests/sign_efi.sh "$out/RELEASE_GCC5/X64/UefiSeven.efi" "$out/signed"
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
and a successful SSDT install. The test checks COM1, reads the INT 10h
vector, waits for a visible prompt, types `ver` through the virtual keyboard
and reads the version and next prompt from the screen with OCR.
