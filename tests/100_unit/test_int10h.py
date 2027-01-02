"""Run with Python 3, NASM and the unicorn package. No firmware image needed."""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_INSN, UC_MODE_16, UC_PROT_EXEC, UC_PROT_READ
from unicorn import x86_const as x86

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from handler_image import ENTRY, IMAGE_RECORD, RECORD_POINTER, RECORD_SUM  # noqa: E402
from vm import monitor_words  # noqa: E402

SOURCE = Path(__file__).resolve().parents[2] / 'UefiSevenPkg/Platform/UefiSeven'
ROM = 0xc0000
RETURN = 0x51234
STACK = 0x8000
EDID_SIZE = 128
# The current video mode of the BIOS data area, 0040:0049. The EFI
# application stores NO_MODE there and the handler 12h.
BDA_VIDEO_MODE = 0x449
NO_MODE = 0xff
# The EFI application describes the display in 16 bytes, VBE_RECORD in
# UefiSeven.h. The far pointer in the image names the bytes at IMAGE_RECORD
# or, for a handler in the video ROM area, 0040:00F0.
BDA_RECORD = 0x4f0
MODE_LIST = 0x40    # where these tests keep the mode number in the image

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


def record(mode=True, bgr=False, vga=False, width=1920, height=1080, scan_line=7696,
           framebuffer=0xe1234000, memory=0x7f):
    data = struct.pack('<HHHIHB2x', width, height, scan_line, framebuffer, memory,
                       mode | bgr << 1 | vga << 2)
    return data + bytes([(RECORD_SUM - sum(data)) & 255])


# Offers a mode and the VGA registers, with no value in common with the default.
DECOY = record(bgr=True, vga=True, width=640, height=480, scan_line=2560,
               framebuffer=0xc0000000, memory=0x13)


def info_block(base, mode=True, memory=0x7f):
    """The controller block as installed, or as answered with a mode."""
    data = bytearray(b'I' * 256)
    data[MODE_LIST:MODE_LIST + 4] = struct.pack('<HH', 0xf1, 0xffff)
    # The installed list pointer names the terminator and no video memory.
    data[0x0e:0x14] = struct.pack('<HHH', MODE_LIST + (0 if mode else 2), base >> 4, memory if mode else 0)
    return bytes(data)


