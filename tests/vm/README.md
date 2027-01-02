# Virtual machines for the tests

The tests do not know which hypervisor runs them. They describe a machine and
use the operations in [base.py](base.py):

```python
with backend(Machine(disk), work) as vm:          # turned on here, and always off at the end
    vm.wait_serial(re.compile(rb"READY").search, timeout=300)
    vm.screenshot(work / "screen.ppm")
```

[screen.py](screen.py) reads the size and the text of a screenshot.

## Options of every test

| Option | Meaning |
| --- | --- |
| `--hypervisor` | the backend. Default: the variable `HYPERVISOR`, else `qemu` |
| `--code`, `--vars` | other firmware. The tests do not change these files. |

## QEMU

[qemu.py](qemu.py) is the only backend so far. It needs `qemu-system-x86_64` on
`PATH` and uses `OVMF_CODE_4M.fd` and `OVMF_VARS_4M.fd` from `/usr/share/OVMF`, where
Debian and Ubuntu install them. The variable `OVMF_DIR` names another folder.
It can do everything in the table below, but a framebuffer above 4 GiB only with
[qemu-high-vga.patch](../300_windows/qemu-high-vga.patch).

## Adding a hypervisor

Write a class like `Qemu` in a new file and add it to `BACKENDS` in
[\_\_init\_\_.py](__init__.py). No test has to change.

Every backend must implement:

- `program`: the command that it needs on `PATH`
- `capabilities()`: which rows of the table below it can do
- `start()` and `stop()`: a machine as `Machine` describes it, with UEFI
  firmware, the raw disk image on IDE or SATA and two serial ports. A backend
  that needs another disk format converts the image and, in `stop()`, writes
  the changes back: the tests read logs from it.
- `running()`, `serial()`, `screenshot()` (a PPM file) and `press()`

It may leave out the following. A test that needs one of them is then
skipped and says why.

| Capability | What the backend does |
| --- | --- |
| `CHOOSE_FIRMWARE` | uses `Machine.code` and `Machine.vars` |
| `CHOOSE_CHIPSET` | uses `Machine.chipset` |
| `CHOOSE_DISPLAY` | offers the displays `NO_VGA` and `OTHER_VGA` |
| `HIGH_FRAMEBUFFER` | offers the display `HIGH_VGA` and `framebuffer_address()` |
| `SECURE_BOOT` | uses `Machine.secure_boot` with the keys in `Machine.vars` |
| `READ_MEMORY` | `read_words()` and `save_memory()` |
