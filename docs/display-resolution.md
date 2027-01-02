# Why there is no resolution setting

Before UefiSeven starts Windows, it sets the resolution that the monitor
prefers, or keeps the current one if the firmware does not offer that. A
setting for another resolution had no visible effect in our tests, because
Windows did not keep the one that it found.

## What was measured

WinPE 3.1 x64 with the boot manager 6.1.7601.27515, on QEMU 11.1 (standard VGA)
with the OVMF firmware that comes with it, 1 January 2027:

| Resolution set before Windows started | Resolution of the desktop |
| --- | --- |
| 800x600 | 1024x768 |
| 1280x800 | 1024x768 |
| 1280x1024 | 1024x768 |
| 1920x1080 | 1024x768 |

The change happens before Windows has left the firmware's boot services, so in
the Windows boot manager or in the loader that it starts. UefiSeven reads the
resolution again at that moment and gives the new one to Windows.
[smoke_pe31_display.py](../tests/300_windows/smoke_pe31_display.py) compares it with the
actual picture. We do not know why 1024x768 is chosen.

## Earlier versions

The first version of UefiSeven in this repository (commit `9959b1f50`, August
2020) set 1024x768 itself, with the comment "Windows 7 prefers a 1024x768
resolution". It also described only this size to Windows, "as expected by
Windows installer". So Windows was never offered another size, and these
versions do not show what it would have chosen on its own.

The maintainer reports the same resolution for VgaShim, from which UefiSeven
descends. This repository contains nothing that confirms it.

## What is not covered

- Firmware that does not offer 1024x768.
- Physical hardware.
- An installed Windows 7. With a driver made for the graphics card, that driver
  sets the resolution anyway.
