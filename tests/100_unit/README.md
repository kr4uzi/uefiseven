# Unit tests

These tests need no virtual machine and no firmware image.

| Run from the repository root | Needs |
| --- | --- |
| `bash tests/100_unit/run.sh ../edk2` | x86-64 Linux or macOS, `gcc` (on macOS that is clang) and the EDK II tree for its headers |
| `python3 tests/100_unit/test_int10h.py -v` | NASM and the Python package `unicorn` 2.1.4 |

`run.sh` builds each `test_*.c` with the modules of UefiSeven that it checks,
and with the address and undefined behavior sanitizers. `print_lib.c` is
EDK II's own text formatting, so that the tests see the messages that a user
sees. `test_int10h.py` runs the assembled INT 10h handler in an emulator, and
checks that `Int10hHandler.h` belongs to `Int10hHandler.asm`.

**A pass means** that the code does what the tests expect from it, with
firmware and a display that the tests imitate. It says nothing about real
firmware or Windows. `run.sh` stops at the first failure and prints one line for
each test that passed.

What is checked in detail is in the [main README](../../README.md#tests).
