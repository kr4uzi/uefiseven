"""Run with Python 3, NASM and the unicorn package. No firmware image needed."""
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_INSN, UC_MODE_16
from unicorn import x86_const as x86
from smoke_pe31_display import monitor_words

SOURCE = Path(__file__).resolve().parents[1] / 'UefiSevenPkg/Platform/UefiSeven'
ROM = 0xc0000
RETURN = 0x51234
STACK = 0x8000
EDID_SIZE = 128
DISPI, STANDARD, CL5446, PLANAR = 1, 2, 3, 0x80


def edid_block():
    data = bytearray(range(128))
    data[:8] = b'\0' + b'\xff' * 6 + b'\0'
    data[18:20] = bytes([1, 4])
    data[126] = 0
    data[127] = -sum(data[:127]) & 255
    return bytes(data)


def assemble(*args):
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory) / 'handler.bin'
        subprocess.run(['nasm', *args, '-o', out, SOURCE / 'Int10hHandler.asm'], check=True)
        return out.read_bytes()


class MonitorDump(unittest.TestCase):
    def test_vbe_rows(self):
        first = "000000000009d000: 0x00 0x02 0x00 0x9d 0x00 0x00 0x00 0x00\r\n"
        last = "000000000009d008: 0x80 0x02 0xe0 0x01\r\n"
        self.assertEqual(monitor_words(first + last, 6), (512, 0x9d00, 0, 0, 640, 480))
        with self.assertRaises(struct.error):
            monitor_words(first, 6)


