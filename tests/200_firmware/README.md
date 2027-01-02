# Firmware tests

These tests start the built X64 application in a virtual machine with UEFI
firmware. Windows is not needed.

[int10h_cases.py](int10h_cases.py) checks which INT 10h handler is there in the
end. That depends on what UefiSeven finds when it starts, so each case is made
for one situation:

| Case | Situation | `UefiSeven.ini` | Expected |
| --- | --- | --- | --- |
| `csm-like-handler` | Firmware with its own handler, which holds page zero (stands for a CSM). | default | The handler is kept. |
| `csm-like-handler-replace` | the same | `replace_existing_handler=1` | The handler is still kept: UefiSeven [never writes](../../docs/page-zero.md#what-uefiseven-keeps-there) to a page zero that the firmware holds. |
| `program-handler-replace` | Another program has installed a handler, page zero is free. | `replace_existing_handler=1` | UefiSeven installs its own. |
| `no-handler` | There is no handler, page zero is free. | default | UefiSeven installs its own. |

Run from the repository root, with a hypervisor, `mtools` and `nasm`:

```sh
python3 tests/200_firmware/int10h_cases.py ../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi --firmware-handler present
```

It takes about a minute. `--case` runs only the named case and can be repeated.
`--chipset q35` and `--chipset i440fx` choose the chipset. CI runs all cases on
both. For the firmware and the hypervisor see [vm](../vm/README.md).

## Which firmware

You have to say with `--firmware-handler` what you pass:

| Firmware | Value | Cases |
| --- | --- | --- |
| OVMF up to `edk2-stable202405`, for example in Ubuntu 22.04 and 24.04 | `present` | all |
| newer, such as the one bundled with QEMU 11.1 | `absent` | the last two. The others are skipped. |
| EDK II from `edk2-stable202508`, which [never hands out page zero](../../README.md#firmware-requirement) | | none |

**The handler in old OVMF is not a CSM.** It is a small shim for Windows 7 in its
display driver, chosen deliberately as a stand-in because no OVMF with a real CSM
is available. What that does not show is in
[docs/csm.md](../../docs/csm.md#how-the-tests-cover-firmware-with-a-csm).

## How a case gets its situation

1. **It creates the situation.** OVMF installs its shim only for some display
   devices. Where there must be none, the machine gets another VGA card. The
   other program is a script for the UEFI shell, which writes a vector. That
   case needs firmware with a built-in shell.
2. **It checks the situation without UefiSeven.** A first machine starts
   [placeholder.asm](placeholder.asm) in the place of UefiSeven. That program reports
   whether page zero is free, and the test reads the vector from guest memory.
3. **It runs UefiSeven** on a second machine of the same kind.

No case answers a prompt of UefiSeven in advance. UefiSeven has nothing to ask
in these situations, so a prompt makes the case fail.

## Results

| Output | Exit status | Meaning |
| --- | --- | --- |
| `PASSED` | 0 | |
| `FAILED` | 1 | UefiSeven did not do what the case expects. |
| `ERROR: the firmware is not what the case needs` | 1 | Step 2 found another situation. UefiSeven was not started. |
| `SKIPPED` | 77 | `--firmware-handler absent` rules the case out. Also if the others have passed. |

**A pass means** for a handler that is kept: UefiSeven found it, left it alone,
wrote its log and reported that there is no Windows boot manager on the disk. For
one that UefiSeven installs: while a boot manager runs, the INT 10h vector in
guest memory leads to code from this `UefiSeven.efi`, with a valid description of
the display. Whether Windows can use the handler is a matter for
[300_windows](../300_windows/README.md).