def mode_block(bgr=False, width=1920, height=1080, scan_line=7696, framebuffer=0xe1234000):
    """The mode block as answered. The installed one is all 'M'."""
    data = bytearray(b'M' * 256)
    data[0x10:0x16] = struct.pack('<HHH', scan_line, width, height)
    data[0x28:0x2c] = struct.pack('<I', framebuffer)
    data[0x32:0x34] = struct.pack('<H', scan_line)
    for red, blue in ((0x20, 0x24), (0x37, 0x3b)):
        data[red], data[blue] = (16, 0) if bgr else (0, 16)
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
        # The EFI application finds the EDID from the end.
        for image in (self.image, assemble('-DDEBUG')):
            self.assertEqual(image[-EDID_SIZE:], bytes(EDID_SIZE))
            # Record and pointer are empty until the application fills them.
            self.assertEqual(image[IMAGE_RECORD:ENTRY], bytes(20))
        header = (SOURCE / 'UefiSeven.h').read_text()
        for name, offset in (('RECORD', IMAGE_RECORD), ('RECORD_POINTER', RECORD_POINTER), ('ENTRY', ENTRY)):
            self.assertRegex(header, rf'#define VBE_{name}_OFFSET +{offset:#x}\b')
        # Nothing of the 386 or later.
        self.assertNotRegex(self.header, r'\b(e[a-ds][xi]|e[sb]p|movzx|movsx|[fg]s)\b')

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
               vga=False, bgr=False, state=None, bios_mode=NO_MODE, after=None, uart=None):
        """Call the handler at base, which also decides where the record
        is. valid, vga and bgr make the record, unless state gives its 16
        bytes. after is the expected video mode in the
        BIOS data area and defaults to the unchanged bios_mode. uart
        collects what a debug handler prints."""
        cpu = Uc(UC_ARCH_X86, UC_MODE_16)
        cpu.mem_map(0, 1 << 20)
        cpu.mem_write(0, b'\xa5' * 0x500)
        cpu.mem_write(BDA_VIDEO_MODE, bytes([bios_mode]))
        if state is None:
            state = record(valid, bgr, vga)
        self.assertEqual(len(state), 16)
        # Ports may only be touched if an intact record says that the card's
        # VGA registers can be reached.
        vga = sum(state) & 255 == RECORD_SUM and state[12] & 4 != 0
        image = assemble('-DDEBUG') if debug else self.image
        cpu.mem_write(base, image)
        # The image is the same whatever the display. Both blocks are
        # templates that the handler completes in the caller's buffer.
        cpu.mem_write(base, info_block(base, mode=False) + b'M' * 256)
        # The other place holds an intact record of a different display,
        # which the handler must not believe.
        if base == ROM:
            pointer, used, unused = (0xf0, 0x40), BDA_RECORD, base + IMAGE_RECORD
        else:
            pointer, used, unused = (IMAGE_RECORD, base >> 4), base + IMAGE_RECORD, BDA_RECORD
        cpu.mem_write(base + RECORD_POINTER, struct.pack('<HH', *pointer))
        cpu.mem_write(used, state)
        cpu.mem_write(unused, DECOY)
        if edid is not None:
            cpu.mem_write(base + len(image) - EDID_SIZE, edid)
        # The handler never writes to itself, as in the locked video ROM area.
        installed = cpu.mem_read(base, len(image))
        cpu.mem_protect(base, 0x1000, UC_PROT_READ | UC_PROT_EXEC)
        writes = []
        line_control = [0]

        def read_uart(cpu, port, size, data):
            self.assertEqual((port, size), (0x3fd, 1))
            return 0x20     # transmit holding register empty

        def write_uart(cpu, port, size, value, data):
            self.assertEqual(size, 1)
            if port == 0x3fb:
                line_control[0] = value
            elif port == 0x3f8 and not line_control[0] & 0x80:
                uart.append(value)

        def read_port(cpu, port, size, data):
            # The only read resets the attribute controller's flip-flop,
            # immediately before its first index write.
            self.assertEqual((port, size), (0x3da, 1))
            self.assertTrue(vga)
            self.assertNotIn(0x3c0, [port for port, _, _ in writes])
            writes.append('read 3da')
            return 0

        def write_port(cpu, port, size, value, data):
            writes.append((port, size, value))

        if not debug:
            cpu.hook_add(UC_HOOK_INSN, read_port, None, 1, 0, x86.UC_X86_INS_IN)
            cpu.hook_add(UC_HOOK_INSN, write_port, None, 1, 0, x86.UC_X86_INS_OUT)
        elif uart is not None:
            cpu.hook_add(UC_HOOK_INSN, read_uart, None, 1, 0, x86.UC_X86_INS_IN)
            cpu.hook_add(UC_HOOK_INSN, write_uart, None, 1, 0, x86.UC_X86_INS_OUT)
        buffer = (es << 4) + di
        start = max(buffer - 1, 0)
        # Cover the OemData half of a 512 byte 'VBE2' buffer, which stays unused.
        end = min(buffer + 513, 1 << 20)
        cpu.mem_write(start, b'?' * (end - start))
        # A copy that wrapped past offset FFFFh would land here.
        wrapped = cpu.mem_read(es << 4, 16)
        # Interrupt vectors and BIOS data, of which only the video mode may
        # change, wherever the record is.
        low = cpu.mem_read(0, 0x500)
        cpu.mem_write(STACK, struct.pack('<HHH', 0x1234, 0x5000, 0x602))
        regs = dict(AX=ax, BX=bx, CX=cx, DX=dx, DS=0x123, ES=es,
                    DI=di, SI=0x333, BP=0x444, SS=0, SP=STACK, CS=base >> 4, EFLAGS=0x402)
        for name, value in regs.items():
            cpu.reg_write(getattr(x86, 'UC_X86_REG_' + name), value)
        # Bound execution to turn a spin into a test failure. The debug version
        # must return even with a UART that never becomes ready.
        cpu.emu_start(base + ENTRY, RETURN, count=1500000 if debug else 2000)
        regs.update(CS=0x5000, IP=0x1234, SP=STACK + 6, EFLAGS=0x602, AX=expected)
        if mode is not None:
            regs['BX'] = mode
        for name, value in regs.items():
            self.assertEqual(cpu.reg_read(getattr(x86, 'UC_X86_REG_' + name)), value, name)
        expected_bytes = b'?' * (buffer - start) + copy + b'?' * (end - buffer - len(copy))
        self.assertEqual(cpu.mem_read(start, end - start), expected_bytes)
        if di >= 16:
            self.assertEqual(cpu.mem_read(es << 4, 16), wrapped)

        self.assertEqual(cpu.mem_read(base, len(image)), installed)
        low[BDA_VIDEO_MODE] = bios_mode if after is None else after
        self.assertEqual(cpu.mem_read(0, len(low)), low)
        if not vga:
            self.assertEqual(writes, [])
        return writes

    def test_mode_12h_ports(self):
        # Programmed on every request, with and without the linear mode.
        self.assertEqual(len(MODE_12H), 1 + 5 + 1 + 25 + 9 + 10 + 1)
        expected = MODE_12H[:-11] + ['read 3da'] + MODE_12H[-11:]
        for base in (ROM, 0x9d000):
            for valid in (False, True):
                for bios_mode in (NO_MODE, 0x03, 0x12):
                    with self.subTest(base=hex(base), valid=valid, bios_mode=bios_mode):
                        self.assertEqual(self.invoke(0x12, base=base, expected=0x20, vga=True, valid=valid,
                                                     bios_mode=bios_mode, after=0x12), expected)

    def test_windows_sequences(self):
        # The calls of WinPE 3.1, each with what the previous ones have left
        # in the BIOS data area. Only mode 12h touches the card.
        start = [(0x4f00, {}), (0x4f01, {}), (0x4f02, {}), (0x4f03, 0x40f1), (0x4f01, {}), (0x0003, {}),
                 (0x4f02, {}), (0x4f03, 0x40f1), (0x4f01, {})]
        stop = [(0x0012, {}), (0x4f03, 0x12), (0x0003, {}), (0x4f03, 0x12), (0x0012, {})]
        mode = NO_MODE
        for ax, reported in start + stop:
            switches = ax == 0x12
            answer = {0x4f00: dict(expected=0x4f, copy=info_block(0x9d000)),
                      0x4f01: dict(expected=0x4f, copy=mode_block(), cx=0x40f1),
                      0x4f02: dict(expected=0x4f, bx=0x40f1), 0x4f03: dict(expected=0x4f, mode=reported),
                      0x0003: dict(expected=0x30), 0x0012: dict(expected=0x20, after=0x12)}[ax]
            writes = self.invoke(ax, base=0x9d000, vga=True, bios_mode=mode, **answer)
            self.assertEqual([w for w in writes if w != 'read 3da'], MODE_12H if switches else [])
            mode = 0x12 if switches else mode
        # The linear mode cannot come back.
        self.assertEqual(self.invoke(0x4f02, bx=0x40f1, base=0x9d000, vga=True, bios_mode=mode, expected=0x014f), [])

    def test_mode_12h_is_terminal(self):
        # Standard VGA registers cannot restore the firmware's linear mode,
        # so 4F02 must not claim it did. The BIOS data area tells.
        def call(ax, bios_mode, **args):
            for base in (ROM, 0x9d000):
                self.assertEqual(self.invoke(ax, base=base, vga=True, bios_mode=bios_mode, **args), [])
        for bios_mode in (NO_MODE, 0x03, 0x13):
            call(0x4f03, bios_mode, expected=0x4f, mode=0x40f1)
        call(0x4f03, 0x12, expected=0x4f, mode=0x12)
        for bx in (0x40f1, 0xc0f1):
            call(0x4f02, NO_MODE, bx=bx, expected=0x4f)
            call(0x4f02, 0x12, bx=bx, expected=0x014f)
        # The tables stay readable for a caller that only inspects them.
        call(0x4f01, 0x12, cx=0x40f1, expected=0x4f, copy=mode_block())

    def test_mode_12h_without_vga(self):
        # No port access, and the BIOS data area is neither written nor
        # believed, whatever the firmware has left there.
        for bios_mode in (NO_MODE, 0x12):
            with self.subTest(bios_mode=bios_mode):
                self.invoke(0x12, expected=0x20, bios_mode=bios_mode)
                self.invoke(0x4f03, expected=0x4f, mode=0x40f1, bios_mode=bios_mode)
                self.invoke(0x4f02, bx=0x40f1, expected=0x4f, bios_mode=bios_mode)

    def test_other_legacy_modes(self):
        # Text mode is acknowledged without programming. Unknown modes
        # return unchanged. Neither touches a port or the BIOS data area.
        for vga in (False, True):
            for bios_mode in (NO_MODE, 0x12):
                for ax, result in ((0x03, 0x30), (0x13, 0x13), (0x92, 0x92)):
                    with self.subTest(vga=vga, bios_mode=bios_mode, ax=hex(ax)):
                        self.assertEqual(self.invoke(ax, expected=result, base=0x9d000, vga=vga,
                                                     bios_mode=bios_mode), [])

    def test_unsupported(self):
        for ax in (0x4f01, 0x4f02, 0x4f10, 0x4f15, 0x4fff):
            with self.subTest(ax=hex(ax)):
                self.invoke(ax, expected=0x014f)
        for ax in (0x0013, 0x0e41):
            self.invoke(ax, expected=ax)

    def test_existing_modes(self):
        self.invoke(0x4f00, expected=0x004f, copy=info_block(ROM))
        for mode in (0xf1, 0x40f1):
            self.invoke(0x4f01, cx=mode, expected=0x004f, copy=mode_block())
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
        for ax, data in ((0x4f00, info_block(ROM)), (0x4f01, mode_block())):
            with self.subTest(ax=hex(ax)):
                self.invoke(ax, cx=0xf1, di=0xff00, expected=0x004f, copy=data)
                for es, di in ((0x3000, 0xff01), (0x3000, 0xffff), (0xffff, 0)):
                    self.invoke(ax, cx=0xf1, es=es, di=di, expected=0x014f)

    def test_no_modes(self):
        # The controller answers, but its mode list is empty.
        self.invoke(0x4f00, valid=False, expected=0x004f, copy=info_block(ROM, mode=False))
        for mode in (0xf1, 0x40f1, 0x12, 0x101):
            with self.subTest(mode=hex(mode)):
                self.invoke(0x4f01, cx=mode, valid=False, expected=0x014f)
                self.invoke(0x4f02, bx=mode, valid=False, expected=0x014f)
        # The firmware's mode has no VBE number. BX is left alone.
        self.invoke(0x4f03, valid=False, expected=0x014f)
        # The monitor's EDID does not depend on the mode list.
        block = edid_block()
        self.invoke(0x4f15, bx=0, cx=0, edid=block, valid=False, expected=0x004f, mode=0x0102)
        self.invoke(0x4f15, bx=1, cx=0, dx=0, edid=block, valid=False, expected=0x004f, copy=block)
        self.invoke(0x4f15, bx=1, cx=0, dx=0, valid=False, expected=0x014f)
        # Legacy mode 12h is acknowledged without touching a port.
        self.assertEqual(self.invoke(0x12, valid=False, expected=0x20, base=0x9d000), [])

    def test_no_modes_with_mode_12h(self):
        # With VGA registers, mode 12h is the only difference.
        self.invoke(0x4f00, valid=False, vga=True, base=0x9d000, expected=0x004f,
                    copy=info_block(0x9d000, mode=False))
        writes = self.invoke(0x12, expected=0x20, base=0x9d000, vga=True, after=0x12, valid=False)
        self.assertEqual([w for w in writes if w != 'read 3da'], MODE_12H)
        self.invoke(0x4f03, valid=False, vga=True, base=0x9d000, expected=0x014f)
        self.invoke(0x4f03, valid=False, vga=True, bios_mode=0x12, base=0x9d000, expected=0x004f, mode=0x12)
        for ax in (0x4f01, 0x4f02):
            self.invoke(ax, bx=0x40f1, cx=0xf1, valid=False, vga=True, bios_mode=0x12, base=0x9d000,
                        expected=0x014f)

    def test_relocated_handler(self):
        self.invoke(0x4f00, base=0x9d000, expected=0x004f, copy=info_block(0x9d000))
        self.invoke(0x4f01, cx=0x40f1, base=0x9d000, expected=0x004f, copy=mode_block())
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

    def test_record_fields(self):
        # Every field of the record reaches its place in the answers, and
        # the rest of both blocks comes from the image as installed.
        display = dict(width=0x1122, height=0x3344, scan_line=0x5566, framebuffer=0x778899aa)
        for base in (ROM, 0x9d000):
            for bgr in (False, True):
                with self.subTest(base=hex(base), bgr=bgr):
                    state = record(bgr=bgr, memory=0xbbcc, **display)
                    self.invoke(0x4f00, base=base, state=state, expected=0x004f,
                                copy=info_block(base, memory=0xbbcc))
                    self.invoke(0x4f01, cx=0x40f1, base=base, state=state, expected=0x004f,
                                copy=mode_block(bgr, **display))
        self.assertEqual(record(bgr=True, vga=True, memory=0xbbcc, **display).hex(),
                         '221144336655aa998877ccbb07000025')
        # The same bytes are built from a display in test_vbe.c.
        display['scan_line'] = 0x5564
        self.assertEqual(record(bgr=True, vga=True, memory=0xbbcc, **display).hex(),
                         '221144336455aa998877ccbb07000027')
        self.assertEqual(record(bgr=True, memory=0xbbcc, **display).hex(),
                         '221144336455aa998877ccbb0300002b')

    def test_record_flags_decide(self):
        # A record that keeps its geometry but not the flag offers no mode.
        for base in (ROM, 0x9d000):
            with self.subTest(base=hex(base)):
                state = record(mode=False)
                self.assertNotEqual(state[:12], bytes(12))
                self.invoke(0x4f00, base=base, state=state, expected=0x004f, copy=info_block(base, mode=False))
                self.invoke(0x4f01, cx=0x40f1, base=base, state=state, expected=0x014f)
                self.invoke(0x4f02, bx=0x40f1, base=base, state=state, expected=0x014f)
                self.invoke(0x4f03, base=base, state=state, expected=0x014f)
                # Each flag decides alone.
                state = record(vga=True)
                self.invoke(0x4f01, cx=0x40f1, base=base, state=state, expected=0x004f, copy=mode_block())
                writes = self.invoke(0x12, base=base, state=state, expected=0x20, after=0x12)
                self.assertEqual([w for w in writes if w != 'read 3da'], MODE_12H)

    def test_damaged_record(self):
        # A record that does not add up offers neither the mode nor the
        # registers, whatever its flags say. Sixteen equal bytes never add up.
        intact = record(vga=True)
        wrong_check = intact[:15] + bytes([intact[15] ^ 0x10])
        wrong_field = bytes([intact[0] ^ 1]) + intact[1:]
        for state in (wrong_check, wrong_field, bytes(16), b'\xa5' * 16, b'\xff' * 16):
            for base in (ROM, 0x9d000):
                with self.subTest(state=state.hex(), base=hex(base)):
                    self.invoke(0x4f00, base=base, state=state, expected=0x004f,
                                copy=info_block(base, mode=False))
                    self.invoke(0x4f01, cx=0x40f1, base=base, state=state, expected=0x014f)
                    self.invoke(0x4f02, bx=0x40f1, base=base, state=state, expected=0x014f)
                    self.invoke(0x4f03, base=base, state=state, expected=0x014f)
                    # No port is touched, and 12h in the data area is not believed.
                    self.assertEqual(self.invoke(0x12, base=base, state=state, expected=0x20), [])
                    self.invoke(0x4f03, base=base, state=state, bios_mode=0x12, expected=0x014f)
        for value in range(256):
            self.assertNotEqual(value * 16 & 255, RECORD_SUM)

    def test_debug_reports_damaged_record(self):
        for base in (ROM, 0x9d000):
            def log(state):
                uart = []
                self.invoke(0x4f03, base=base, state=state, debug=True, uart=uart,
                            expected=0x004f if state == record() else 0x014f,
                            mode=0x40f1 if state == record() else None)
                return bytes(uart).decode().splitlines()
            self.assertEqual(log(record()), ['InterruptHandlerEntry', 'GetMode', 'Success'])
            self.assertEqual(log(bytes(16)), ['InterruptHandlerEntry', 'DamagedRecord', 'GetMode', 'Unsupported'])
            # Withheld on purpose is not damage.
            self.assertEqual(log(record(mode=False)), ['InterruptHandlerEntry', 'GetMode', 'Unsupported'])


if __name__ == '__main__':
    unittest.main()
