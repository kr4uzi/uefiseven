"""Check the no-VGA fixture on a paused Q35 machine, without Windows media."""
import json
import subprocess
import unittest

from smoke_gop import NO_VGA, check_no_vga, qmp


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

    def test_standard_vga(self):
        with self.assertRaisesRegex(RuntimeError, "Expected only"):
            self.check_machine(["-vga", "std"])


if __name__ == "__main__":
    unittest.main()
