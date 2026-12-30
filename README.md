# UefiSeven
## Summary
UefiSeven is an efi module that enables Windows 7 to boot under UEFI Class 3 systems.

Windows 7 does not fully support UEFI and relies on legacy BIOS interrupt 10 (Int10h) during initial graphics initialization.
On computers without proper legacy support Windows 7 might freeze on 'Starting Windows' screen or fail with error code 0xc000000d.
Some motherboards have 'CSM' or 'legacy' boot options to fix this problem but it is getting increasingly rare as Intel decided to get rid of legacy BIOS support by 2020, and the option is virtually non-existent on consumer mobile devices.
UefiSeven installs a minimal Int10h handler in the memory before Windows boots up so that the boot process do not fail because of the missing interrupt.

UefiSeven also contains a hack to enable screen output on hardwares that do not natively support 1024x768 as is needed by Windows Installer.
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

## Tests

- `python3 tests/test_int10h.py -v` requires NASM and Python Unicorn 2.1.4.
  It runs the assembled handler, including failure paths, in 16-bit emulation.
- `bash tests/test_efi.sh ../edk2` checks the production file, loader and display
  code with mock EFI services and sanitizers on x86-64 Linux. It also checks
  the VBE table layout and its boundary with the interrupt handler.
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
