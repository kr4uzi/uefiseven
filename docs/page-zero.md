# Page zero and firmware that withholds it

Page zero is the first 4 KiB of physical memory. Windows 7 finds the INT 10h
handler through the interrupt vector at `0x40`, so UefiSeven has to own that
page. This note says what UefiSeven does with it, why there is no other way
to provide the handler, and what happens to Windows without one.

## What UefiSeven keeps there

| Address | Contents | When |
|---|---|---|
| `0x40` | INT 10h vector | always |
| `0x449` | video mode byte | always |
| `0x4F0`–`0x4FF` | display record | only with the handler in the video ROM area |

Windows reads them after `ExitBootServices`, see
[windows-int10h-emulator.md](windows-int10h-emulator.md). UefiSeven therefore
allocates the page as `EfiReservedMemoryType`. Boot services memory would be
free for any use by then.

- The page is allocated before anything else and held while the boot manager
  runs, even if no handler is installed. Nobody else can change the vector
  then.
- It is released when the boot manager returns or could not be started,
  because the firmware goes on then. The exception is a boot manager that
  has changed the vector: its handler may call ours.
- A page that UefiSeven could not allocate is never written or released,
  also not with `replace_existing_handler=1`. That setting therefore only
  replaces the handler of a program that has left the page free. Firmware with
  a handler holds the page: EDK II's CSM (`LegacyBiosDxe`) allocates it, and so
  does OVMF's own shim for Windows 7 (`QemuVideoDxe/VbeShim.c`).

## If the firmware does not hand it out

| Page zero | INT 10h handler of the firmware | Result |
|---|---|---|
| readable | yes, typically a CSM | It is kept and Windows starts. |
| readable | no | UefiSeven explains and asks. **S** shuts the computer down, **C** starts Windows without a handler. Its boot configuration may need a change for that, see [boot-configuration.md](boot-configuration.md). |
| not readable | cannot be told | As above. |

`page_zero_refused=continue` in `UefiSeven.ini` skips the prompt. After that
UefiSeven does not access or release the page any more. UefiSeven does not
offer a return to the firmware, which would go on with its next boot option.
In QEMU that was the same disk again.

Two kinds of firmware are known to withhold the page:

- **EDK II from `edk2-stable202508`.** `AllocatePages` at address zero always
  fails with `EFI_NOT_FOUND`, even if the memory map lists the page as free
  (commit `91bb5cee36fe`, "MdeModulePkg: Don't Allocate Page 0").
- **Firmware with null pointer detection**, in EDK II bit 0 of
  `PcdNullPointerDetectionPropertyMask`. The page is not mapped. Even a read
  causes a page fault.

### Why there is no other way to provide the handler

- The address of the vector is fixed by the processor's real mode, which
  Windows 7 emulates. It cannot be moved.
- Writing to the page without owning it would overwrite memory of the
  firmware or of another program, or cause a page fault.
- Changing the memory map or the page tables behind the firmware's back is
  not covered by the UEFI Specification. `EFI_MEMORY_ATTRIBUTE_PROTOCOL` can
  map the page, but that does not make it ours.
- Microsoft's signing requirements go in the same direction: an application
  must not assume that page 0 is valid, and firmware is expected to mark it
  as not present.

### Looking for a handler without a page fault

If the allocation has failed, UefiSeven asks `EFI_MEMORY_ATTRIBUTE_PROTOCOL`
before it reads the vector:

| Answer | Page is read | Reason |
|---|---|---|
| no `EFI_MEMORY_RP` | yes | |
| `EFI_MEMORY_RP` | no | |
| an error | no | EDK II answers `EFI_UNSUPPORTED` if it finds no mapping. |
| there is no such protocol | yes | Firmware with a CSM can lack it, and its handler has to be found. |

EDK II had a CSM up to `edk2-stable202311` and has the protocol for X64 since
`edk2-stable202502`. Two risks remain:

- Firmware with null pointer detection but without the protocol faults at
  the read, as it did before this check existed. No UEFI service tells
  UefiSeven beforehand.
