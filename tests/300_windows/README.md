# Windows tests

These tests start WinPE 3.1, which is Windows 7, through UefiSeven. They need
files from Microsoft and are not run in CI.

| File | Purpose |
| --- | --- |
| [create_pe31.py](create_pe31.py) | downloads WinPE and builds a disk with UefiSeven on it |
| [smoke_pe31_display.py](smoke_pe31_display.py) | starts that disk, types into Notepad and reads the screen |
| [qemu-high-vga.patch](qemu-high-vga.patch) | change to QEMU for `--high-vga` |

Run from the repository root:

```sh
python3 tests/300_windows/create_pe31.py ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi pe31.img
python3 tests/300_windows/smoke_pe31_display.py pe31.img --screenshot notepad.ppm
```

The [main README](../../README.md#optional-windows-pe-31-boot-test) lists the tools
and describes the options. The disk can be used again, since the test works
on a copy. The firmware must hand out page zero and have no INT 10h handler of
its own, see [Firmware requirement](../../README.md#firmware-requirement). For the
firmware and the hypervisor see [vm](../vm/README.md).

| Option | Display | Expected result |
| --- | --- | --- |
| none | standard VGA | pass |
| `--high-vga` | VGA with the framebuffer above 4 GiB | pass with the patched QEMU, skipped with any other |
| `--no-vga` | no VGA registers | **fails** its screen check, see [Displays without VGA registers](../../README.md#displays-without-vga-registers) |

**A pass means** that Windows used the INT 10h handler of UefiSeven, that the
handler describes the picture that is really shown, and that the desktop could
be read and used. Physical graphics cards can still behave differently.
