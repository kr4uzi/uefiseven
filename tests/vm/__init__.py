"""Virtual machines for the tests, see README.md in this folder."""
import os
from pathlib import Path
import shutil
import sys

from .base import CHOOSE_FIRMWARE
# monitor_words is for its own test in 100_unit/test_int10h.py.
from .qemu import Qemu, monitor_words  # noqa: F401

BACKENDS = {"qemu": Qemu}
SKIPPED = 77  # exit status of a skipped test, as in Automake and Meson


def add_arguments(parser):
    parser.add_argument("--hypervisor", default=os.environ.get("HYPERVISOR", "qemu"),
                        help="one of: " + ", ".join(BACKENDS) + " (default: $HYPERVISOR, else qemu)")
    parser.add_argument("--code", type=Path, help="firmware image, not written to")
    parser.add_argument("--vars", type=Path, help="firmware variables to copy")


def select(args, needs=()):
    """The backend that the arguments name. If it lacks a capability that the
    test needs, the test ends here as skipped."""
    if args.hypervisor not in BACKENDS:
        sys.exit(f"unknown hypervisor: {args.hypervisor}")
    backend = BACKENDS[args.hypervisor]
    if not shutil.which(backend.program):
        sys.exit(f"missing tool: {backend.program}")
    needs = set(needs)
    if args.code or args.vars:
        needs.add(CHOOSE_FIRMWARE)
    missing = needs - backend.capabilities()
    if missing:
        print(f"SKIPPED: {args.hypervisor} cannot {' or '.join(sorted(missing))}")
        sys.exit(SKIPPED)
    return backend
