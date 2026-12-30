# Windows 7 graphics after UEFI handoff

Research notes for a future prototype. The branch contains no hypervisor or PCI relocation code.
Start from [PR #1 at 044a86d](https://github.com/kr4uzi/uefiseven/tree/044a86db5f4ee69899990eca8076e480e7752482).
Keep [signing and enrollment](https://github.com/kr4uzi/uefiseven/pull/3) separate from the display experiment.

**First decision.** On a VGA-capable GPU, try [firmware placement below 4 GiB](#firmware-placement-below-4-gib) first.
If the framebuffer must stay high, investigate a low guest address translated to the real framebuffer.
If the GPU lacks VGA registers, address translation alone cannot make the Windows 7 driver work.

## What counts as a pass

Use Windows 7 x64 without CSM, a trusted EFI application and the Microsoft boot manager from KB5073695.
Keep Secure Boot on, Windows test signing off and Windows binaries unchanged on disk and in memory.
Keep a successful allocation of physical page zero through `Launch()` even if video setup fails.
In the OVMF 2025.02 controls with an empty INT 10h vector, releasing it early reproduced
`0xc000000d`. The video handler has its own allocation.

| Objective | Required evidence |
| --- | --- |
| Boot | COM1 reports `UEFISEVEN_WPEINIT_0`. An unchanged logo can coexist with this result. |
| Desktop | Capture the prompt, typed text in Notepad and Find. Compare the scanout, VBE pitch and base against GOP and PCI. Record the preferred timing separately. |
| Crash | In a separate disposable VM, capture the manual stop message and full code `0x000000E2`. A kernel trace or serial message only establishes the stop. |

## Firmware placement below 4 GiB

Above 4G Decoding permits high MMIO. Firmware can still [assign a 64-bit GPU BAR low while another
device uses a high address](#mixed-low-and-high-mmio). Check the CPU-visible GOP surface before changing setup.

1. Leave CSM off. Start with the existing settings. Enable `logfile=1` and inspect
   `FrameBufferBase`, resolution, pixel format and `PixelsPerScanLine` in `UefiSeven.log`.
   For the supported 32-bit formats, the exclusive end is
   `base + 4 × pixels per scanline × height`. It must be at most `0x100000000`.
   This log records the pre-launch mode. The loader can change it before handoff.
2. If the framebuffer is high, prefer a primary GPU setting such as [ASRock Rack’s Force Primary VGA Below 4G](https://download.asrock.com/Manual/E3C246D4U2-2T.pdf#page=54).
   With a large GPU aperture, try disabling [Resizable BAR](https://www.intel.com/content/www/us/en/support/articles/000090831/software.html)
   and recheck. Reducing the requested size does not guarantee low placement.
3. Consider disabling Above 4G Decoding globally only if necessary. Record the old settings first.
   Other PCI devices can [run out of low address space](https://www.supermicro.com/en/support/faqs/faq.php?faq=27799).

[UEFI PI 1.9, vol. V §11.6](https://uefi.org/specs/PI/1.9/V5_PCI_Platform.html) defines an optional
`EFI_INCOMPATIBLE_PCI_DEVICE_SUPPORT_PROTOCOL`. Its `CheckDevice` policy can constrain a particular
64-bit BAR to 32-bit addressing. Firmware must supply it before boot device selection.
[EDK II consumes it during enumeration](https://github.com/tianocore/edk2/blob/edk2-stable202502/MdeModulePkg/Bus/Pci/PciBusDxe/PciEnumeratorSupport.c#L1393-L1446).
By the time UefiSeven runs the allocator has finished. [SetBarAttributes](https://uefi.org/specs/UEFI/2.11/14_Protocols_PCI_Bus_Support.html)
sets attributes within an existing range. It cannot request another base.
Even a driver loaded via a `Driver####` option runs too late on OVMF. The platform
[connects root bridges](https://github.com/tianocore/edk2/blob/edk2-stable202502/OvmfPkg/Library/PlatformBootManagerLib/BdsPlatform.c#L482-L503)
before BDS [processes those entries](https://github.com/tianocore/edk2/blob/edk2-stable202502/MdeModulePkg/Universal/BdsDxe/BdsEntry.c#L887-L902).

PR #1 already [tries other modes](../UefiSevenPkg/Platform/UefiSeven/Display.c#L272-L323) and
[checks other GOP outputs](../UefiSevenPkg/Platform/UefiSeven/Display.c#L430-L524).
This helps if firmware exposes a suitable surface. [OVMF’s QEMU driver](https://github.com/tianocore/edk2/blob/edk2-stable202502/OvmfPkg/QemuVideoDxe/Gop.c#L65-L74)
uses the same BAR for every mode on this adapter. A smaller mode cannot bring a high base below 4 GiB.

## Address width and display mode are separate problems

[VBE 3.0, function 4F01h](https://www.phatcode.net/res/221/files/vbe30.pdf#page=46) gives `PhysBasePtr` 32 bits.
The stock x64 WinPE driver mapped `0x80000000` even when the adjacent test DWORD was 1.
In a separate comparison with Secure Boot off, a reference loader changed Windows code in memory.
Its altered video driver consumed both DWORDs, mapping `0x102000000` with the PCI BAR still high.
That observation rules out copying its VBE table as a solution for the stock driver.
Never truncate an address. Check the last visible byte, including scanline padding.

The following controls used QEMU 10.0.13, Q35, TCG, two Nehalem vCPUs, 1536 MiB, OVMF 2025.02,
WinPE 3.1 x64, Secure Boot and a standard VGA test device with a 64-bit, 16 MiB BAR 0.
No Windows helper, guest hypervisor or host renderer participated. Each row reached `wpeinit=0`.

| Configuration | BAR 0 at `wpeinit` | Display result |
| --- | --- | --- |
| PR #1, firmware assigned high | `0x102000000` | Both VBE blocks empty. Interactive 640×480 planar VGA via `0xA0000`. Separate visible 640×480 stop. |
| PR #1, firmware assigned low | `0x80000000` | Linear 1024×768, 4096 bytes per row. Interactive Notepad and Find. |
| Same low assignment, 1920×1080 initial GOP | `0x80000000` | Loader switched to 1024×768. Both normal boot and `quietboot` passed at 1024×768. |
| Lab EFI moved the BAR alone | `0x90000000` | Black frame at the marker. UefiSeven rejected the mismatch and left INT 10h at `0000:0000`. |
| Lab move plus corrected private VBE address | `0x90000000` | Black early capture, then interactive 1024×768, pitch 4096. Separate visible 640×480 stop. |

The late move was a disposable root-bus experiment before launching Windows. The original base was
`0x102000000`. Even with an aligned low MMIO reservation and PCI readback of `0x9000000c` including
flags, both `GetBarAttributes()` and GOP still reported `0x102000000`. The working variant corrected
UefiSeven’s own snapshots, including the final mode refresh. It did not repair firmware state.
See EDK II’s [PCI resource cache](https://github.com/tianocore/edk2/blob/edk2-stable202502/MdeModulePkg/Bus/Pci/PciBusDxe/PciIo.c#L1898-L1903)
and [GOP address source](https://github.com/tianocore/edk2/blob/edk2-stable202502/OvmfPkg/QemuVideoDxe/Gop.c#L65-L74).

The corrected build’s final Notepad capture was byte-identical to the firmware-assigned low control.
One crash trial exited during startup before reaching the marker. A rerun displayed the full stop code.
Its raw PPM matched the high-BAR planar control byte for byte. The black early capture came from
27 seconds after QEMU startup, when the firmware-assigned control already showed the Windows logo.

**Keep live relocation out of PR #1.** [PCI Firmware Specification 3.3, §3.5](https://pcisig.com/PCIConventional/Specs/Firmware/_3.3)
reserves BAR assignment to the firmware PCI enumerator and prohibits changes by UEFI applications.
A platform allocator must fit the whole aligned BAR through each bridge window and account for other devices,
CPU address translation, ACPI resources and OS reassignment. A low block of RAM cannot substitute for routed MMIO.
A large resizable BAR may exceed the available space even if the visible image is small.

### Can we keep the preferred resolution?

PR #1 [refreshes VBE at handoff](../UefiSevenPkg/Platform/UefiSeven/UefiSeven.c#L328-L357)
to match the output that the loader actually left active. A separate lab handler kept the original
geometry and programmed [QEMU DISPI](https://www.qemu.org/docs/master/specs/standard-vga.html)
when Windows requested VBE Set Mode (`4F02h`). The lab counted requests in the reserved handler page
and compared them with the QEMU scanout. Advertising a mode alone cannot switch the hardware.

* **1280×800** passed both after the lab move and with firmware placement at `0x80000000`.
  In both cases the early frame was 1024×768. One Set Mode request restored 1280×800 with a
  5120-byte pitch. The stock driver rendered Notepad, input and Find. The stop test above used
  the 1024×768 build. Crash rendering with this separate restoration code remains untested.
* **1920×1080** failed. The VBE table described 1920×1080 with a 7680-byte pitch.
  Windows issued two mode 12h requests and no VBE Set Mode request. The visible prompt was 640×480.
  A repeat with QEMU’s 1080p EDID base block available through VBE/DDC produced the same capture.
  The handler recorded no DDC request. Why Windows skipped this mode remains open.

This restoration step depends on the virtual adapter. A physical GPU would need the desired mode to
survive the Windows loader or an adapter-specific way to restore it after boot services end.
For the next resolution test, compare the Windows mode list and selection at 1280×800 and 1920×1080
with firmware placement held fixed. Check which mode the driver offers before changing the handler.

### Reproduce the firmware controls

Use the [WinPE build and test instructions](../README.md#optional-windows-pe-31-boot-test) and
[display harness](../tests/smoke_pe31_display.py). Stock QEMU standard VGA uses a 32-bit BAR.
For these comparisons use the same 64-bit BAR fixture described there on every run.
Add the following QEMU options through a wrapper. Use private OVMF variables with the test signer enrolled.

| Placement on this fixture | Extra QEMU arguments | Harness option |
| --- | --- | --- |
| Low | `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0` | Omit `--high-vga` |
| 4 GiB | `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=32` | `--high-vga` |
| 4 GiB + 32 MiB | `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=64 -device pci-testdev,membar=32M` | `--high-vga` |
| 32 GiB | Default on this fixture | `--high-vga` |

[OVMF’s experimental option](https://github.com/tianocore/edk2/blob/edk2-stable202502/OvmfPkg/Library/PlatformInitLib/MemDetect.c#L541-L589)
changes the whole 64-bit aperture. The harness compares QMP `query-pci` and the GOP log with
`--high-vga`. For the low and relocated runs we added equivalent logging to the lab harness.
For 1080p, set OVMF’s preferred resolution to 1920×1080 and add `-global VGA.xres=1920 -global VGA.yres=1080`.
The quiet boot repeat used [PR #4’s temporary BCD edit](https://github.com/kr4uzi/uefiseven/blob/2d25498c0370bbb4fe88f68223e10f3b304714a3/tests/smoke_gop.py#L49-L69).
Run once for the desktop and again with `--crash-screen`, using `--secure-boot --vars <private.fd>` and distinct screenshots.
The earlier boundary runs covered the desktop at exactly 4 GiB and the stop at 32 GiB.
The late-move and DISPI restoration trials are observations from lab-only builds outside this branch.

### Mixed low and high MMIO

Use the same 64-bit VGA fixture and PR #1 build. Keep standard VGA on the main bus. Add these
arguments via the wrapper, varying only `X-PciMmio64Mb`. Use `--high-vga` only for the 2048 MiB case.
UefiSeven makes no PCI assignments. The aperture size is an OVMF test control. Motherboard setup menus vary.

```sh
-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=1024 \
-device pci-testdev,id=large,membar=1G \
-device pxb-pcie,id=ex,bus_nr=64 \
-device pcie-root-port,id=g,bus=ex,chassis=7,hotplug=off \
-device pci-testdev,membar=32M,bus=g,id=high
```

| High aperture (MiB) | VGA BAR 0 | Main bus test BAR | Second root test BAR | WinPE desktop |
| --- | --- | --- | --- | --- |
| 2048 | `0x140000000` | `0x100000000` | `0x142000000` | 640×480 planar |
| 1024 | `0xC0000000` | `0x80000000` | `0x100000000` | 1024×768 linear |
| 0 | `0xC0000000` | `0x80000000` | `0xC2000000` | 1024×768 linear |

All three Secure Boot runs passed the serial marker, Notepad input and Find checks. The lab harness
walked QMP `query-pci` recursively to verify that the VGA and second root BARs stayed at their
early addresses through `wpeinit`. The VGA BAR matched the EFI log in every run.
A separate `--crash-screen` run with the 1024 MiB aperture displayed `STOP 0x000000E2` at
640×480. Its raw frame matched the earlier planar stop control byte for byte.

With 1 GiB available high, the first root’s combined request exceeds it. EDK II can
[retry below 4 GiB](https://github.com/tianocore/edk2/blob/edk2-stable202502/MdeModulePkg/Bus/Pci/PciHostBridgeDxe/PciHostBridge.c#L995-L1034).
The second root still fits above 4 GiB. This demonstrates allocation policy in a VM.
Do not try to exhaust PCI resources on hardware. In a separate layout with VGA behind a second
root port, its BAR was low at `0x81000000`, but OVMF exposed no usable GOP there. WinPE reached
the marker with an empty INT 10h vector and the display stayed uninitialized.

## When the display has no VGA ports

* **Stock desktop.** With `-vga none -device bochs-display,id=bochs,romfile=` the device still has
  PCI ID `1234:1111`, but class `0380` and no legacy VGA I/O. WinPE reached the serial marker with
  a frozen logo. The stock `vga.sys` probes graphics controller registers at `0x3CE/0x3CF` before VBE.
  No suitable signed generic Win7 x64 replacement was established. Windows 8 BasicDisplay remains unproven.
* **Stock crash display.** The WinPE 6.1.7601.17514 kernel contains its own `VidInitialize` and
  `VgaIsPresent` routines. Replacing a separate `bootvid.dll` would miss this path. On Bochs the stop
  reached `KiBugCheckData[0] = 0xE2`. Seventeen `InbvDisplayString` requests produced zero calls to
  `VidDisplayString`. Kernel 6.1.7601.28116 was checked statically only. A second VGA controller,
  the emulated Cirrus CL-GD5446, passed both 640×480 tests with `legacy_vga=1`. Physical GPUs remain untested.
* **[PR #4 at 2d25498](https://github.com/kr4uzi/uefiseven/blob/2d25498c0370bbb4fe88f68223e10f3b304714a3/experiments/gop-console/README.md).**
  With INT 10h empty, WinPE starts `U7Console.exe --desktop` after `wpeinit`. It reconstructs visible
  GDI windows with `PrintWindow`, centers 800×600 on 1024×768 and sends changed rows through WmiAcpi
  to an SSDT method. The helper needs a fixed low surface. Its WMI calls stopped at bugcheck.
  [Bugcheck callbacks run at HIGH_LEVEL](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/writing-a-bug-check-callback-routine)
  while [WMI method execution](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-iowmiexecutemethod)
  requires APC_LEVEL or lower.
* **Emergency Management Services (EMS).** With EMS enabled and [SPCR](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/serial-port-console-redirection-table)
  selecting COM2, WinPE emitted the stop code and parameters without SAC. AML `_INI` and `_CRS` ran,
  yet an ACPI declaration alone left 1,075 transmit writes without a receiver. Redirecting writes to
  a pixel left just the last byte (`0x0A`). Only a host QTest renderer turned the stream into text in
  that experiment. Boot services end at [ExitBootServices](https://uefi.org/specs/UEFI/2.11/07_Services_Boot_Services.html#efi-boot-services-exitbootservices).
  Retaining memory or an EFI runtime image supplies no automatic callback on port writes.
  Verify EMS separately on installed Windows 7 Professional. The two SAC files examined came from
  its recovery WIM and were absent from the main image.

## Smallest useful hypervisor experiments

These are proposals. No resident monitor has been tested here. Require a trusted boot path,
no Windows patches and an explicit way to boot the normal EFI path if prerequisites fail.

1. **Establish a baseline.** Verify Intel VT-x with EPT or AMD-V with NPT in the test environment.
   Start with one vCPU and unchanged mappings. Test handoff, reboot and a second CPU including INIT/SIPI
   before making display claims. VT-d or AMD-Vi controls device DMA separately. CPU translation cannot
   isolate monitor memory from an unrestricted bus master. Assess DMA isolation before hardware use.
   Without CPU virtualization a software emulator would be a substantially different project.
2. **High framebuffer with VGA present.** Leave the device BAR high. Reserve a conflict-free low
   guest MMIO range and map it to the actual framebuffer using second-level translation. Preserve the
   page offset, pitch, pixel format, caching and full visible extent. Expose the guest address via VBE.
   Verify guest PCI resources, ACPI and the memory map agree and survive Windows enumeration.
   Reject conflicts and address overflow. Stop using the surface when a native display driver takes over.
3. **Crash text without VGA.** First prove the target Windows edition emits EMS. If it does, test
   a virtual 16550 on a free COM port described by SPCR and a bounded text renderer on a known active
   surface. Require visible code and parameters without a host process drawing. This would be a new
   diagnostic screen, distinct from the Windows stop screen.
4. **Stock desktop and native stop screen without VGA.** Test VGA discovery, port semantics, the
   planar `0xA0000` aperture, mode 12h and conversion to the actual scanout. Validate the two independent
   VGA probes. A port readback alone gives no evidence that planar writes reach the screen.

### Source pointers

* [MiniVisorPkg](https://github.com/tandasat/MiniVisorPkg/blob/4ec21d6efae00e82e70b5acfa8dcdaa94f06a63c/README.md#L31-L44)
  is an Intel research starting point. Inspect [EFI CPU startup](https://github.com/tandasat/MiniVisorPkg/blob/4ec21d6efae00e82e70b5acfa8dcdaa94f06a63c/Sources/Platform/EFI/EfiHostInitialization.c#L334-L360).
  Its [build guide](https://github.com/tandasat/MiniVisorPkg/blob/4ec21d6efae00e82e70b5acfa8dcdaa94f06a63c/Docs/Building_and_Debugging.md#L93-L96)
  assumes Secure Boot off. Win7 compatibility and signed launch need independent verification.
* [ReBIOS](https://github.com/ReBIOS-Project/ReBIOS/blob/6563adb31c968b0214c1cb8b79319d2074b80602/README.md#L119-L138)
  boots a legacy guest with SeaBIOS. Study its [guest aperture](https://github.com/ReBIOS-Project/ReBIOS/blob/6563adb31c968b0214c1cb8b79319d2074b80602/src/virt/pci_plan.c#L952-L958),
  [framebuffer mapping](https://github.com/ReBIOS-Project/ReBIOS/blob/6563adb31c968b0214c1cb8b79319d2074b80602/src/virt/vga.c#L1050-L1066)
  and [display handoff](https://github.com/ReBIOS-Project/ReBIOS/blob/6563adb31c968b0214c1cb8b79319d2074b80602/src/virt/vga.c#L4074-L4080).
  Preserve native EFI boot here. Review licensing before reusing code.
