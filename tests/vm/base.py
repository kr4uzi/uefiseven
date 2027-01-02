"""What a test can ask of a virtual machine, whatever hypervisor runs it."""
from abc import ABC, abstractmethod
from dataclasses import dataclass
from pathlib import Path
import time
from typing import Optional

# Capabilities: what not every hypervisor can do. A test passes those that it
# needs to vm.select(), which skips the test if one is missing.
CHOOSE_FIRMWARE = "choose the firmware image"
CHOOSE_CHIPSET = "choose the chipset"
CHOOSE_DISPLAY = "choose the display device"
HIGH_FRAMEBUFFER = "place the framebuffer above 4 GiB"
SECURE_BOOT = "boot with Secure Boot variable stores"
READ_MEMORY = "read guest physical memory"

# Machine.display: the only display device of the machine.
VGA = "VGA"              # has VGA registers, framebuffer below 4 GiB
OTHER_VGA = "other VGA"  # the same, but no firmware has an INT 10h handler for this card: CHOOSE_DISPLAY
NO_VGA = "no VGA"        # no VGA registers and no option ROM: CHOOSE_DISPLAY
HIGH_VGA = "high VGA"    # as VGA, but above 4 GiB: HIGH_FRAMEBUFFER

# Machine.chipset, by the names of the original hardware: CHOOSE_CHIPSET
CHIPSETS = ("q35", "i440fx")


@dataclass
class Machine:
    """An x64 UEFI machine with two processors, two serial ports, no network."""
    disk: Path  # raw image. The guest writes to it, so pass a copy.
    memory_mb: int = 1536
    display: str = VGA
    chipset: Optional[str] = None  # None: the backend's default
    # Firmware. None: the backend's default, and with fresh variables. The
    # guest writes to the variables too. Pass the same file again to start a
    # second machine with what the first one stored.
    code: Optional[Path] = None
    vars: Optional[Path] = None
    secure_boot: bool = False  # protect vars, which must hold the keys: SECURE_BOOT


class VirtualMachine(ABC):
    """A machine that runs inside a with block, and never longer.

    work is an existing folder for files of the backend. The test removes it.
    """
    program = None  # the command that must be on PATH

    def __init__(self, machine, work):
        self.machine = machine
        self.work = work

    def __enter__(self):
        try:
            self.start()
        except BaseException:
            self.stop()
            raise
        return self

    def __exit__(self, *error):
        self.stop()

    @classmethod
    @abstractmethod
    def capabilities(cls):
        """The set of capabilities that this hypervisor has here."""

    @abstractmethod
    def start(self):
        """Turn the machine on. Raise an error if it is not as requested."""

    @abstractmethod
    def stop(self):
        """Turn it off without asking the guest, if it was started at all.

        Afterwards disk and vars hold everything that the guest wrote."""

    @abstractmethod
    def running(self):
        """False once the machine is off. A reset also turns it off. Raise an
        error if the hypervisor failed."""

    @abstractmethod
    def serial(self):
        """All bytes that COM1 has sent so far, also after stop()."""

    @abstractmethod
    def screenshot(self, path):
        """Write the screen to a PPM file, in the resolution of the guest."""

    @abstractmethod
    def press(self, *keys):
        """Press keys together: letters, digits, "space", "enter", "ctrl"."""

    def type_text(self, text):
        for character in text:
            self.press({" ": "space", "\n": "enter"}.get(character, character))

    def wait_serial(self, done, timeout):
        """Wait until done(serial()) is true. False if that does not happen
        within timeout seconds or before the machine is off."""
        end = time.monotonic() + timeout
        while True:
            last = not self.running() or time.monotonic() >= end
            if done(self.serial()):
                return True
            if last:
                return False
            time.sleep(1)

    # Only with READ_MEMORY.
    def read_words(self, address, count):
        """count little-endian 16-bit values at a physical address."""
        raise NotImplementedError

    def save_memory(self, path, address, size):
        """Write a range of physical memory to a file."""
        raise NotImplementedError

    # Only with HIGH_FRAMEBUFFER.
    def framebuffer_address(self):
        """The address that the firmware has given to the VGA framebuffer."""
        raise NotImplementedError
