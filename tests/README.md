# Tests

The number of a folder says what its tests need. Start with the low ones.

| Folder | Contents | Needs | In CI |
| --- | --- | --- | --- |
| [000_assumptions](000_assumptions/README.md) | Probes for [working assumptions](000_assumptions/README.md#assumptions) about Windows or firmware. They do not test UefiSeven itself. | a virtual machine with WinPE 3.1, started by hand | no |
| [100_unit](100_unit/README.md) | The C code with mock firmware, and the INT 10h handler in an emulator | a compiler or Python, a few seconds | yes |
| [200_firmware](200_firmware/README.md) | The built EFI application on real firmware: which INT 10h handler is there in the end | a virtual machine, without Windows | yes |
| 220_secureboot | Secure Boot. Reserved, the tests come with a later change. | | |
| [300_windows](300_windows/README.md) | UefiSeven and the Windows that it starts | a virtual machine with WinPE 3.1, several minutes | no |
| [vm](vm/README.md) | Not a test: the virtual machines for 000, 200, 220 and 300. It has no number because Python cannot import such a folder. | | |

[handler_image.py](handler_image.py) holds the layout of the INT 10h handler,
which 100, 200 and 300 check.

Exit status 0 means passed and 77 means skipped: the hypervisor or the firmware
cannot do what the test needs, and the output says what that is. Everything else
is a failure. Only the probes in 000 have [more results](000_assumptions/README.md).
