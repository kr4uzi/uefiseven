"""Run with Python 3, NASM and the unicorn package. No firmware image needed."""
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_MODE_16
from unicorn import x86_const as x86

SOURCE = Path(__file__).resolve().parents[1] / 'UefiSevenPkg/Platform/UefiSeven'
ROM = 0xc0000
RETURN = 0x51234
STACK = 0x8000
BUFFER = 0x30200


def assemble(*args):
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory) / 'handler.bin'
        subprocess.run(['nasm', *args, '-o', out, SOURCE / 'Int10hHandler.asm'], check=True)
        return out.read_bytes()


class Int10h(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        header = (SOURCE / 'Int10hHandler.h').read_text()
        cls.image = bytes.fromhex(''.join(re.findall(r'0x([0-9A-Fa-f]{2}),', header)))

    def test_generated_code(self):
        self.assertEqual(self.image, assemble())

    def test_regeneration_failure_preserves_header(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            for ext in ('asm', 'sh', 'h'):
                shutil.copy(SOURCE / f'Int10hHandler.{ext}', tmp)
            header = tmp / 'Int10hHandler.h'
            original = header.read_bytes()
            # Fail the final conversion after the assembler has succeeded.
            awk = tmp / 'awk'
            awk.write_text('#!/bin/sh\nexit 1\n')
            awk.chmod(0o755)
            result = subprocess.run(['sh', tmp / 'Int10hHandler.sh'],
                                    env=dict(os.environ, PATH=f"{tmp}:{os.environ['PATH']}"))
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(header.read_bytes(), original)
            self.assertFalse(list(tmp.glob('*.tmp.*')))
            # Ensure the success path actually replaces a stale header.
            header.write_bytes(b'stale')
            subprocess.run(['sh', tmp / 'Int10hHandler.sh'], check=True)
            self.assertIn(b'INT10H_HANDLER[]', header.read_bytes())
            self.assertNotIn(b'\n', header.read_bytes().replace(b'\r\n', b''))

    def invoke(self, ax, bx=0x1234, cx=0x4567, *, expected, mode=None, copy=None, debug=False):
        cpu = Uc(UC_ARCH_X86, UC_MODE_16)
        cpu.mem_map(0, 1 << 20)
        cpu.mem_write(ROM, assemble('-DDEBUG') if debug else self.image)
        cpu.mem_write(ROM, b'I' * 256 + b'M' * 256)
        cpu.mem_write(BUFFER - 1, b'?' * 258)
        cpu.mem_write(STACK, struct.pack('<HHH', 0x1234, 0x5000, 0x602))
        regs = dict(AX=ax, BX=bx, CX=cx, DX=0xabcd, DS=0x123, ES=0x3000,
                    DI=0x200, SI=0x333, BP=0x444, SS=0, SP=STACK, CS=ROM >> 4, EFLAGS=0x402)
        for name, value in regs.items():
            cpu.reg_write(getattr(x86, 'UC_X86_REG_' + name), value)
        # Bound execution to turn a spin into a test failure. The debug version
        # must return even with a UART that never becomes ready.
        cpu.emu_start(ROM + 512, RETURN, count=1500000 if debug else 2000)
        regs.update(CS=0x5000, IP=0x1234, SP=STACK + 6, EFLAGS=0x602, AX=expected)
        if mode is not None:
            regs['BX'] = mode
        for name, value in regs.items():
            self.assertEqual(cpu.reg_read(getattr(x86, 'UC_X86_REG_' + name)), value, name)
        self.assertEqual(cpu.mem_read(BUFFER - 1, 258), b'?' + (copy or b'?') * 256 + b'?')

    def test_unsupported(self):
        for ax in (0x4f01, 0x4f02, 0x4f10, 0x4f15, 0x4fff):
            with self.subTest(ax=hex(ax)):
                self.invoke(ax, expected=0x014f)
        for ax in (0x0013, 0x0e41):
            self.invoke(ax, expected=ax)

    def test_existing_modes(self):
        self.invoke(0x4f00, expected=0x004f, copy=b'I')
        for mode in (0xf1, 0x40f1):
            self.invoke(0x4f01, cx=mode, expected=0x004f, copy=b'M')
        self.invoke(0x4f02, bx=0x40f1, expected=0x004f)
        self.invoke(0x4f03, expected=0x004f, mode=0x40f1)
        self.invoke(0x0003, expected=0x0030)
        self.invoke(0x0012, expected=0x0020)

    def test_debug_without_uart(self):
        self.invoke(0x4f01, expected=0x014f, debug=True)


if __name__ == '__main__':
    unittest.main()
