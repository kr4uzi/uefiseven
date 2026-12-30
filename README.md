# UefiSeven
## Summary
UefiSeven is an efi module that enables Windows 7 to boot under UEFI Class 3 systems.

Windows 7 can require BIOS video services even during a UEFI boot.
UefiSeven preserves an existing INT 10h handler by default. When the
vector is empty, it can provide a small VBE handler without enabling CSM
or installing a Windows driver.

UefiSeven requests the first 4 KiB of physical memory for the interrupt
vector table. If successful, it holds that page through Windows Boot Manager
even when video setup is skipped. On OVMF 2025.02, releasing it early
reproduced boot error `0xc000000d` with an empty INT 10h vector. The handler
and VBE data use separate memory.

UefiSeven prefers the monitor’s advertised resolution if GOP supports it.
Otherwise it keeps the current usable firmware mode. It exposes the full
framebuffer with its real pitch and color order. VBE/DDC can return a
validated EDID base block from the selected output. Linear VBE needs the
visible surface, including scanline padding, to fit below 4 GiB.

If no linear mode fits, UefiSeven can still offer 640×480 planar VGA on
a supported adapter. This uses the legacy VGA aperture at `0xA0000` and
leaves the high framebuffer in place. Both VBE tables stay empty. This
fallback requires a reserved handler page and active VGA routing. It
cannot provide high-resolution output or help a GPU without VGA ports.

The handler normally occupies one reserved page below 640 KiB. At
`ExitBootServices` it reads the physical output’s final mode, since the
Windows loader can change resolution independently of the UEFI console.
If low memory is exhausted, the legacy video ROM location is a fallback
with a fixed mode table. That fallback cannot track later mode changes.

