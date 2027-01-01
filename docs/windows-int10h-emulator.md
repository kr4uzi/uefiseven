# How Windows 7 runs the INT 10h handler

UefiSeven's handler is never executed by the processor in real mode. Windows
runs it inside a software emulator that belongs to the HAL. This note records
what is known about that emulator, where the knowledge comes from, and which
design decisions in UefiSeven rest on it.

Status of the facts below:

- **Documented** means stated in one of the sources at the end.
- **Assumed** means inferred from those sources and not yet confirmed by a
  Windows run.

## What the emulator provides

According to Geoff Chappell's analysis of the HAL's x86 BIOS emulator
(documented, though he marks the pages as drafts):

- Emulated code does not see physical memory. The HAL keeps a *shadow* of
  selected parts of the first megabyte, and every read or write by the
  emulated code goes to that shadow.
- The shadow covers these ranges only:

  | Range | Size | Contents |
  |---|---|---|
  | `0x00000`–`0x007FF` | 2 KiB | interrupt vector table, BIOS data area |
  | `0x20000`–`0x20FFF` | 4 KiB | transfer buffer for callers |
  | `0x90000`–`0x9FFFF` | 64 KiB | includes the extended BIOS data area |
  | `0xA0000`–`0xBFFFF` | 128 KiB | mapped to physical video memory |
  | `0xC0000`–`0xFFFFF` | 256 KiB | includes the ROM BIOS |

- Addresses outside these ranges are holes with undefined contents. Within
  the ranges, a page is only defined if the loader's memory map does not
  hand it to the kernel as ordinary memory.
- Port I/O from emulated code reaches the real I/O space, except for a few
  simulated ports (CMOS and PCI configuration).
- The emulator exists in 64-bit builds from version 5.2 and in both 32-bit
  and 64-bit builds from version 6.0 (Windows Vista). VIDEOPRT uses it for
  INT 10h unless a registry value selects virtual-8086 execution on 32-bit
  systems.
- The HAL resets the display by calling INT 10h function 00h with mode 12h.
  The boot video driver triggers this through `VidInitialize` or
  `VidResetDisplay`.

## What follows for UefiSeven

