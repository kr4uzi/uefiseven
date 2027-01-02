# The video ROM fallback and where the display description is kept

This note explains two connected decisions:

1. how the description of the display reaches the INT 10h handler when the
   handler had to be placed in the video ROM area, and
2. why UefiSeven no longer uses the processor's memory type range registers
   (MTRRs) to "unlock" that area, a method it inherited from VgaShim.

Status of the facts below:

- **Documented** means stated in a specification or manual listed under
  [Sources](#sources).
- **Assumed** means inferred and not yet confirmed by a run on Windows or on
  real firmware.
- **Working assumption** means seen in a test run, but only in the setup
  that is described with it.

## Background

### Two places for the handler

Windows 7 runs the handler inside an emulator that sees only a few memory
ranges (see [windows-int10h-emulator.md](windows-int10h-emulator.md)).
UefiSeven therefore has two possible places for it:

| Place | When | Kind of memory |
|---|---|---|
| One reserved page in `0x90000`–`0x9FFFF` | normal case | ordinary memory, stays writable |
| Video ROM area at `0xC0000` | fallback, if none of the 16 pages is free | shadow memory that the firmware has usually write-protected |

### The description can change after installation

The handler answers "describe the display" with the resolution, the line
length, the address of the framebuffer and the colour order. UefiSeven
installs the handler before it starts the Windows boot manager. The boot
manager or the Windows loader can select another GOP mode afterwards. The
last moment at which UefiSeven still runs is the notification the firmware
sends during `ExitBootServices()`, so the final description has to be stored
then.

For the reserved page that is a plain memory write. For the video ROM area
it is the problem this note is about.

### Unlock and lock

Writing to the video ROM area takes three steps: make it writable
(*unlock*), write, protect it again (*lock*). The firmware offers this
through the PI legacy region protocols (`EFI_LEGACY_REGION_PROTOCOL` and
`EFI_LEGACY_REGION2_PROTOCOL`), which operate the chipset's write control for
the range `0xC0000`–`0xFFFFF`.

At installation this is unproblematic: UefiSeven is an ordinary application
then and may call any firmware service. During `ExitBootServices()` it is
not:

| UEFI rule (documented, UEFI 2.10 section 7.1 and 7.4.6) | Consequence for an unlock at exit |
|---|---|
| A notification for `EVT_SIGNAL_EXIT_BOOT_SERVICES` must not use the memory allocation services, nor call anything that uses them, and should reduce its use of external services "to an absolute minimum". | The legacy region protocols are external services whose implementation is unknown. Calling them here is not compliant. |
| The event group `EFI_EVENT_GROUP_BEFORE_EXIT_BOOT_SERVICES` is "the last opportunity to use firmware interfaces in the boot environment". | An unlock is allowed here. |
| If the memory map changed, `ExitBootServices()` fails with `EFI_INVALID_PARAMETER`; the loader must fetch the map and call again. The events are signalled only once. | If the unlock allocates memory, the Windows loader's first call fails and it must retry (a [working assumption](#working-assumption-the-windows-7-loader-repeats-exitbootservices)). |

The "before" group has two further limits. It was added in UEFI 2.9, and EDK
II signals it only from `edk2-stable202302`, so older firmware never sends
it. And the legacy region protocols must still be installed at that moment.

## Strategies for the description

### A. Leave the ROM copy as installed

Nothing is written at exit when the handler is in the ROM area.

- No unlock at exit, no extra code.
- The description is stale if the mode changed after installation. Windows
  would then draw with a wrong resolution, line length or address.

### B. Unlock in the "before" notification, write, lock

A second notification, registered for the "before" group and used only in
the ROM placement, unlocks the area, writes the current description,
verifies the write and locks again.

- Compliant where the group exists.
- Works only on recent firmware; on older firmware the result is A.
- Depends on the
  [working assumption](#working-assumption-the-windows-7-loader-repeats-exitbootservices)
  that the Windows 7 loader retries `ExitBootServices()` after a changed memory
  map.
- Two code paths: one for the reserved page, one for the ROM area.

### C. Keep the description in page zero if the handler is in the ROM area (implemented)

Everything that can change is collected in a 16-byte record, which the handler
reads on every call through a pointer in its image. The pointer is set at
installation:

- Handler in the reserved page: the record is in the same page. Page zero's
  `0x4F0`–`0x4FF` is neither read nor written.
- Handler in the video ROM area: the record is at physical `0x4F0`–`0x4FF`, in
  the BIOS data area's intra-application communications area. The image in the
  ROM area is constant after installation.

The layout and the check byte are described in
[windows-int10h-emulator.md](windows-int10h-emulator.md#the-display-record).

- The notification at exit writes 16 bytes of ordinary memory that UefiSeven
  owns. It calls no firmware service and allocates nothing.
- No unlock at exit, so no dependence on the "before" group or on a retry by
  the loader.
- One code path for both handler places. Only the address of the record
  differs, and the previous bytes in page zero are restored if the launch
  fails.
- Costs about 100 lines of assembly (162 bytes).
- In the ROM placement it rests on the assumption that nothing else uses
  these 16 bytes before the emulator of Windows copies page zero. A check
  byte turns a violated assumption into "no mode offered" instead of a wrong
  description. There is little evidence for the assumption so far, so the
  normal case does not depend on it.

### Comparison

| | A | B | C |
|---|---|---|---|
| Description current at hand-over, ROM placement | no | on firmware with the "before" group | yes |
| Firmware services called at exit | none | legacy region protocol | none |
| Depends on the loader retrying `ExitBootServices()` | no | yes (working assumption) | no |
| Code paths for the two placements | two | two | one, with two record addresses |
| New assumption | none | retry | `0x4F0`–`0x4FF` is left alone, ROM placement only |
| Failure mode if the assumption is wrong | n/a | Windows does not start | no VBE mode offered |

C was chosen. B remains possible should the page zero record turn out not to
survive on real machines.

### Working assumption: the Windows 7 loader repeats ExitBootServices

**UefiSeven does not rely on this at present.** Only strategy B would:

> If the memory map changes during the first `ExitBootServices()` call, the
> Windows 7 loader (`winload.efi`) fetches the map again and repeats the call,
> and Windows then starts normally.

[ebs_retry_pe31.py](../tests/000_assumptions/ebs_retry_pe31.py) tests it. A probe
in front of UefiSeven allocates one page in the "before" notification, which is
what an unlock could do. Result of 2 January 2027 with WinPE 3.1 x64, its
`winload.efi` and the EDK II firmware bundled with QEMU 11.1:

| Call | Status |
|---|---|
| 1 | `0x8000000000000002`, `EFI_INVALID_PARAMETER` |
| 2 | `0x0`, success |

WinPE then started, and `wpeinit` returned 0.

Not covered by this one run:

- other firmware,
- the updated `winload.efi` of a patched Windows 7, and an installed Windows 7,
- physical hardware,
- a second call that fails too.

If the assumption is wrong somewhere, Windows does not start there. So the
test has to be repeated at least with a patched Windows 7 and on hardware before
anything in UefiSeven relies on it.

### What related projects do

None of them is a precedent for or against the record at `0x4F0`:

| Project | Use of page zero | BIOS data area | Description updated later |
|---|---|---|---|
| VgaShim and UefiSeven before the rework | INT 10h vector | none | no |
| OVMF `QemuVideoDxe/VbeShim.c` (EDK II's own shim for Windows 7) | allocates page zero, writes the INT 10h vector | none | no |
| ReactOS HAL `x86bios.c` (a reimplementation, not Microsoft's code) | maps low pages that the loader marked as firmware or special memory, substitutes a spare page for all others; writes nothing there itself | writes nothing there itself | n/a |

Every shim relies on page zero reaching the emulator, because the vector is
there. In the ROM placement the record lies in the same page, so it is visible
whenever the vector is. The separate risk is that something overwrites the 16
bytes.

### First run (1 January 2027)

WinPE 3.1 x64 under QEMU 11.1 with its bundled EDK II firmware and the
standard VGA display, UefiSeven built with EDK II's CLANGPDB toolchain. At the
time of this run the record was at `0x4F0` for both handler places. The
handler was in the reserved page:

- `tests/300_windows/smoke_pe31_display.py` passed. The firmware mode was 1280x800 when
  the handler was installed; the loader changed it, and the record written
  at `ExitBootServices` described the final 1024x768 mode that Windows used.
- Physical `0x4F0`–`0x4FF` held a valid record when `wpeinit` had finished
  and at the end of the test. In `0x400`–`0x4FF` only `0x449` and the record
  were non-zero.
- With a `-DDEBUG` handler Windows made nine calls before the desktop
  (controller info, mode info, set mode, get mode, mode info, legacy set
  mode, set mode, get mode, mode info). None logged `DamagedRecord`.

This is evidence, for one firmware and one Windows build, that the bytes at
`0x4F0` survive the handover and that the emulator of Windows sees them. Both
concern page zero and not the place of the handler.

Not covered are the ROM placement itself, real hardware and installed
Windows 7. The present layout, with the record in the reserved page, has not
been run on Windows since the change.

## The MTRR method inherited from VgaShim

### What it did

To make the video ROM area writable, UefiSeven tried in this order: a test
write, `EFI_LEGACY_REGION_PROTOCOL`, `EFI_LEGACY_REGION2_PROTOCOL`, and
finally the MTRRs. The last step set the fixed-range MTRR that covers
`0xC0000` to the type *uncacheable* to "unlock" and to *write-protected* to
"lock", through EDK II's `MtrrLib`. The code came from VgaShim and was
carried unchanged into UefiSeven (present on `master` since the import of
October 2021) and into the rework.

### Why it is not an unlock

Two different mechanisms carry similar names:

| | Chipset write control | MTRR type "write-protected" |
|---|---|---|
| Where | chipset registers (Intel: PAM registers) or, on AMD, the `RdMem`/`WrMem` bits of the fixed-range MTRRs, usable only while `SYSCFG.MtrrFixDramModEn` is set | processor, per core |
| What it decides | whether a write to `0xC0000`–`0xFFFFF` reaches the shadow memory | how the processor caches the range |
| Operated by | the legacy region protocols | `MtrrLib` |

The manuals are explicit that the MTRR type is a caching mode (documented):

- Intel: for write-protected memory, "writes are propagated to the system
  bus". The write leaves the processor and the chipset decides what happens
  to it.
- AMD: for write-protected memory, "all writes update main memory".

So changing the MTRR type cannot open an area that the chipset keeps closed,
and setting it to write-protected does not close an open one. `MtrrLib`
never touches the chipset registers or AMD's `RdMem`/`WrMem` bits.

In effect: whenever the two protocols had failed and the MTRR step was
reached, the following test write failed too and UefiSeven ended in the same
error it would have reported without the step.

### Why it was harmful besides

- **One core only.** The registers were changed on the processor core that
  ran UefiSeven. Both manuals require all cores to use identical MTRR values.
- **No restore.** The "lock" always set write-protected, whatever type the
  firmware had configured before.
- **AMD.** With `MtrrFixDramModEn` set, the write could hide the shadow
  memory or produce a reserved combination of bits.

The method was removed together with the `MtrrLib` dependency.

### A related defect: read-back through the cache

The test write and the final comparison of the installed handler read the
bytes back immediately after writing them. If the firmware left the range
cached while the chipset discards writes, such a read is answered from the
processor's cache and reports success although memory never changed.

UefiSeven now flushes the cache lines between write and read-back
(`WriteBackInvalidateDataCacheRange` from EDK II's `CacheMaintenanceLib`), so
the comparison reads memory. `tests/100_unit/test_handoff.c` models this case.

Whether real firmware leaves the range in such a state has not been
observed; the flush costs nothing where it does not.

## Sources

- *UEFI Specification 2.10*, section 7.1 (`CreateEvent()`,
  `CreateEventEx()`, event groups) and section 7.4.6 (`ExitBootServices()`),
  <https://uefi.org/specs/UEFI/2.10/07_Services_Boot_Services.html>.
- *UEFI Platform Initialization Specification*, volume 5, legacy region
  protocols.
- *Intel 64 and IA-32 Architectures Software Developer's Manual*, volume 3A,
  chapter "Memory Cache Control": memory types and their properties, MTRRs,
  and the requirement of identical MTRRs on all processors.
- *AMD64 Architecture Programmer's Manual*, volume 2 (revision 3.38),
  section 7.7.1 (memory types) and section 7.9.1 (fixed-range MTRRs,
  `RdMem`/`WrMem`, `MtrrFixDramEn`, `MtrrFixDramModEn`).
- Intel 12th generation Core processor datasheet, volume 2, programmable
  attribute map (PAM) registers.
- EDK II, `UefiCpuPkg/Library/MtrrLib/MtrrLib.c` and
  `MdePkg/Library/BaseCacheMaintenanceLib`, at tag `edk2-stable202108`.
- HelpPC reference, BIOS data area, entry `40:F0`.
