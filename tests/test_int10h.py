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
OFF, AVAILABLE, PLANAR = 0, 1, 2

# Every port write of the mode 12h switch, in order. Only registers of the
# original IBM VGA appear: 640x480 timings, four planes at A0000.
SEQUENCER = [0x03, 0x01, 0x0f, 0x00, 0x06]
CRTC = [0x5f, 0x4f, 0x50, 0x82, 0x54, 0x80, 0x0b, 0x3e, 0x00, 0x40, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0xea, 0x8c, 0xdf, 0x28, 0x00, 0xe7, 0x04, 0xe3, 0xff]
GRAPHICS = [0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0f, 0xff]
ATTRIBUTE = [0x01, 0x00, 0x0f, 0x00, 0x00]


def indexed(port, values):
    return [(port, 2, value << 8 | index) for index, value in enumerate(values)]


MODE_12H = ([(0x3c2, 1, 0xe3)] + indexed(0x3c4, SEQUENCER)
            + [(0x3d4, 2, 0x0e11)] + indexed(0x3d4, CRTC) + indexed(0x3ce, GRAPHICS)
            + [(0x3c0, 1, byte) for index, value in enumerate(ATTRIBUTE) for byte in (0x10 + index, value)]
            + [(0x3c0, 1, 0x20)])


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
        cls.header = header
        cls.image = bytes.fromhex(''.join(re.findall(r'0x([0-9A-Fa-f]{2}),', header)))

    def test_generated_code(self):
        self.assertEqual(self.image, assemble())
        # The EFI application finds the VGA state and EDID from the end.
        for image in (self.image, assemble('-DDEBUG')):
            self.assertEqual(image[-EDID_SIZE - 1:], bytes(EDID_SIZE + 1))

    def test_header_is_valid_c(self):
        # A sed without GNU extensions once left "0x  ," tokens in the array.
        rows = self.header.split('STATIC CONST UINT8 INT10H_HANDLER[] = {\n')[1].split('};')[0].splitlines()
        self.assertTrue(rows)
        for row in rows:
            self.assertRegex(row, r'^  /\* [0-9A-F]{8} .{30} \*/ ( 0x[0-9A-F]{2},)+$')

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
               vga=OFF, after=None):
        cpu = Uc(UC_ARCH_X86, UC_MODE_16)
        cpu.mem_map(0, 1 << 20)
        image = assemble('-DDEBUG') if debug else self.image
        cpu.mem_write(base, image)
        cpu.mem_write(base, b'I' * 256 + b'M' * 256 if valid else bytes(512))
        if edid is not None:
            cpu.mem_write(base + len(image) - EDID_SIZE, edid)
        # The PCI check in the EFI application sets only this private byte.
        state = base + len(image) - EDID_SIZE - 1
        self.assertEqual(cpu.mem_read(state, 1)[0], OFF)
        cpu.mem_write(state, bytes([vga]))
        writes = []

        def read_port(cpu, port, size, data):
            # The only read resets the attribute controller's flip-flop,
            # immediately before its first index write.
            self.assertEqual((port, size), (0x3da, 1))
            self.assertNotEqual(vga, OFF)
            self.assertNotIn(0x3c0, [port for port, _, _ in writes])
            writes.append('read 3da')
            return 0

        def write_port(cpu, port, size, value, data):
            writes.append((port, size, value))

        if not debug:
            cpu.hook_add(UC_HOOK_INSN, read_port, None, 1, 0, x86.UC_X86_INS_IN)
            cpu.hook_add(UC_HOOK_INSN, write_port, None, 1, 0, x86.UC_X86_INS_OUT)
        buffer = (es << 4) + di
        start = max(buffer - 1, 0)
        # Cover the OemData half of a 512 byte 'VBE2' buffer, which stays unused.
        end = min(buffer + 513, 1 << 20)
        cpu.mem_write(start, b'?' * (end - start))
        # A copy that wrapped past offset FFFFh would land here.
        wrapped = cpu.mem_read(es << 4, 16)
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
        if di >= 16:
            self.assertEqual(cpu.mem_read(es << 4, 16), wrapped)

        self.assertEqual(cpu.mem_read(state, 1)[0], vga if after is None else after)
        if vga == OFF:
            self.assertEqual(writes, [])
        return writes

    def test_mode_12h_ports(self):
        self.assertEqual(len(MODE_12H), 1 + 5 + 1 + 25 + 9 + 10 + 1)
        expected = MODE_12H[:-11] + ['read 3da'] + MODE_12H[-11:]
        for base in (ROM, 0x9d000):
            for vga in (AVAILABLE, PLANAR):   # a repeated request programs again
                with self.subTest(base=hex(base), vga=vga):
                    self.assertEqual(self.invoke(0x12, base=base, expected=0x20, vga=vga, after=PLANAR),
                                     expected)

    def test_mode_12h_is_terminal(self):
        # Standard VGA registers cannot restore the firmware's linear mode,
        # so 4F02 must not claim it did.
        def call(ax, vga, **args):
            self.assertEqual(self.invoke(ax, base=0x9d000, vga=vga, **args), [])
        call(0x4f03, AVAILABLE, expected=0x4f, mode=0x40f1)
        call(0x4f03, PLANAR, expected=0x4f, mode=0x12)
        for bx in (0x40f1, 0xc0f1):
            call(0x4f02, AVAILABLE, bx=bx, expected=0x4f)
            call(0x4f02, PLANAR, bx=bx, expected=0x014f)
        # The tables stay readable for a caller that only inspects them.
        self.invoke(0x4f01, cx=0x40f1, vga=PLANAR, expected=0x4f, copy=b'M' * 256)

    def test_other_legacy_modes(self):
        # Text mode is acknowledged without programming. Unknown modes
        # return unchanged. Neither touches a port or the VGA state.
        for vga in (OFF, AVAILABLE, PLANAR):
            for ax, result in ((0x03, 0x30), (0x13, 0x13), (0x92, 0x92)):
                with self.subTest(vga=vga, ax=hex(ax)):
                    self.assertEqual(self.invoke(ax, expected=result, base=0x9d000, vga=vga), [])
        self.assertEqual(self.invoke(0x12, expected=0x20, vga=OFF), [])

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

    def test_set_mode_flags(self):
        # Bit 15 keeps display memory. The handler never clears it either way.
        for bx in (0x40f1, 0xc0f1):
            with self.subTest(bx=hex(bx)):
                self.invoke(0x4f02, bx=bx, expected=0x004f)
        # No windowed model, no caller CRTC timings, reserved bits, other modes.
        for bx in (0x00f1, 0x80f1, 0x48f1, 0xc8f1, 0x42f1, 0x44f1, 0x50f1, 0x60f1,
                   0x40f0, 0x41f1, 0x4112):
            with self.subTest(bx=hex(bx)):
                self.invoke(0x4f02, bx=bx, expected=0x014f)
        self.invoke(0x4f03, expected=0x004f, mode=0x40f1)

    def test_buffer_must_fit_segment(self):
        for ax, data in ((0x4f00, b'I'), (0x4f01, b'M')):
            with self.subTest(ax=hex(ax)):
                self.invoke(ax, cx=0xf1, di=0xff00, expected=0x004f, copy=data * 256)
                for es, di in ((0x3000, 0xff01), (0x3000, 0xffff), (0xffff, 0)):
                    self.invoke(ax, cx=0xf1, es=es, di=di, expected=0x014f)

    def test_withdrawn_mode(self):
        for ax in (0x4f00, 0x4f01, 0x4f02, 0x4f03, 0x4f15):
            self.invoke(ax, bx=0x40f1, cx=0xf1, valid=False, expected=0x014f)
        # Losing the linear mode does not remove the legacy path.
        writes = self.invoke(0x12, expected=0x20, base=0x9d000, vga=AVAILABLE, after=PLANAR, valid=False)
        self.assertEqual([w for w in writes if w != 'read 3da'], MODE_12H)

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