| Decision | Reason | Status |
|---|---|---|
| The handler page must lie in `0x90000`–`0x9FFFF`. | It is the only range below 640 KiB that the emulator shadows. A handler at a lower address would be invisible to Windows. | Documented range; consequence assumed. |
| The handler page is allocated as reserved memory. | A shadowed page is only defined if the kernel does not receive it as ordinary memory. | Documented rule; the mapping from the UEFI memory type is assumed. |
| The video ROM area at `0xC0000` works as a fallback location. | It lies in a shadowed range. | Documented. |
| The current video mode is kept at `0x449`, not inside the handler. | See the next section. | Assumed, see below. |
| A handler in the video ROM area finds the description of the display at `0x4F0`. In the reserved page it stays with the handler. | See [The display record](#the-display-record). | Assumed, see below. |
| Mode 12h programming uses plain port I/O. | Ports reach the hardware. | Documented. |

## The video mode byte at `0x449`

On a BIOS machine the byte at `0040:0049` (physical `0x449`) holds the current
video mode. INT 10h function 00h stores the mode there and function 0Fh
returns it (documented in the BIOS references below).

UefiSeven uses the same byte to remember that the display has been switched
to mode 12h. The switch cannot be undone without vendor-specific code, so
later calls must report mode 12h and refuse the linear mode.

Why this location:

- **UefiSeven owns it.** Under UEFI there is no BIOS that maintains the BIOS
  data area. The byte lies in page zero, which UefiSeven reserves for the
  interrupt vector table.
- **The emulator shadows it.** It is inside the first 2 KiB.
- **The handler stays read-only.** The handler can sit in the video ROM
  area, which is write-protected after installation. Keeping the one
  changing byte elsewhere means the handler never writes to itself.
- **Nothing else depends on it.** No source found says that Windows itself
  reads or interprets the byte. Only the emulated code, which is our handler,
  uses it.

### How UefiSeven uses it

- At installation UefiSeven writes `0xFF` to `0x449`, meaning "no legacy
  video mode". The original byte is restored if the Windows loader returns
  and the installation is rolled back.
- A flag in the [display record](#the-display-record) says whether mode 12h is
  armed. If it is not, the handler neither reads nor writes `0x449`.
- If it is armed, the handler writes `0x12` to `0x449` after programming mode
  12h, and treats "armed and `0x449` holds `0x12`" as "the display is in mode
  12h".

### Open assumptions

1. A value the handler writes to `0x449` during one INT 10h call is still
   present at the next call. Chappell's description of persistent shadow
   registers, memory and ports implies it but does not state it.
2. The shadow of the first 2 KiB starts as a copy of physical page zero, so
   the handler first sees the `0xFF` that UefiSeven wrote. The interrupt
   vector must be copied for the handler to be found at all; that the rest
   of the range is copied with it is not stated.

- The emulator tests in `tests/test_int10h.py` cover the handler's side: when
  it writes the byte, when it reads it, and that it never modifies itself.
- Persistence across calls can only be confirmed by running Windows. A build
  with `-DDEBUG` logs every call to the serial port. After a `SetLegacyMode`
  entry, a later `SetMode` entry must be followed by `Unsupported`. `Success`
  there means the byte was lost.

If either assumption turns out to be wrong, the effect is limited: after a
switch to mode 12h the handler would again report the linear mode as
available, or would treat stray data as "mode 12h is active".

## The display record

The code and the VBE blocks of the handler are the same for every display and
are not changed after installation. Everything that can change until
`ExitBootServices` is in a 16-byte record, which the handler reads on every
call through a far pointer in its image. UefiSeven sets the pointer when it
installs the handler:

| Handler | Record | Pointer |
|---|---|---|
| reserved page in `0x90000`–`0x9FFFF` (normal case) | in the same page, offset `0x200` | segment of the page, `0200` |
| video ROM area at `0xC0000` (fallback) | physical `0x4F0`–`0x4FF` in the BIOS data area | `0040:00F0` |

With the handler in the reserved page, UefiSeven neither reads nor writes
`0x4F0`–`0x4FF`. The layout of the record is the same in both locations:

| Offset | Size | Contents |
|---|---|---|
| 0 | 2 | width in pixels |
| 2 | 2 | height in pixels |
| 4 | 2 | bytes per scan line |
| 6 | 4 | physical address of the linear framebuffer |
| 10 | 2 | video memory in units of 64 KiB |
| 12 | 1 | flags: bit 0 the linear mode is offered, bit 1 blue is the lowest byte of a pixel, bit 2 mode 12h is armed |
| 13 | 2 | unused, zero |
| 15 | 1 | check byte: all 16 bytes add up to `0x5A` modulo 256 |

The handler copies the VBE controller and mode blocks from its image to the
caller's buffer and completes the copy from the record. Without the "mode
offered" flag the mode list stays empty and functions 01h to 03h fail. A
record without that flag holds no geometry and no address.

Why two locations: a Windows loader can change the GOP mode after UefiSeven
has installed the handler. UefiSeven reads the final mode when boot services
end and writes the record again. The reserved page is ordinary memory that
UefiSeven owns, so the record can stay there. A handler in the video ROM area
is write-protected by then, and unlocking it would need a firmware protocol
that an `ExitBootServices` notification should not call. Only then is the
BIOS data area used, because that location rests on the assumptions below.

Why the BIOS data area in that case:

- **It stays writable.** Page zero is ordinary memory that UefiSeven owns.
- **The emulator shadows it.** It is inside the first 2 KiB.
- **The BIOS defines no use for it.** The 16 bytes at `0040:00F0` are the
  *intra-application communications area* of the BIOS data area (documented
  in the HelpPC reference below), set aside for programs, not for the BIOS.
  Under UEFI there is no BIOS and no DOS program.

### The check byte

Other software could in principle use the 16 bytes in the BIOS data area. If
the sum of a record is not `0x5A`, wherever it is, the handler treats it as
damaged: it offers no mode and does not program mode 12h. This is the safe
direction, because a wrong framebuffer address or a wrongly armed mode 12h
would be worse than no picture. A build with `-DDEBUG` logs `DamagedRecord` on the serial port for
such a call. Sixteen equal bytes, such as cleared memory, never add up to
`0x5A`. The check catches accidents, not deliberate changes.

The notification at `ExitBootServices` writes the complete record again, so
damage that happened earlier is repaired there.

If the Windows loader returns, the previous 16 bytes in the BIOS data area are
restored together with the interrupt vector and `0x449`. The reserved page is
released with the record in it.

### Open assumptions

These apply only if the handler is in the video ROM area. One Windows run
supports them, see
[video-rom-fallback.md](video-rom-fallback.md#first-run-1-january-2027).

3. Nothing overwrites `0x4F0`–`0x4FF` between the installation and the moment
   the emulator copies page zero. This includes the firmware, the Windows
   boot manager and the Windows loader. No source found says that any of
   them uses these bytes, and none says that they do not.
4. The emulator takes its copy of the first 2 KiB after `ExitBootServices`,
   so it sees the record as last written. The INT 10h vector relies on the
   same assumption, since the handler can only be found through the copied
   vector. Whether a copy could be taken earlier is not stated. The copy of
   the reserved page raises the same question for the record in it. That is
   not specific to `0x4F0`.
5. Windows itself does not read or write these bytes. As with `0x449`, only
   the emulated code, which is our handler, is known to use them.

- `tests/test_int10h.py` covers the handler's side for both locations: every
  field reaches its place in the answers, the flags decide, a damaged record
  offers nothing, an intact record in the other location is ignored, and
  neither the image nor the record is written.
- The host tests cover UefiSeven's side: the bytes of the record, the pointer,
  the update at `ExitBootServices` with the handler in either location, the
  restoration of `0x4F0`–`0x4FF` after a failed launch from the video ROM
  area, and that these bytes stay untouched otherwise.
- Assumptions 3 to 5 can only be confirmed by running Windows with the handler
  in the video ROM area. With a `-DDEBUG` build, a `DamagedRecord` line means
  the bytes were overwritten or not copied. A dump of physical
  `0x4F0`–`0x4FF` from a debugger or the QEMU monitor after the desktop has
  appeared shows whether anything wrote to them later. The emulator's own
  copy is not visible that way.

If an assumption turns out to be wrong, the handler reports a controller
without modes and Windows falls back as on a machine whose framebuffer
cannot be described.

## Displays without VGA registers

Offering the linear mode is not enough for a picture. Measured on 31 December
2026 and 1 January 2027 with WinPE 3.1 x64 under QEMU, a `-DDEBUG` handler and
the framebuffer below 4 GiB:

| Display | INT 10h calls by Windows | Picture |
|---|---|---|
| QEMU standard VGA | nine | yes |
| QEMU Bochs display, which has no VGA registers | none | no |

The WinPE 3.1 image contains `vga.sys` as its only display driver. There is
no `vgapnp.sys` in it. On such a display the stock driver therefore shows
nothing at all until a driver from the GPU vendor is loaded. It is not only
the stop screen that is missing.

- **Inferred, not confirmed:** `vga.sys` looks for VGA hardware before it uses
  INT 10h and gives up without it. If so, no INT 10h handler can help.
- **Not tested:** an installed Windows 7, which also has `vgapnp.sys`.

## Sources

- Geoff Chappell, *The x86 BIOS Emulator*,
  <https://www.geoffchappell.com/studies/windows/km/hal/api/x86bios/index.htm>
  (created 27 April 2009, last modified 4 January 2010, marked as draft).
- Geoff Chappell, *x86BiosCall*,
  <https://www.geoffchappell.com/studies/windows/km/hal/api/x86bios/call.htm>
  (created 27 April 2009, last modified 5 May 2009, marked as draft).
- *Video Information Tables*, HelpPC reference, BIOS data area layout,
  <https://flint.cs.yale.edu/feng/cos/resources/BIOS/Resources/assembly/videoinformation.html>.
- *BIOS Data Area*, HelpPC reference, 40:F0 "Intra-Applications
  Communications Area", 16 bytes,
  <https://stanislavs.org/helppc/bios_data_area.html>.
- *INT 10,0 – Set Video Mode*, HelpPC reference,
  <https://cs.yale.edu/flint/feng/cos/resources/BIOS/Resources/assembly/int10-0.html>.
- *INT 10,F – Get Video State*, HelpPC reference,
  <https://flint.cs.yale.edu/feng/cos/resources/BIOS/Resources/assembly/int10-f.html>.
- Microsoft, *Windows UEFI firmware bring-up: frequently asked questions*,
  on Windows 7 needing INT 10h for basic display,
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/frequently-asked-questions>.

The sources were read on 31 December 2026.
