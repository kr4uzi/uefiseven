# UefiSeven
## Summary
UefiSeven is an efi module that enables Windows 7 to boot under UEFI Class 3 systems.

Windows 7 needs BIOS video services for its picture even during a UEFI boot,
until a display driver made for the graphics card is installed.
UefiSeven preserves an existing INT 10h handler by default. When the
vector is empty, it can provide a small VBE handler without enabling CSM
or installing a Windows driver.

UefiSeven reserves the first 4 KiB of physical memory for the interrupt
vector table and holds that page through Windows Boot Manager even when
video setup is skipped, so that nobody else changes the vector. The handler and
VBE data use separate memory. If the firmware does not hand out the page,
UefiSeven cannot provide the handler, see
[Firmware requirement](#firmware-requirement).

UefiSeven prefers the monitor’s advertised resolution if GOP supports it.
Otherwise it keeps the current usable firmware mode. In our tests with
WinPE 3.1, the Windows 7 loader then switched to 1024x768 in any case. So there
is no setting for the resolution, see
[docs/display-resolution.md](docs/display-resolution.md).

UefiSeven exposes the full framebuffer with its real pitch and color order.
VBE/DDC can return a validated EDID base block from the selected output.
Linear VBE needs the visible surface, including scanline padding, to fit below
4 GiB. If it lies above, UefiSeven offers no VBE mode and asks whether to start
Windows anyway, see [Framebuffer above 4 GiB](#framebuffer-above-4-gib).

Windows may ignore the linear mode on a computer without VGA registers.
UefiSeven asks in this case too, see
[Displays without VGA registers](#displays-without-vga-registers).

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
and the video ROM area hold again what they held before. If UefiSeven has
changed the GOP mode of the output, the previous mode is set again. An
output that was tried but not selected does not stay in another mode either.

Resolution, framebuffer address and whether the card's VGA registers can be
used are in a 16-byte record, which the handler reads on every call. At
`ExitBootServices` UefiSeven reads the physical output’s final mode and
writes the record again, since the Windows loader can change resolution
independently of the UEFI console. The record is in the handler's
reserved page. Only if the handler had to go to the video ROM location,
which is write-protected by then, is the record in the BIOS data area
(0040:00F0) instead. That nothing else uses those 16 bytes before Windows
copies them is an assumption, see
[docs/video-rom-fallback.md](docs/video-rom-fallback.md). A record that
fails its check byte makes the handler offer no mode.

Windows 7 requests legacy mode 12h (640×480, 16 colors) to draw a stop screen.
The handler then programs that mode through the standard VGA registers, if the
card has them. Whether the stop screen appears depends on the card: it must
leave its high-resolution mode when these registers are written. On a card
that does not, the last picture stays, as it would without this step. The
switch is one-way, and UefiSeven relies on Windows making the request only for
a stop screen while it has the linear mode. See
[the working assumption](docs/windows-int10h-emulator.md#working-assumption-mode-12h-means-a-stop-screen).
UefiSeven has no code for a particular graphics adapter or virtual machine.

Assemble the handler with `-DDEBUG` to trace its calls on COM1.

## Firmware requirement

For a picture, the firmware must either let UefiSeven allocate the first
4 KiB of memory or provide an INT 10h handler of its own, as with CSM.
Windows 7 reads the INT 10h vector from that page, so no setting and no
compliant alternative can replace it. These do not hand it out:

- firmware built from EDK II `edk2-stable202508` or later
- firmware with null pointer detection

UefiSeven then explains the problem and waits for a key. **S** shuts the
computer down. **C** starts Windows without a handler, and so without a
picture: the screen stays at "Starting Windows". Windows is usable then only
if it can be reached in another way, for example over the network, or if it
already has a display driver made for the graphics card.

On firmware of the first kind, Windows 7 does not even start by itself. Its
boot manager stops with `0xc0000225`, with or without UefiSeven. Two things
together solve that:

- UefiSeven starts the boot manager with the load option `AVOIDLOWMEMORY=4096`.
- The boot configuration of Windows, `\EFI\Microsoft\Boot\BCD`, needs the setting
  `avoidlowmemory`. If it is missing, UefiSeven offers to add it. **E** makes a
  backup, `BCD.UefiSeven.bak`, and changes the file. **C** continues without
  the change, and Windows does not start. UefiSeven changes nothing unless you
  press **E** or have set `boot_configuration_change=allow`. If the change fails
  or the power goes off, UefiSeven restores the file, at the latest when it
  starts again.

Windows Setup and `bcdboot` create the file again, so the question can come
back. For an installation that nobody watches, set both
`page_zero_refused=continue` and `boot_configuration_change=allow`.

This was tested in QEMU with WinPE 3.1 x64 and Debian OVMF 2026.11, not on
physical hardware. See [docs/boot-configuration.md](docs/boot-configuration.md)
for the cause, how to undo the change, and the limits.

Firmware with null pointer detection that lacks the memory attribute protocol
of UEFI 2.10 can crash before the prompt. See
[docs/page-zero.md](docs/page-zero.md).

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
The USB and installed copies have separate settings. Without the file, every
setting has its default.

| Setting | Values | Default | Meaning |
| --- | --- | --- | --- |
| `replace_existing_handler` | `0`, `1` | `0` | `1` replaces an INT 10h handler that is already installed. It has no effect if the firmware [holds the first 4 KiB of memory](docs/page-zero.md#what-uefiseven-keeps-there), as EDK II's CSM does. |
| `framebuffer_above_4g` | `prompt`, `continue` | `prompt` | `continue` starts Windows without asking if the [framebuffer lies above 4 GiB](#framebuffer-above-4-gib). |
| `no_vga_registers` | `prompt`, `continue` | `prompt` | `continue` starts Windows without asking if [no card has VGA registers](#displays-without-vga-registers), wherever the framebuffer is. |
| `page_zero_refused` | `prompt`, `continue` | `prompt` | `continue` starts Windows without asking if the firmware [keeps the first 4 KiB of memory](#firmware-requirement). |
| `boot_configuration_change` | `prompt`, `allow` | `prompt` | `allow` lets UefiSeven add a missing `avoidlowmemory` to the [boot configuration](#firmware-requirement) without asking. |
| `verbose` | `0`, `1` | `0` | `1` shows all messages on the screen instead of errors only. Pressing `v` while UefiSeven starts does the same once. |
| `logfile` | `0`, `1` | `0` | `1` writes all messages to `UefiSeven.log`. |

The settings belong in the section `[config]`, one `name=value` per line.
Names and values are case-sensitive. Text after `;` or `#` is a comment. If
UefiSeven does not understand a line, or finds a setting twice, it shows the
line with its number before it does anything else. **S** shuts the computer
down, so that the file can be corrected. **C** continues without these lines.

`UefiSeven.log` is written to the directory of UefiSeven, which must be
writable. Each launch starts a new log, so save the previous one first. Use
`verbose=1` if the medium is read-only.

A missing-loader message identifies the path the firmware tried to load.
Check the backup name in the matching row above. A successful video
handler check only confirms that UefiSeven reached that stage.

### Prompts

Before it starts Windows in a situation that probably ends without a picture,
UefiSeven explains it and waits for a key. **S** shuts the computer down. **C**
continues. Each of these prompts names the setting that skips it. If Windows
needs a [change to its boot configuration](#firmware-requirement), there is
also **E**. If UefiSeven cannot make that change, it says why. Windows will
probably not start then, so no setting skips this message.

There is no time limit for an answer. The firmware's watchdog, which would
reset the computer after five minutes, is off while UefiSeven waits for a key
and runs again when Windows is started.

At most one prompt is about the display:

| VGA registers | Framebuffer | Setting that skips the prompt | Desktop | Stop screen |
| --- | --- | --- | --- | --- |
| The card's own | Below 4 GiB | No prompt | Linear VBE mode | Mode 12h, visible on some cards |
| The card's own | Above 4 GiB | `framebuffer_above_4g` | Mode 12h, visible on some cards | Mode 12h, visible on some cards |
| Another card answers too, or alone | Below 4 GiB | No prompt | Linear VBE mode | No |
| Another card answers too, or alone | Above 4 GiB | `framebuffer_above_4g` | No video mode | No |
| None | Below 4 GiB | `no_vga_registers` | Linear VBE mode is offered, but [probably not used](#displays-without-vga-registers) | No |
| None | Above 4 GiB | `no_vga_registers` | No video mode | No |

The log line `Video plan` records the result.

"The card" is the one that shows the picture of the firmware. The registers are
its own if it is a PCI VGA device with a memory range that covers the GOP
framebuffer, if the standard VGA ports and memory are or can be routed to it,
and if no other VGA device has I/O decoding enabled. Adapters are judged by
these PCI properties alone, not by vendor or device ID.

What the firmware has left off is enabled through the PCI I/O
Protocol, and disabled again if the boot manager returns. If that fails, the
handler acknowledges mode 12h without touching the card, and everything else
works as before. Only the stop screen is lost then, so there is a message in
the log but no prompt. See
[docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md#routing-the-vga-registers).

### Framebuffer above 4 GiB

Firmware with "Above 4G Decoding" (also called "Above 4G MMIO") enabled
can map the display framebuffer at a memory address above 4 GiB. This is
about the address, not the amount of RAM or video memory. VBE describes
a framebuffer with a 32-bit address, so the display driver built into
Windows 7 cannot use it.

Turning off "Above 4G Decoding" in the firmware setup is the reliable fix,
unless there are [no VGA registers](#displays-without-vga-registers). Mode 12h
shows a picture only on some cards. On others the screen stays on the boot
picture although Windows is running.

At handoff UefiSeven withdraws the linear mode if the loader has selected one
that cannot be described. A linear mode that was not offered before the launch
is not offered at handoff either.

For mode 12h the handler writes only the registers of the original IBM VGA
(miscellaneous output, sequencer, CRTC, graphics and attribute
controller). It relies on the adapter leaving its high-resolution mode
when these are programmed and on VGA output reaching the monitor. No
standard requires that. Many adapters need a vendor-specific step, which
UefiSeven does not perform. This includes QEMU's standard VGA and Cirrus
devices, where the planar picture does not appear. Physical GPUs are
unverified.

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
4 GiB was offered. The stock display driver showed no picture at all. The
likely reason is that `vga.sys` looks for VGA hardware before it uses
INT 10h. This is inferred, not confirmed.

With a second card whose VGA registers answer, the same display showed the
desktop. So UefiSeven asks only if no card has them. What helps then is a
display driver made for the card, in the Windows image or installed over the
network. A stop screen stays impossible, since Windows draws it with the VGA
registers. UefiSeven cannot change either, and a framebuffer below 4 GiB does
not help.

- One emulated device was tested. An installed Windows 7, which also has
  `vgapnp.sys`, physical cards, and a driver made for the card have not been.
- With the framebuffer above 4 GiB, the emulator and host tests cover this
  case, but not a run of Windows.

See [docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md#displays-without-vga-registers).

## Build instructions

Follow [the Linux build instructions](build_uefiseven.txt) with the pinned EDK II tree.
Use X64 for Windows 7 x64. IA32 builds a 32-bit EFI application for testing
with a matching loader on 32-bit firmware. Windows 7 x86 has no native UEFI
loader. Building the shim for IA32 cannot boot an X64 Windows loader on
32-bit firmware.

## Optional Windows PE 3.1 boot test

[create_pe31.py](tests/300_windows/create_pe31.py) builds a new x64 UEFI test disk.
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
python3 tests/300_windows/create_pe31.py ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi pe31.img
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
  -nic none -no-reboot -vga std -serial stdio -serial null -monitor none \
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
Keep the second serial port: with only one, the marker did not appear on
QEMU 11.1 with the q35 machine, although WinPE had started.
For an automated display test, use a fresh disk and an OVMF build with an
empty INT 10h vector that hands out page zero. Debian OVMF 2025.02 and the
firmware bundled with QEMU 11.1 do. Debian OVMF 2026.11 does not, see
[Firmware requirement](#firmware-requirement). Install QEMU, OVMF,
`mtools`, ImageMagick and English Tesseract OCR, then run the following.

```sh
python3 tests/300_windows/smoke_pe31_display.py pe31.img --screenshot notepad.ppm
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

**Framebuffer above 4 GiB.** Use `--high-vga` to repeat the test with the
framebuffer above 4 GiB. It requires mode 12h on request, no VBE mode, and
the same desktop text in 640×480 after Windows has called the handler. The
disk from `create_pe31.py` sets `framebuffer_above_4g=continue` and
`no_vga_registers=continue`, since nobody answers a prompt here. No stock QEMU
adapter with VGA registers has a 64-bit framebuffer BAR. Build QEMU with the
test-only [qemu-high-vga.patch](tests/300_windows/qemu-high-vga.patch), made for 11.1.4,
and put that build first on `PATH`. With any other QEMU the test is skipped.

```sh
(cd ../qemu-11.1.4 && patch -p1 < ../UefiSeven/tests/300_windows/qemu-high-vga.patch &&
  mkdir build && cd build && ../configure --target-list=x86_64-softmmu && ninja qemu-system-x86_64)
PATH="$PWD/../qemu-11.1.4/build:$PATH" python3 tests/300_windows/smoke_pe31_display.py pe31.img --high-vga --screenshot high.ppm
```

The address is real: the firmware maps the BAR there, and the test compares
it with the log. That programming the VGA registers ends the adapter's
high-resolution mode is simulated by the patch. With `x-vga-leaves-vbe` off,
as on stock QEMU, Windows makes the same calls but the screen stays at the
boot logo. A pass therefore says nothing about a particular physical GPU.
`x-vga-leaves-vbe` also works with the framebuffer below 4 GiB. There it makes
the stop screen visible, which no script in this repository triggers.

A Secure Boot test additionally requires firmware that trusts both UefiSeven
and the Microsoft loader. This loader uses Microsoft Windows Production PCA
2011. Check the VM's trust and revocation databases separately.

## Tests

[tests/README.md](tests/README.md) describes the folders, and what each test needs.
GitHub Actions runs these checks on each pull request.

- `python3 tests/100_unit/test_int10h.py -v` requires NASM and Python Unicorn 2.1.4.
  It emulates the assembled handler at both addresses, including VBE/DDC,
  invalid requests, a controller without modes, interrupt returns, the exact mode 12h
  register writes, the order of calls that Windows makes at its start and for a
  stop screen, and the failing mode set after that switch. It also covers
  the display record in both of its locations: its fields in the VBE
  answers, its flags and a damaged record.
- `bash tests/100_unit/run.sh ../edk2` checks the production settings, file, loader
  and display code with mock EFI services and sanitizers on x86-64 Linux. The
  settings are read from files with every kind of mistake and with hostile
  contents. Messages are compared as they appear on the console, and each
  prompt must be alone on a cleared screen. It also checks
  page-zero ownership and vector preservation at handoff and on return when
  no GOP is usable or firmware already owns the page. If firmware withholds
  the page and there is no handler to keep, the user must be asked unless the
  ini file says otherwise. Continuing starts Windows without writing to the
  page or releasing it, and a page that is reported as unreadable must not be
  read either. The change of the boot configuration is checked with files built
  by the test, with damaged ones, and with an interruption at every step, see
  [docs/boot-configuration.md](docs/boot-configuration.md#tests). The video ROM fallback
  runs against a mock chipset that drops writes to a protected area, with
  either legacy region protocol or none, and is undone on return. The display
  record is checked at installation, after a mode change at `ExitBootServices`
  with the handler in either location, and on return. With the handler in its
  reserved page, 0040:00F0 must stay untouched. After each step that can fail,
  the reserved page and the video ROM area must be as before when the boot
  manager starts. A boot manager that is rejected or does not start is
  unloaded. A changed GOP mode must be back at the same points, and one that
  UefiSeven did not change is left alone. The same holds for PCI attributes
  that were enabled for the VGA registers, with the framebuffer below and above
  4 GiB. The display tests cover
  the complete path from GOP selection to VBE tables, including multiple
  outputs, EDID validation, padded rows, stale console modes, loader changes,
  PCI checks for safe access to legacy VGA ports, and which prompt about the
  display appears for which card, address and setting.
- `python3 tests/200_firmware/int10h_cases.py ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi --firmware-handler present`
  boots disposable FAT disks under QEMU and checks that a video handler of the
  firmware is kept, that one of another program is replaced on request, and that
  UefiSeven installs its own if there is none. The firmware with a handler
  [stands for a CSM](docs/csm.md#how-the-tests-cover-firmware-with-a-csm), which
  has not been tested. It also verifies the
  missing-loader log. Each case creates its situation and checks it before
  UefiSeven runs, see [tests/200_firmware](tests/200_firmware/README.md).
  Ubuntu packages are `mtools`, `nasm`, `ovmf` and `qemu-system-x86`.

The tests use no Windows images. Real Windows startup and Secure Boot trust
must be verified separately. This application does not sign or modify Windows,
except for the [boot configuration](docs/boot-configuration.md) if you allow it.

## Credits

See [CREDITS.md](CREDITS.md). Background on how Windows runs the handler is in
[docs/windows-int10h-emulator.md](docs/windows-int10h-emulator.md).
