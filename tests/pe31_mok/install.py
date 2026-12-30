"""Prepare a disposable GPT disk and a private Secure Boot OVMF store."""
import hashlib
import os
from pathlib import Path
import secrets
import shutil
import struct
import subprocess

import hivex

HERE = Path(__file__).resolve().parent
OVMF = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF")).resolve()
ESP = "target.img@@1M"
BCD = "::/EFI/Microsoft/Boot/BCD"


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def qemu(phase):
    setup = phase == "setup"
    # Both UARTs must be present for the WinPE 3.1 serial fixture.
    args = ["qemu-system-x86_64", "-machine", "q35,accel=tcg,smm=on", "-cpu", "Nehalem",
            "-smp", "1", "-m", "1536" if setup else "768", "-nic", "none",
            "-global", "driver=cfi.pflash01,property=secure,value=on",
            "-display", "none", "-vga", "std", "-serial", f"file:{phase}.serial",
            "-serial", f"file:{phase}.com2",
            "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF}/OVMF_CODE_4M.secboot.fd",
            "-drive", "if=pflash,format=raw,file=vars.fd"]
    if setup:
        args += ["-drive", "if=ide,format=raw,file=install.img", "-no-reboot"]
    return args + ["-drive", "if=ide,format=raw,file=target.img"]


def guest_file(source, name, **values):
    text = (HERE / source).read_text(encoding="ascii")
    for key, value in values.items():
        text = text.replace(f"@{key}@", value)
    Path(name).write_text(text, encoding="ascii", newline="\r\n")


def install(image, certificate):
    print("Installing WinPE 3.1 on a fresh NTFS volume (setup.serial)", flush=True)
    disk = "install.img@@1M"
    shutil.copyfile(image, "install.img")
    run("openssl", "x509", "-inform", "DER", "-in", certificate, "-out", "bootstrap.pem")
    for src, dst in (("BOOTX64.EFI", "UefiSeven.efi"), ("UefiSeven.ini", "UefiSeven.ini"),
                     ("BOOTX64.ORIGINAL.EFI", "manager.efi")):
        run("mcopy", "-i", disk, "::/EFI/BOOT/" + src, dst)
    run("sbverify", "--cert", "bootstrap.pem", "UefiSeven.efi")
    if hashlib.sha256(Path("manager.efi").read_bytes()).hexdigest() != (
            "0b04ccd7d518d8bb81429f4468781bd53edd3a0d4a269a4759f6138004c5d626"):
        raise ValueError("Expected the KB5073695 boot manager from create_pe31.py")

    # DiskPart may only partition the new 3 GiB image bearing this run's nonce.
    token = secrets.token_hex(16)
    with open("target.img", "xb") as target:
        target.truncate(3 << 30)
        target.seek(512 << 10)
        target.write(token.encode("ascii"))
    guest_file("setup.cmd", "setup.cmd", TOKEN=token)
    guest_file("local.cmd", "local.cmd")
    for i in ("0", "1"):
        guest_file("partition.txt", f"part{i}.txt", DISK=i)
    run(os.environ.get("CC_WIN64", "x86_64-w64-mingw32-gcc"), "-Os", "-s", "-Wall", "-Werror",
        HERE / "pecheck.c", "-o", "pecheck.exe", "-lwimgapi", "-ladvapi32")
    run("mcopy", "-i", disk, "::/sources/boot.wim", ".")
    # Fail before starting QEMU if the caller passed the basic WinPE image.
    run("wimlib-imagex", "dir", "boot.wim", "1", "--path=/ps2.cmd", stdout=subprocess.DEVNULL)
    run("wimlib-imagex", "update", "boot.wim", "1",
        input=b"add setup.cmd /Windows/System32/startnet.cmd\n", stdout=subprocess.DEVNULL)
    run("mcopy", "-o", "-i", disk, "boot.wim", "::/sources/")
    Path("boot.wim").unlink()
    run("mmd", "-i", disk, "::/pe-local-test")
    run("mcopy", "-i", disk, "part0.txt", "part1.txt", "pecheck.exe", "local.cmd",
        "UefiSeven.efi", "UefiSeven.ini", "::/pe-local-test/")

    # Trust only the separate bootstrap signer alongside OVMF's Microsoft keys.
    run("virt-fw-vars", "-i", OVMF / "OVMF_VARS_4M.ms.fd", "-o", "vars.fd", "--secure-boot",
        "--add-db", "8fa591c4-dc67-4d6f-8fb3-39dddec3a259", "bootstrap.pem")
    run(*qemu("setup"), timeout=1200)
    serial = Path("setup.serial").read_bytes()
    if b"UEFISEVEN_INSTALLED" not in serial or b"SecureBoot=1 SetupMode=0" not in serial:
        raise RuntimeError("WinPE setup failed, see setup.serial")
    Path("install.img").unlink()

    mark_system_store()


def mark_system_store():
    # BCDEdit /createstore omits the system-store flag. Set it only on this
    # freshly created store. Windows discovers {fwbootmgr} from live firmware.
    run("mcopy", "-i", ESP, BCD, "bcd-new")
    hive = hivex.Hivex("bcd-new", write=True)
    desc = hive.node_get_child(hive.root(), "Description")
    if not desc or "System" in [hive.value_key(v) for v in hive.node_values(desc)]:
        raise ValueError("Unexpected initial BCD")
    name = hive.value_value(hive.node_get_value(desc, "KeyName"))[1]
    if name.decode("utf-16le").rstrip("\0") != "BCD00000000":
        raise ValueError("Unexpected BCD hive name")
    hive.node_set_value(desc, {"key": "System", "t": 4, "value": struct.pack("<I", 1)})
    hive.commit("bcd-before")
    run("mcopy", "-o", "-i", ESP, "bcd-before", BCD)