Windows 7 requests legacy mode 12h for the stop screen. On supported
adapters the handler programs 640×480, 16-color planar VGA on that
request. Normal startup with a linear VBE mode keeps the GOP resolution.
UefiSeven recognizes QEMU standard VGA automatically.
See [settings](#settings-and-diagnostics) for
experimental support on other VGA adapters.

Int10h handler comes with a macro, when enabled before compiling, that will enable serial console output which can be used to debug the handler itself.

## Secure Boot

Use the [Windows PowerShell signing steps](SecureBoot/README.md) to create a
local signing key and sign UefiSeven. For an existing x64 installation the
[shim and MOK route](SecureBoot/MOK.md) stages files on the internal EFI
partition and requests owner approval at the next boot. It keeps the Windows
files in place. The replacement instructions below apply to direct boot only.

## Installing Windows 7 x64

UefiSeven runs before the original Windows boot manager. Keep a separate
backup of both bootloaders and a way to boot recovery media. Use the **X64**
build for both steps. The file built from source is named `UefiSeven.efi`.

| When | Directory | Rename the existing Windows file to | Install UefiSeven as |
| --- | --- | --- | --- |
| Before starting Setup | USB drive `\EFI\Boot\` | `bootx64.original.efi` | `bootx64.efi` |
| Before the first boot from disk | Target disk EFI System Partition `\EFI\Microsoft\Boot\` | `bootmgfw.original.efi` | `bootmgfw.efi` |

1. Start with UEFI-bootable Windows 7 x64 media. Check for the original
   `\EFI\Boot\bootx64.efi` before changing anything. If it is missing,
   prepare compatible UEFI media first. The shim cannot replace that file's function.
2. Apply the USB row. Boot the USB in UEFI mode and let Setup copy and expand
   the Windows files. Wait until Setup requests its first restart.
3. At that restart, use the firmware boot menu to enter a UEFI shell or
   separate recovery environment. Locate the target disk's FAT EFI System
   Partition. It is normally hidden and separate from the Windows partition.
   Verify the disk and directory before applying the second row.
4. Boot **Windows Boot Manager** on the target disk to continue Setup.

If a `.original.efi` already exists, verify the backup before making changes.
To undo a step, restore the original Windows file to its original name in
the corresponding directory. On multi-boot systems the installed Windows
boot manager can be shared by several installations.

## Settings and diagnostics

Place [UefiSeven.ini](UefiSeven.ini) beside the copy that actually runs.
The USB and installed copies have separate settings. Set `logfile=1` to
write `UefiSeven.log` in that directory. It must be writable. Each launch
starts a new log, so save the previous one first. Use `verbose=1` for
on-screen diagnostics if the medium is read-only.

A missing-loader message identifies the path the firmware tried to load.
Check the backup name in the matching row above. A successful video
handler check only confirms that UefiSeven reached that stage.

### Experimental VGA mode 12h

Set `legacy_vga=1` in the existing `[config]` section to try mode 12h
for crash graphics or a high framebuffer on a physical VGA adapter.
Leave `force_fakevesa=0` to preserve any existing firmware handler.
To revert, set `legacy_vga=0` or remove the
key. Neither setting changes automatic detection of QEMU standard VGA.

Check `Mode 12h candidate` in the log. The opt-in requires one enabled
PCI VGA decoder, firmware-reported VGA I/O and memory routing, a PCI
memory range covering the GOP framebuffer, and a handler in reserved
RAM. If the loader moves the framebuffer or it outgrows that range,
UefiSeven disables the switch at handoff.

The standard path writes only legacy VGA registers. It relies on the GPU
already routing VGA output to the monitor. The Cirrus CL-GD5446 also
needs its extended graphics mode disabled. Only QEMU standard VGA uses
the Bochs DISPI ports. On the experimental paths, switching to mode 12h
is a one-way operation intended for a stop screen. Windows can also
request it during startup, which may leave the display unusable until
reboot. Try the setting on removable media first.
Physical GPUs are unverified. Firmware alone cannot supply missing VGA
hardware or guarantee that the monitor shows the VGA planes.

## Build instructions

Follow [the Linux build instructions](build_uefiseven.txt) with the pinned EDK II tree.
Use X64 for Windows 7 x64. IA32 builds a 32-bit EFI application for testing
with a matching loader on 32-bit firmware. Windows 7 x86 has no native UEFI
loader. Building the shim for IA32 cannot boot an X64 Windows loader on
32-bit firmware.

## Optional Windows PE 3.1 boot test

[create_pe31.py](tests/create_pe31.py) builds a new x64 UEFI test disk.
It downloads about 559 MiB from Microsoft on the first run. The script
requests four byte ranges from the [English AIK supplement](https://www.microsoft.com/en-us/download/details.aspx?id=5188)
and the x64 [KB5073695 package](https://www.catalog.update.microsoft.com/Search.aspx?q=KB5073695).
It verifies SHA-256 hashes before use and caches the downloads under
`~/.cache/uefiseven/pe31` (override with `--cache`).

Use Python 3.11+, `cabextract`, `wimlib-imagex`, `mtools` and
[ms-delta](https://github.com/CaddyGlow/ms-delta) for the three PA30 deltas.
With Rust 1.99+ and the X64 build available, run the following from the repository root.

```sh
cargo install ms-delta --version 0.1.0 --locked --features cli
python3 tests/create_pe31.py ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi pe31.img
```

The output is a 257 MiB raw disk. UefiSeven runs as `EFI/Boot/bootx64.efi`
and loads the update's `bootmgfw.efi` (6.1.7601.27515) as `bootx64.original.efi`.
The same Microsoft file goes into `EFI/Microsoft/Boot` and the test WIM's
`Windows/Boot/EFI` directory. The script leaves the kernel, `winload.efi`,
VGA driver and BCD settings intact. It never signs UefiSeven or enrolls keys.

For a local QEMU run on Linux with OVMF, use a private copy of the variables.
This example runs with Secure Boot off.

```sh
vars=$(mktemp)
cp /usr/share/OVMF/OVMF_VARS_4M.fd "$vars"
qemu-system-x86_64 -machine q35,accel=tcg -cpu Nehalem -smp 2 -m 1536 \
  -nic none -no-reboot -vga std -serial stdio -monitor none \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive "if=pflash,format=raw,file=$vars" -drive if=ide,format=raw,file=pe31.img
rm -f "$vars"
mtype -i pe31.img@@1M ::/EFI/Boot/UefiSeven.log
```

Look for `UEFISEVEN_WPEINIT_0` on COM1 and a visible command prompt.
The marker confirms that WinPE ran `startnet.cmd` and `wpeinit` returned zero.
Score display output separately by checking the prompt and typed text.
Crash graphics require their own test with a readable, expected stop code
in a disposable VM. Neither the serial marker nor a working desktop proves it.
WinPE loads its built-in `msports.inf` to bind the serial port. A missing marker
can also mean a serial port problem. Use the log to confirm which handler ran.
For an automated display test, use a fresh disk and an OVMF build with an
empty INT 10h vector, such as Debian OVMF 2025.02. Install QEMU, OVMF,
`mtools`, ImageMagick and English Tesseract OCR, then run the following.

```sh
python3 tests/smoke_pe31_display.py pe31.img --screenshot notepad.ppm
```

The test works on copies of the disk and firmware variables. It checks the
guest vector against the log, compares VBE geometry with QEMU’s screen,
types into Notepad and checks its Find dialog. With an already signed disk
and matching pre-enrolled firmware variables, add
`--secure-boot --vars /path/to/vars.fd` to require `SecureBoot=1`.

To check crash graphics independently, install `python3-hivex` and
`wimtools` and use the distribution's Python on the same fresh disk.

```sh
/usr/bin/python3 tests/smoke_pe31_display.py pe31.img --crash-screen --screenshot stop.ppm
```

This deliberately stops the isolated VM. It enables the Windows keyboard
crash shortcut only in the temporary copy of the WinPE image. After the
serial marker, it sends the shortcut to the guest and checks for a
640×480 frame with the manual crash message and `STOP: 0x000000E2`.
It does not require a working desktop. The same Secure Boot options apply.

To exercise the additional VGA path with a second controller, run

```sh
/usr/bin/python3 tests/smoke_pe31_display.py pe31.img --cirrus --crash-screen --screenshot cirrus.ppm
```

`--cirrus` selects the emulated CL-GD5446 and sets `legacy_vga=1` in
the temporary disk copy. It checks the selected adapter in the EFI log.
The loader can select a 24-bit mode on this card. In that case the
handler withdraws its 32-bit VBE mode. The crash test still requires a
readable stop screen. Omit `--crash-screen` to test Notepad separately.
With the VBE tables cleared, the Cirrus desktop test requires a 640×480
VGA frame and the same visible text and dialog as the linear mode test.

**Framebuffer above 4 GiB.** Stock QEMU 10.0 standard VGA has a 32-bit
BAR 0. For this test only, build QEMU with
`PCI_BASE_ADDRESS_MEM_TYPE_64 | PCI_BASE_ADDRESS_MEM_PREFETCH` as the
flags for [BAR 0 in pci_std_vga_realize](https://github.com/qemu/qemu/blob/v10.0.0/hw/display/vga-pci.c#L253).
Put that build first on `PATH` and use OVMF 2025.02 with Q35.

```sh
python3 tests/smoke_pe31_display.py pe31.img --high-vga --screenshot high-desktop.ppm
/usr/bin/python3 tests/smoke_pe31_display.py pe31.img --high-vga --crash-screen --screenshot high-stop.ppm
```

Both tests check that the firmware log and QEMU agree on the 64-bit
BAR address at or above 4 GiB and that all 512 VBE bytes are zero.
They verify Notepad and the stop screen independently. To exercise a
nonzero low half on this setup, append `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=64`
and `-device pci-testdev,membar=32M` to the QEMU command via a wrapper.

**Hardware limit.** This test passes with QEMU standard VGA and CSM off.
Use `--no-vga` to repeat it with only a Bochs MMIO display. The stock
WinPE 3.1 VGA driver probes legacy VGA registers before querying VBE.
The Bochs run reaches the serial marker but fails the screen check.
The EFI handler cannot provide missing hardware registers.

A Secure Boot test additionally requires firmware that trusts both UefiSeven
and the Microsoft loader. This loader uses Microsoft Windows Production PCA
2011. Check the VM's trust and revocation databases separately.

## Tests

GitHub Actions runs these checks on each pull request.

- `python3 tests/test_int10h.py -v` requires NASM and Python Unicorn 2.1.4.
  It emulates the assembled handler at both addresses, including VBE/DDC,
  invalid requests, a withdrawn mode, interrupt returns, shared mode 12h
  register writes, adapter-specific ports and linear mode restoration.
- `bash tests/test_efi.sh ../edk2` checks the production file, loader and display
  code with mock EFI services and sanitizers on x86-64 Linux. It also checks
  page-zero ownership and vector preservation at handoff and on return when
  no GOP is usable or firmware already owns the page. The display tests cover
  the complete path from GOP selection to VBE tables, including multiple
  outputs, EDID validation, padded rows, stale console modes, loader changes
  and PCI checks for safe access to legacy VGA ports.
- `bash tests/smoke_ovmf.sh ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi`
  boots a disposable FAT disk under QEMU, checks that the firmware video
  handler is preserved and verifies the missing-loader log.
  Ubuntu packages are `mtools`, `ovmf` and `qemu-system-x86`.

CI also signs the X64 build with a disposable Windows key, tests enrollment
against simulated firmware variables and boots the signed image in a Secure Boot
OVMF VM that rejects an unsigned next stage. These tests use no Windows boot
files. Verify actual hardware and the Windows boot manager separately.

## Credits

* Original VgaShim project
* OVMF project
* EDK II project