- A CSM on firmware that also unmaps the page and has the protocol is
  overlooked. UefiSeven then asks although there is a handler.

## Windows without a handler

Measured on 1 January 2027 with WinPE 3.1 x64 and the firmware bundled with
QEMU 11.1. The vector was empty in each case:

| Page zero | Display | Result |
|---|---|---|
| allocated by a test build of UefiSeven that installs no handler | standard VGA | runs without a picture |
| the same | Bochs display, which has no VGA registers | runs without a picture |
| held by a test program, so that UefiSeven is refused | standard VGA | runs without a picture |

"Runs" means that WinPE reaches user mode, `wpeinit` returns 0 and a typed
command is carried out. The screen stays at "Starting Windows". Windows has
loaded `vga.sys`, but no display driver such as `framebuf.dll`.

Two failures of the Windows boot manager were also seen with Debian OVMF
2026.11, which refuses page zero. Both occur on every start without UefiSeven,
and UefiSeven avoids both, see [boot-configuration.md](boot-configuration.md):

| Failure | When | Cause |
|---|---|---|
| `BlInitializeLibrary failed 0xc0000225` | always | Windows tries to allocate page zero. |
| page fault at address 0 in `bootmgfw.efi` | after a test program has made page zero inaccessible | The boot manager reads its load options even if it has none. This is taken from its disassembly. With load options, the fault does not occur. |

An earlier version of this note said that releasing page zero before the start
leads to boot error `0xc000000d` on OVMF 2025.02. That could not be reproduced:
WinPE started in all five variants of a later test. What caused the error is
not known. Windows does not need UefiSeven to hold the page, but the handler
does, because its vector must not be overwritten.

- **Not tested:** physical hardware, and the installation of a display driver
  on a system that runs without a picture.

## Results of 1 January 2027

QEMU 11.1 with the standard VGA display and WinPE 3.1 x64:

| Firmware | Page zero | Result |
|---|---|---|
| bundled with QEMU | allocated | `tests/300_windows/smoke_pe31_display.py` passes, also with `--high-vga` |
| bundled with QEMU | held by a test program | The prompt appears. After C, Windows runs without a picture, see above. |
| Debian OVMF 2020.11, which has its own handler | held by the firmware | The handler is kept, also with `replace_existing_handler=1` (tested on 2 January 2027 without Windows by `tests/200_firmware/int10h_cases.py`). |
| Debian OVMF 2026.11 | refused, mapped | The prompt appears. S turns the virtual machine off. After C, UefiSeven asks about the boot configuration. With the change, Windows runs without a picture. Without it, Windows stops with `0xc0000017`. |
| the same with the protocol turned on (`-fw_cfg name=opt/org.tianocore/UninstallMemAttrProtocol,string=n`) and the page set to `EFI_MEMORY_RP` by a test program | refused, not mapped | As above. Windows runs without a picture after the change. A build of UefiSeven without the check above caused one itself, at `0x42`. |

On OVMF 2025.02 without UefiSeven, the screen stays at "Starting Windows".
Whether Windows was running behind it was not checked.

- **Not tested:** physical hardware, firmware with a CSM, and firmware built
  with null pointer detection.

## Sources

- EDK II commit
  [`91bb5cee36fe`](https://github.com/tianocore/edk2/commit/91bb5cee36fe52ef012ddbead4f5932b3f9fd862)
  of 17 June 2025, `CoreInternalAllocatePages` in
  `MdeModulePkg/Core/Dxe/Mem/Page.c`, `EfiGetMemoryAttributes` in
  `UefiCpuPkg/CpuDxe/CpuPageTable.c` and
  `PcdNullPointerDetectionPropertyMask` in `MdeModulePkg/MdeModulePkg.dec`.
- Microsoft, *UEFI CA Memory Mitigation Requirements for Signing*,
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/uefi-ca-memory-mitigation-requirements>.
- *UEFI Specification 2.10*, which introduced `EFI_MEMORY_ATTRIBUTE_PROTOCOL`.
  Used through EDK II's header `MdePkg/Include/Protocol/MemoryAttribute.h`,
  not checked against the text of the specification.