class Int10h(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        header = (SOURCE / 'Int10hHandler.h').read_text()
        cls.image = bytes.fromhex(''.join(re.findall(r'0x([0-9A-Fa-f]{2}),', header)))

    def test_generated_code(self):
        self.assertEqual(self.image, assemble())
        for image in (self.image, assemble('-DDEBUG')):
            self.assertEqual(image[-EDID_SIZE:], bytes(EDID_SIZE))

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

    def invoke(self, ax, bx=0x1234, cx=0x4567, *, expected, mode=None, copy=b'', debug=False,
               dx=0xabcd, es=0x3000, di=0x200, edid=None, base=ROM, valid=True,
               backend=0, linear=True, after=None):
        cpu = Uc(UC_ARCH_X86, UC_MODE_16)
        cpu.mem_map(0, 1 << 20)
        image = assemble('-DDEBUG') if debug else self.image
        cpu.mem_write(base, image)
        cpu.mem_write(base, b'I' * 256 + b'M' * 256 if valid else bytes(512))
        if edid is not None:
            cpu.mem_write(base + len(image) - EDID_SIZE, edid)
        # The PCI check in the EFI producer sets only this private byte.
        selector = base + len(image) - EDID_SIZE - 1
        if backend:
            cpu.mem_write(selector, bytes([backend]))
        writes = []

        def read_port(cpu, port, size, data):
            if port == 0x1cf:
                self.assertEqual((backend, size), (DISPI, 2))
            else:
                self.assertEqual((port, size), (0x3da, 1))
                self.assertIn(backend & ~PLANAR, (DISPI, STANDARD, CL5446))
            return 0x41 if linear and port == 0x1cf else 0

        def write_port(cpu, port, size, value, data):
            writes.append((port, size, value))

        if not debug:
            cpu.hook_add(UC_HOOK_INSN, read_port, None, 1, 0, x86.UC_X86_INS_IN)
            cpu.hook_add(UC_HOOK_INSN, write_port, None, 1, 0, x86.UC_X86_INS_OUT)
        buffer = (es << 4) + di
        start = max(buffer - 1, 0)
        end = min(buffer + 257, 1 << 20)
        cpu.mem_write(start, b'?' * (end - start))
        cpu.mem_write(STACK, struct.pack('<HHH', 0x1234, 0x5000, 0x602))
        regs = dict(AX=ax, BX=bx, CX=cx, DX=dx, DS=0x123, ES=es,
                    DI=di, SI=0x333, BP=0x444, SS=0, SP=STACK, CS=base >> 4, EFLAGS=0x402)
        for name, value in regs.items():
            cpu.reg_write(getattr(x86, 'UC_X86_REG_' + name), value)
        # Bound execution to turn a spin into a test failure. The debug version
        # must return even with a UART that never becomes ready.
        cpu.emu_start(base + 512, RETURN, count=1500000 if debug else 2000)
        regs.update(CS=0x5000, IP=0x1234, SP=STACK + 6, EFLAGS=0x602, AX=expected)
        if mode is not None:
            regs['BX'] = mode
        for name, value in regs.items():
            self.assertEqual(cpu.reg_read(getattr(x86, 'UC_X86_REG_' + name)), value, name)
        expected_bytes = b'?' * (buffer - start) + copy + b'?' * (end - buffer - len(copy))
        self.assertEqual(cpu.mem_read(start, end - start), expected_bytes)

        self.assertEqual(cpu.mem_read(selector, 1)[0], backend if after is None else after)
        if not backend:
            self.assertEqual(writes, [])
        return writes

    def test_qemu_crash_mode(self):
        for base in (ROM, 0x9d000):
            ports = self.invoke(0x12, base=base, expected=0x20, backend=DISPI)
            self.assertEqual(ports[:2], [(0x1ce, 2, 4), (0x1cf, 2, 0)])
            self.assertIn((0x3c4, 2, 0x0604), ports)   # planar, no chain 4
            self.assertIn((0x3d4, 2, 0x4f01), ports)   # 80 columns
            self.assertIn((0x3d4, 2, 0xdf12), ports)   # 480 lines with overflow
            self.assertIn((0x3d4, 2, 0x2813), ports)   # 80 bytes per plane per line
            self.assertIn((0x3ce, 2, 0x0506), ports)   # A0000 aperture
            self.assertEqual(ports[-1], (0x3c0, 1, 0x20))
            self.invoke(0x4f03, expected=0x4f, backend=DISPI, base=base, mode=0x12, linear=False)
            for active in (False, True):
                writes = self.invoke(0x4f02, bx=0x40f1, expected=0x4f, base=base,
                                     backend=DISPI, linear=active)
                # An already active linear framebuffer must not be cleared.
                self.assertEqual(writes, [(0x1ce, 2, 4)] + ([] if active else [(0x1cf, 2, 0x41)]))
            self.invoke(0x4f03, expected=0x4f, backend=DISPI, base=base, mode=0x40f1)
            self.assertEqual(self.invoke(3, expected=0x30, backend=DISPI, base=base), [])

    def test_legacy_vga_ports(self):
        # Compare every VGA write against the sequence verified by the Windows test.
        common = self.invoke(0x12, base=0x9d000, expected=0x20, backend=DISPI)[2:]
        self.assertEqual({port for port, _, _ in common}, {0x3c2, 0x3c4, 0x3d4, 0x3ce, 0x3c0})
        self.assertEqual([value & 255 for port, _, value in common if port == 0x3c4], list(range(5)))
        cirrus = [(0x3c4, 2, 0x1206), (0x3c4, 2, 0x0007), (0x3d4, 2, 0x001b), (0x3d4, 2, 0x001d)]
        for backend, prefix in ((STANDARD, []), (CL5446, cirrus)):
            with self.subTest(backend=backend):
                def call(ax, **args):
                    return self.invoke(ax, base=0x9d000, backend=backend, **args)
                self.assertEqual(call(3, expected=0x30), [])
                self.assertEqual(call(0x4f03, expected=0x4f, mode=0x40f1), [])
                self.assertEqual(call(0x4f02, bx=0x40f1, expected=0x4f), [])
                self.assertEqual(call(0x12, expected=0x20, after=backend | PLANAR), prefix + common)
                self.assertEqual(self.invoke(0x12, base=0x9d000, backend=backend | PLANAR, expected=0x20),
                                 prefix + common)
        self.assertEqual(self.invoke(0x12, expected=0x20, base=0x9d000, backend=0xff), [])

    def test_terminal_vga_mode(self):
        # No generic mechanism exists to restore the previous linear framebuffer.
        def call(ax, **args):
            return self.invoke(ax, base=0x9d000, backend=STANDARD | PLANAR, **args)
        self.assertEqual(call(0x4f03, expected=0x4f, mode=0x12), [])
        self.assertEqual(call(0x4f02, bx=0x40f1, expected=0x014f), [])
        self.assertEqual(call(0x12, expected=0x20),
                         self.invoke(0x12, expected=0x20, base=0x9d000, backend=STANDARD, after=STANDARD | PLANAR))

    def test_unsupported(self):
        for ax in (0x4f01, 0x4f02, 0x4f10, 0x4f15, 0x4fff):
            with self.subTest(ax=hex(ax)):
                self.invoke(ax, expected=0x014f)
        for ax in (0x0013, 0x0e41):
            self.invoke(ax, expected=ax)

    def test_existing_modes(self):
        self.invoke(0x4f00, expected=0x004f, copy=b'I' * 256)
        for mode in (0xf1, 0x40f1):
            self.invoke(0x4f01, cx=mode, expected=0x004f, copy=b'M' * 256)
        self.invoke(0x4f02, bx=0x40f1, expected=0x004f)
        self.invoke(0x4f03, expected=0x004f, mode=0x40f1)
        self.invoke(0x0003, expected=0x0030)
        self.invoke(0x0012, expected=0x0020)

    def test_withdrawn_mode(self):
        for ax in (0x4f00, 0x4f01, 0x4f02, 0x4f03, 0x4f15):
            self.invoke(ax, bx=0x40f1, cx=0xf1, valid=False, expected=0x014f)
        # Losing the linear mode does not remove the verified legacy path.
        self.assertEqual(self.invoke(0x12, expected=0x20, base=0x9d000, backend=DISPI, valid=False),
                         self.invoke(0x12, expected=0x20, base=0x9d000, backend=DISPI))
        self.assertEqual(self.invoke(0x12, expected=0x20, base=0x9d000, backend=STANDARD, after=STANDARD | PLANAR,
                                     valid=False),
                         self.invoke(0x12, expected=0x20, base=0x9d000, backend=STANDARD, after=STANDARD | PLANAR))

    def test_relocated_handler(self):
        self.invoke(0x4f00, base=0x9d000, expected=0x004f, copy=b'I' * 256)
        self.invoke(0x4f01, cx=0x40f1, base=0x9d000, expected=0x004f, copy=b'M' * 256)
        block = edid_block()
        self.invoke(0x4f15, bx=1, cx=0, dx=0, edid=block, base=0x9d000, expected=0x004f, copy=block)

    def test_ddc(self):
        block = edid_block()
        self.invoke(0x4f15, bx=0, cx=0, es=0, di=0, edid=block, expected=0x004f, mode=0x0102)
        for debug in (False, True):
            self.invoke(0x4f15, bx=1, cx=0, dx=0, edid=block, expected=0x004f, copy=block, debug=debug)
        self.invoke(0x4f15, bx=1, cx=0, dx=0, di=0xff80, edid=block, expected=0x004f, copy=block)

    def test_invalid_edid(self):
        block = edid_block()
        # A bad header with a valid checksum must also fail.
        bad_header = block[:7] + b'\x01' + block[8:127] + bytes([(block[127] - 1) & 255])
        bad_sum = block[:127] + bytes([block[127] ^ 1])
        for data in (None, bad_header, bad_sum):
            for op in (0, 1):
                self.invoke(0x4f15, bx=op, cx=0, dx=0, edid=data, expected=0x014f)

    def test_ddc_unsupported(self):
        for op, port, block in ((2, 0, 0), (0, 1, 0), (1, 1, 0), (1, 0, 1), (1, 0, 0x100)):
            with self.subTest(op=op, port=port, block=block):
                self.invoke(0x4f15, bx=op, cx=port, dx=block, edid=edid_block(), expected=0x014f)
        for es, di in ((0, 0), (0x3000, 0xff81), (0xffff, 0)):
            self.invoke(0x4f15, bx=1, cx=0, dx=0, es=es, di=di, edid=edid_block(), expected=0x014f)

    def test_debug_without_uart(self):
        self.invoke(0x4f01, expected=0x014f, debug=True)


if __name__ == '__main__':
    unittest.main()
