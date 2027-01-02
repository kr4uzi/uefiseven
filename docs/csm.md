# CSM, the video BIOS, and why UefiSeven does not imitate them

With a CSM (Compatibility Support Module) Windows 7 gets everything it wants
from INT 10h, including a stop screen. This note says what the CSM does for
video, why UefiSeven cannot do the same, and what UefiSeven's own handler
can and cannot do as a result.

## What a CSM does for video

A graphics card has two separate things:

- **VGA registers** are hardware. They are in the chip whether or not any
  software is loaded.
- **The video BIOS** is software: 16-bit x86 code written by the card's
  vendor and stored in the card's ROM. It provides INT 10h, including VBE.

On a BIOS machine, and on UEFI firmware with the CSM turned on, the firmware

1. copies the card's video BIOS to the video ROM area at `0xC0000`,
2. runs its start-up routine, which sets up the card and writes its own
   address into the INT 10h vector at `0x40`,
3. makes the area read-only.

From then on every INT 10h call runs the vendor's code. Windows 7 runs that
same code later in its own emulator, see
[windows-int10h-emulator.md](windows-int10h-emulator.md).

## Why mode switching works there and not with UefiSeven

The vendor's code knows the card's private registers. It can set mode 12h,
then a high-resolution mode, then mode 12h again, as often as it is asked.

UEFI firmware without a CSM runs the card's UEFI driver instead. That driver
offers the Graphics Output Protocol, which ends at `ExitBootServices`, and no
INT 10h. UefiSeven fills the gap with a handler that has no knowledge of the
card:

| Request | Video BIOS | UefiSeven's handler |
|---|---|---|
| Describe the current high-resolution mode | yes | yes, the one mode the firmware left behind |
| Switch to another high-resolution mode | yes | no |
| Switch to mode 12h, which Windows does for a stop screen | yes | only by the standard VGA registers, and visible only if the card follows them |
| Switch back from mode 12h to high resolution | yes | no |

