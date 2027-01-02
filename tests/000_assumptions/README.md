# Assumption tests

An assumption test checks a working assumption: a statement about the behaviour
of Windows or firmware that the design of UefiSeven depends on, or would depend
on. It does not test UefiSeven's own code. `docs/` describes each assumption
with its evidence and limits.

- It needs local Microsoft media (the WinPE 3.1 disk from
  [create_pe31.py](../300_windows/create_pe31.py)) and is not run in CI.
- It ends with one verdict on its last output line.

| Verdict | Exit status | Meaning |
| --- | --- | --- |
| `CONFIRMED` | 0 | The assumption held in this run. |
| `REFUTED` | 3 | The condition was created and the assumption did not hold. |
| `INCONCLUSIVE` | 4 | The condition could not be created. Not a pass. |

Exit status 77 means skipped: the hypervisor cannot do what the test needs.
Any other exit status means the test itself failed.

## Assumptions

| # | Assumption | Why it matters | Test | Status |
| --- | --- | --- | --- | --- |
| 1 | If the firmware's memory map changes during the first `ExitBootServices()` call, the Windows 7 loader (`winload.efi`) fetches the map again, calls `ExitBootServices()` a second time and Windows then starts normally. | UefiSeven does not rely on it at present. It would if it called a firmware service from an `EFI_EVENT_GROUP_BEFORE_EXIT_BOOT_SERVICES` notification (strategy B in [video-rom-fallback.md](../../docs/video-rom-fallback.md#working-assumption-the-windows-7-loader-repeats-exitbootservices), not chosen). The firmware signals that group before it checks the caller's MapKey. If the service allocates memory, the first call returns `EFI_INVALID_PARAMETER` and only a retry by the loader lets Windows start. | [ebs_retry_pe31.py](ebs_retry_pe31.py) with [EbsRetryProbe.c](EbsRetryProbe.c) | confirmed on 2027-01-02, for [one setup](#results) |

## 1. ExitBootServices retry

The test works on copies of the disk and firmware variables. On the copy it
puts a probe in front of UefiSeven:

| File in `EFI/Boot` | Content |
| --- | --- |
| `bootx64.efi` | probe |
| `chain.efi` | UefiSeven (was `bootx64.efi`) |
| `chain.original.efi` | Microsoft boot manager (was `bootx64.original.efi`) |

The probe allocates one page from its first before-ExitBootServices
notification and wraps `gBS->ExitBootServices` to report each call. It
writes these lines to COM1:

```
PROBE_START uefi=0x…
PROBE_NEXT_LOADED status=0x…
PROBE_REGISTERED status=0x…
PROBE_EBS_ENTER n key=0x…
PROBE_BEFORE_EBS_FIRED 1 alloc=0x…
PROBE_BEFORE_EBS_REPEATED n allocations=0x1
PROBE_EBS_CALL n status=0x…
PROBE_NEXT_RETURNED status=0x…
```

The probe is test code only. It is not part of UefiSeven or `UefiSevenPkg.dsc`.

Requirements:

- QEMU, `mtools`, `clang` and `lld-link` (LLVM). ImageMagick and Tesseract
  are optional and only used to print the screen text of a failed run.
- EDK II headers (`MdePkg/Include`) for the probe build. The pinned
  edk2-stable202108 tree works.
- OVMF built from EDK II edk2-stable202302 or newer, with Secure Boot off.
  Its `DxeMain.c` signals the event group at that tag and not at
  edk2-stable202211. Older firmware gives `INCONCLUSIVE`.
- A disk from `create_pe31.py`. Its `winload.efi` is the stock WinPE 3.1 file
  from the AIK supplement, not the updated one from a patched Windows 7.

Run from the repository root:

```sh
bash tests/000_assumptions/build_probe.sh ../edk2 probe.efi
python3 tests/000_assumptions/ebs_retry_pe31.py pe31.img --probe probe.efi
```

Use `--code` and `--vars` for other firmware than that of
[the adapter](../vm/README.md) and `--screenshot new.ppm` to keep the last screen.

Verdicts for this test:

- `CONFIRMED`: the notification fired and allocated, call 1 failed, a later
  call succeeded and COM1 showed `UEFISEVEN_WPEINIT_0`.
- `REFUTED`: the notification fired and allocated, call 1 failed, and no later
  call succeeded or the WinPE marker did not appear within `--timeout`.
- `INCONCLUSIVE`: the notification never fired, the allocation failed,
  call 1 succeeded anyway or never returned, or the probe did not run.

### Results

| Date | Firmware | Loader | Call 1 | Call 2 | `UEFISEVEN_WPEINIT_0` | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| 2027-01-02 | EDK II bundled with QEMU 11.1 | `winload.efi` of WinPE 3.1 x64 | `0x8000000000000002` (`EFI_INVALID_PARAMETER`) | `0x0` | yes | `CONFIRMED` |

This is one run. Not tested: other firmware, the updated `winload.efi` of a
patched Windows 7, an installed Windows 7, and physical hardware. Add a row for
each new combination.
