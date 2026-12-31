"""Check the no-VGA fixture on a paused Q35 machine, without Windows media."""
import json
import subprocess
import unittest
from unittest.mock import patch

from smoke_gop import NO_VGA, check_no_vga, high_framebuffer, qmp


class DisplayTest(unittest.TestCase):
    def check_machine(self, video):
        cmd = ["qemu-system-x86_64", "-S", "-machine", "q35,accel=tcg", "-nic", "none",
               "-display", "none", "-qmp", "stdio", *video]
        with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as vm:
            try:
                self.assertIn("QMP", json.loads(vm.stdout.readline()))
                qmp(vm, "qmp_capabilities")
                check_no_vga(vm)
            finally:
                vm.kill()

    def test_bochs_only(self):
        self.check_machine(NO_VGA)

    def test_extra_vga(self):
        with self.assertRaisesRegex(RuntimeError, "Expected only"):
            self.check_machine([*NO_VGA, "-device", "VGA"])

    def test_high_address_validation(self):
        bar = {"bar": 0, "type": "memory", "mem_type_64": True,
               "address": 0x102000000, "size": 0x1000000}
        devices = [{"devices": [{"qdev_id": "display0", "regions": [bar]}]}]
        with patch("smoke_gop.qmp", return_value=devices):
            self.assertEqual(high_framebuffer(None, 1920 * 1080 * 4), 0x102000000)
            for invalid in ({"address": 0x80000000}, {"address": 0x100000000},
                            {"mem_type_64": False}, {"size": 4096}):
                with self.subTest(invalid=invalid):
                    previous = bar.copy()
                    bar.update(invalid)
                    with self.assertRaisesRegex(RuntimeError, "high 64-bit BAR"):
                        high_framebuffer(None, 1920 * 1080 * 4)
                    bar.update(previous)

    def test_standard_vga(self):
        with self.assertRaisesRegex(RuntimeError, "Expected only"):
            self.check_machine(["-vga", "std"])


if __name__ == "__main__":
    unittest.main()
