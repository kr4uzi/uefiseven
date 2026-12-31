# UefiSeven
## Summary
UefiSeven is an efi module that enables Windows 7 to boot under UEFI Class 3 systems.

Windows 7 does not fully support UEFI and relies on legacy BIOS interrupt 10 (Int10h) during initial graphics initialization.
On computers without proper legacy support Windows 7 might freeze on 'Starting Windows' screen or fail with error code 0xc000000d.
Some motherboards have 'CSM' or 'legacy' boot options to fix this problem but it is getting increasingly rare as Intel decided to get rid of legacy BIOS support by 2020, and the option is virtually non-existent on consumer mobile devices.
UefiSeven installs a minimal Int10h handler in the memory before Windows boots up so that the boot process do not fail because of the missing interrupt.

UefiSeven prefers a real 1024×768 GOP mode. When a larger framebuffer is
available, it can present a centered 1024×768 VBE view with the physical
scanline pitch. The firmware keeps its own resolution and framebuffer size.
The console has priority. If it has no usable framebuffer, UefiSeven checks
other GOP outputs, preferring those with active EDID. The whole surface must
fit below 4 GiB because VBE uses a 32-bit framebuffer address.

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
WinPE loads its built-in `msports.inf` to bind the serial port. A missing marker
can also mean a serial port problem. Use the log to confirm which handler ran.
With a locked VGA ROM and no INT 10h handler the display can stay on
*Starting Windows* even after the marker appears.

For that case, the optional [WinPE GOP experiment](experiments/gop-console/README.md)
can show either the WinPE console or a desktop with overlapping GDI windows
such as Notepad. It keeps the active GOP framebuffer resolution, including
64-bit framebuffer addresses, using a separate X64 build and a helper
inside the test WIM. The standard video handler is unchanged.

A Secure Boot test additionally requires firmware that trusts both UefiSeven
and the Microsoft loader. This loader uses Microsoft Windows Production PCA
2011. Check the VM's trust and revocation databases separately.

## Tests

GitHub Actions runs these checks on each pull request.

- `python3 tests/test_int10h.py -v` requires NASM and Python Unicorn 2.1.4.
  It runs the assembled handler, including failure paths, in 16-bit emulation.
- `bash tests/test_efi.sh ../edk2` checks the production file, loader and display
  code with mock EFI services and sanitizers on x86-64 Linux. It also checks
  the complete path from GOP selection to VBE tables, including multiple
  outputs, padded rows, mode changes and the interrupt handler boundary.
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