The last row makes mode 12h a one-way switch for UefiSeven. The handler still
makes it whenever it is asked, because Windows was only seen to ask for it to
draw a stop screen, or at its start if the framebuffer is above 4 GiB and the
high-resolution mode is unusable anyway. After a stop screen nothing needs the
way back. The evidence and its limits are in
[windows-int10h-emulator.md](windows-int10h-emulator.md#working-assumption-mode-12h-means-a-stop-screen).

## Why UefiSeven does not start the video BIOS itself

The idea is to do what the CSM does: find the card's video BIOS, place it at
`0xC0000` and start it. It was studied in a QEMU experiment and rejected, for
four reasons.

### 1. It is outside what UEFI provides for

- The UEFI specification defines no way to run a legacy ROM. The CSM was a
  separate Intel specification on top of the firmware, and it is gone from
  current firmware: EDK II had one up to `edk2-stable202311`.
- With Secure Boot on it is prohibited outright. Microsoft: running "the
  Compatibility Support Module and legacy ROMs is prohibited because legacy
  firmware drivers do not support authentication". Legacy ROM code is not
  signed, so an application that runs it defeats that rule.
- The video BIOS takes over the card while the firmware's own graphics
  driver still owns it. The Windows boot manager draws through that driver
  until `ExitBootServices`. CSM firmware avoids the conflict by never
  starting the UEFI driver. An application started later cannot.
- The ROM has to sit at `0xC0000`, which UefiSeven does not own and often
  cannot make writable.
- 64-bit UEFI cannot run 16-bit code, so an x86 emulator of 12,000 lines or
  more would have to be included.

This rests on EDK II, on Microsoft's documentation and on the PCI
specification. The text of the UEFI specification itself was not available
when this was written.

### 2. It needs rules per vendor

The start-up routine of a real video BIOS expects a BIOS around it, and what
exactly differs by vendor. The projects that do this report:

| Card | Observation |
|---|---|
| Nvidia GT 730 | start-up takes 86 s with the UEFI graphics driver active, 0.7 s with it stopped |
| Nvidia GTX 1080 | never finishes with the UEFI driver active |
| AMD Ryzen graphics, RX 6700 XT | freezes with the UEFI driver stopped |
| Intel integrated graphics | needs answers from the mainboard's BIOS that differ per board |

So Nvidia cards need the opposite treatment from AMD cards, and the rules
are kept in lists of PCI IDs. UefiSeven has no hardware-specific code, and
this would make it mostly that.

### 3. Many cards no longer have a video BIOS

The video BIOS is a file the vendor includes in the ROM or leaves out.

- Intel integrated graphics since the 500-series chipsets has none.
- Cards and laptops sold as "UEFI only" have none.
- Firmware can hide one that exists: on one AMD RX 550 the firmware handed
  out only the UEFI part of the ROM.

### 4. It does not solve the hard cases

- A framebuffer above 4 GiB stays unusable through VBE, because the VBE mode
  description has a 32-bit address field.
- A display without VGA registers usually has no video BIOS either.

### What the experiment showed

In QEMU, a test program with an x86 emulator started the video BIOS of three
emulated cards from UEFI. Switching VBE → mode 12h → VBE worked. QEMU's video
BIOS is far simpler than a vendor's, and Windows was not started, so this
shows only that the mechanism exists.

## What to use instead

| Need | Answer |
|---|---|
| Full video BIOS behaviour, including the stop screen, and the firmware has a CSM | Turn the CSM on. UefiSeven then finds its handler and leaves it alone. |
| No CSM, graphics card with VGA registers | UefiSeven's handler: a picture until the vendor's driver is installed, and a stop screen if the card follows the VGA registers |
| No CSM, display without VGA registers | Windows makes no INT 10h calls. A picture needs a program inside Windows. |

## How the tests cover firmware with a CSM

**No test runs on a real CSM.** OVMF had to be built specially for one, with
`-D CSM_ENABLE` and SeaBIOS as `Csm16.bin`. The CSM was removed from EDK II after
`edk2-stable202311`, and no distribution package is known to contain it.

What a CSM means for UefiSeven is above all this: when it starts, there already
is an INT 10h handler, and the firmware holds page zero.
[tests/200_firmware](../tests/200_firmware/README.md) therefore deliberately uses
an OVMF of which both are true as a **stand-in**. Up to `edk2-stable202405`,
OVMF's display driver brings a small handler of its own for Windows 7
(`QemuVideoDxe/VbeShim.c`).

| Case | `UefiSeven.ini` | Result on the stand-in |
|---|---|---|
| `csm-like-handler` | default | The handler is kept. This is the normal case with a CSM. |
| `csm-like-handler-replace` | `replace_existing_handler=1` | The handler is **also** kept. UefiSeven [never writes](page-zero.md#what-uefiseven-keeps-there) to a page zero that it could not allocate. |

The same is expected with EDK II's CSM, whose source code (`LegacyBiosInstall`)
also allocates page zero, but it has not been tried. The setting does replace the
handler of a program that has left page zero free. The case
`program-handler-replace` tests that.

The stand-in does not show:

- whether UefiSeven recognizes a real video BIOS, and Windows works with it
  afterwards,
- how a real CSM uses low memory, page zero and the video ROM area,
- what else is different with a CSM. In EDK II, for example, another display
  driver (`BiosThunk/VideoDxe`) takes the place of `QemuVideoDxe`.

A test on firmware with a real CSM is an open point.

## Sources

- *PCI Local Bus Specification 2.2*, sections 6.3.1 (ROM images and code
  types) and 6.3.3.1 (how a PC-compatible ROM is started).
- *VESA BIOS Extension Core Functions Standard 3.0*: `PhysBasePtr` is 32 bits.
- Microsoft, *Secure boot*,
  <https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/oem-secure-boot>.
- EDK II: the CSM in `IntelFrameworkModulePkg/Csm` and later
  `OvmfPkg/Csm`, up to `edk2-stable202311`. The build is described in
  `OvmfPkg/Csm/Csm16/ReadMe.txt`, and the use of page zero was read in
  `OvmfPkg/Csm/LegacyBiosDxe/LegacyBios.c`, both at `edk2-stable202108`.
- The projects CSMWrap and ReBIOS, which run a video BIOS under UEFI. The
  observations per card come from their source, changelogs and issue lists
  and are reports on single machines.
- coreboot's x86emu, used for the QEMU experiment (QEMU 11.1.4, standard VGA,
  virtio and VMware cards).
