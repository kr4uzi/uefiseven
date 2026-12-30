"""Drive only the disposable VM's MokManager keyboard, following the serial prompts."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import time

from install import qemu


def serial(phase):
    data = Path(f"{phase}.serial").read_bytes()
    return re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", data).decode(errors="replace").replace("\r", "")


def enroll(cert, password):
    # Start the VM and keep one private QMP connection across both guest resets.
    with subprocess.Popen(qemu("live") + ["-qmp", "stdio"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as vm:
        def send(command, **arguments):
            print(json.dumps({"execute": command, "arguments": arguments}), file=vm.stdin, flush=True)
            for line in vm.stdout:
                event = json.loads(line)
                if "error" in event:
                    raise RuntimeError(event["error"])
                if "return" in event:
                    if event["return"]:
                        raise RuntimeError(event["return"])
                    return
            raise RuntimeError("QEMU closed the monitor")

        def key(code):
            send("human-monitor-command", **{"command-line": f"sendkey {code} 80"})
            time.sleep(0.32)

        offset = 0

        def expect(pattern, timeout=20):
            nonlocal offset
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                text = serial("live")
                match = re.search(pattern, text[offset:], re.I)
                if match:
                    offset += match.end()
                    return match
                if vm.poll() is not None or "ERROR local test" in text:
                    break
                time.sleep(0.08)
            raise RuntimeError(f"Expected {pattern} in live.serial")

        try:
            if "QMP" not in json.loads(vm.stdout.readline()):
                raise RuntimeError("Expected QMP greeting")
            send("qmp_capabilities")
            expect("UEFISEVEN_GUEST_REBOOT", 1200)
            print("PowerShell requested enrollment and restarted the guest", flush=True)
            expect(r'BdsDxe: starting Boot[0-9a-f]{4} "UefiSeven \(shim\)"', 120)
            expect("Press any key to perform MOK management", 60)
            key("spc")
            expect("Enroll MOK")
            expect("Enroll hash from disk")
            key("down")
            key("ret")
            expect("View key 0")
            key("ret")
            # This shim displays SHA-1. Compare the full DER independently in the final store.
            shown = expect(r"\[Fingerprint\]((?:[\s│]*[a-f0-9]{2}){20})")
            if bytes.fromhex(shown[1].replace("│", " ")) != hashlib.sha1(cert, usedforsecurity=False).digest():
                raise ValueError("MokManager displayed an unexpected signer")
            print("Approving the matching certificate in MokManager", flush=True)
            key("ret")
            expect("View key 0")
            key("down")
            key("ret")
            expect(r"Enroll the key\(s\)\?")
            key("down")
            key("ret")
            expect("Password:")
            for char in password:
                key(char)
            key("ret")
            expect("Reboot")
            key("ret")
            expect(r'BdsDxe: starting Boot[0-9a-f]{4} "UefiSeven \(shim\)"', 120)
            print("OVMF selected shim again after enrollment", flush=True)
            expect("UEFISEVEN_LOCAL_DONE", 1200)
            if vm.wait(timeout=120):
                raise RuntimeError("QEMU failed")
        finally:
            if vm.poll() is None:
                vm.kill()
