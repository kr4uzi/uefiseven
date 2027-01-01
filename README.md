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
visible surface, including scanline padding, to fit below 4 GiB. Windows
may ignore it on a card without VGA registers, see
[Displays without VGA registers](#displays-without-vga-registers).

If the framebuffer lies above 4 GiB, UefiSeven offers no VBE mode. What
it does instead depends on the card, see
[Framebuffer above 4 GiB](#framebuffer-above-4-gib).

The handler normally occupies one reserved page between 0x90000 and
0x9FFFF. Windows runs INT 10h code on a copy of low memory that leaves
out everything between the BIOS data area and that range.
If no page in that range is free, the legacy video ROM location is a
fallback. UefiSeven makes it writable only through the firmware's legacy
region protocols and checks the copy against memory, not the processor
cache. It is locked again after the copy.

If a step fails, UefiSeven undoes the previous ones and starts the boot
manager without a handler. If the boot manager cannot be started or
returns, the handler is removed too, unless the vector has changed in the
meantime. The reserved page is released, and the vector, the BIOS data area
and the video ROM area hold again what they held before.

Resolution, framebuffer address and the mode 12h permission are in a
16-byte record, which the handler reads on every call. At
`ExitBootServices` UefiSeven reads the physical output’s final mode and
writes the record again, since the Windows loader can change resolution
independently of the UEFI console. The record is in the handler's
reserved page. Only if the handler had to go to the video ROM location,
which is write-protected by then, is the record in the BIOS data area
(0040:00F0) instead. That nothing else uses those 16 bytes before Windows
copies them is an assumption, see
[docs/video-rom-fallback.md](docs/video-rom-fallback.md). A record that
fails its check byte makes the handler offer no mode.

Windows 7 requests legacy mode 12h for the stop screen. While the linear
mode is offered, the handler acknowledges that request without touching
the hardware, so a stop screen is not drawn. UefiSeven has no code for a
particular graphics adapter or virtual machine.

Assemble the handler with `-DDEBUG` to trace its calls on COM1.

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

### Framebuffer above 4 GiB

Firmware with "Above 4G Decoding" (also called "Above 4G MMIO") enabled
can map the display framebuffer at a memory address above 4 GiB. This is
about the address, not the amount of RAM or video memory. VBE describes
a framebuffer with a 32-bit address, so the display support built into
Windows 7 cannot use it. UefiSeven decides by itself what to do. The log
line `Video plan` records the result.

1. **Framebuffer below 4 GiB.** The linear VBE mode is offered. Mode 12h
   stays off and the PCI bus is not examined.
2. **Above 4 GiB, VGA compatible card.** No VBE mode is offered and
   640×480, 16-color mode 12h through the standard VGA registers is made
   available instead. There is no prompt.
3. **Above 4 GiB, no VGA compatible card.** `framebuffer_above_4g` in
   the `[config]` section decides. With `prompt`, the default, UefiSeven
   explains the situation, recommends turning off "Above 4G Decoding" in
   the firmware setup and waits for a key. **S** shuts the computer
   down. **C** continues. With `continue` it continues without asking.
   Windows then starts with no video modes and shows no picture until a
   graphics driver from the GPU vendor is loaded. This path is covered
   by the emulator and host tests only. It has not been verified with
   Windows.

A card counts as VGA compatible only with one enabled PCI VGA decoder,
firmware-reported VGA I/O and memory routing, and a PCI memory range
covering the GOP framebuffer. Adapters are judged by these PCI
properties alone, not by vendor or device ID. If the loader moves the
framebuffer or it outgrows that range, UefiSeven disables mode 12h at
handoff, wherever the handler is. A linear mode that was not offered
before the launch is not offered at handoff either.

The handler writes only the registers of the original IBM VGA
(miscellaneous output, sequencer, CRTC, graphics and attribute
controller). It relies on the adapter leaving its high-resolution mode
when these are programmed and on VGA output reaching the monitor. Many
adapters need a vendor-specific step for that, which UefiSeven does not
perform. This includes QEMU's standard VGA and Cirrus devices, where
the planar picture does not appear. Physical GPUs are unverified.

Switching to mode 12h is one-way. Afterwards VBE function 02h fails,
because standard VGA registers cannot restore the firmware's linear
mode, and function 03h reports mode 12h. The handler records the switch
as the current video mode in the BIOS data area (0040:0049), where
UefiSeven stores FFh when it installs the handler. The handler never
writes to its own memory or to the display record.

### Displays without VGA registers

Some display devices have a framebuffer but no standard VGA registers.
In tests with WinPE 3.1 x64 on such a device, QEMU's Bochs display,
Windows never called the INT 10h handler, although a linear mode below
4 GiB was offered. The stock display driver shows no picture at all
there, not merely no stop screen, until a graphics driver from the GPU
vendor is loaded. The likely reason is that `vga.sys` looks for VGA
hardware before it uses INT 10h. This is inferred, not confirmed. An
installed Windows 7, which also has `vgapnp.sys`, has not been tested. See
[docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md#displays-without-vga-registers).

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

**Hardware limit.** This test passes with QEMU standard VGA and CSM off.
Use `--no-vga` to repeat it with only a Bochs MMIO display. That run
reaches the serial marker but fails the screen check, see
[Displays without VGA registers](#displays-without-vga-registers).

A Secure Boot test additionally requires firmware that trusts both UefiSeven
and the Microsoft loader. This loader uses Microsoft Windows Production PCA
2011. Check the VM's trust and revocation databases separately.

## Tests

GitHub Actions runs these checks on each pull request.

- `python3 tests/test_int10h.py -v` requires NASM and Python Unicorn 2.1.4.
  It emulates the assembled handler at both addresses, including VBE/DDC,
  invalid requests, a controller without modes, interrupt returns, the exact mode 12h
  register writes and the failing mode set after that switch. It also covers
  the display record in both of its locations: its fields in the VBE
  answers, its flags and a damaged record.
- `bash tests/test_efi.sh ../edk2` checks the production file, loader and display
  code with mock EFI services and sanitizers on x86-64 Linux. It also checks
  page-zero ownership and vector preservation at handoff and on return when
  no GOP is usable or firmware already owns the page. The video ROM fallback
  runs against a mock chipset that drops writes to a protected area, with
  either legacy region protocol or none, and is undone on return. The display
  record is checked at installation, after a mode change at `ExitBootServices`
  with the handler in either location, and on return. With the handler in its
  reserved page, 0040:00F0 must stay untouched. After each step that can fail,
  the reserved page and the video ROM area must be as before when the boot
  manager starts. A boot manager that is rejected or does not start is
  unloaded. The display tests cover
  the complete path from GOP selection to VBE tables, including multiple
  outputs, EDID validation, padded rows, stale console modes, loader changes,
  PCI checks for safe access to legacy VGA ports and the policy and prompt
  for a framebuffer above 4 GiB.
- `bash tests/smoke_ovmf.sh ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi`
  boots a disposable FAT disk under QEMU, checks that the firmware video
  handler is preserved and verifies the missing-loader log.
  Ubuntu packages are `mtools`, `ovmf` and `qemu-system-x86`.

The tests use no Windows images. Real Windows startup and Secure Boot trust
must be verified separately. This application does not sign or modify Windows.

## Credits

See [CREDITS.md](CREDITS.md). Background on how Windows runs the handler is in
[docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md).
