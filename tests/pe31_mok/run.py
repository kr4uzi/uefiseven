#!/usr/bin/env python3
"""Run the Windows PowerShell 2.0 MOK installer on locally installed x64 WinPE 3.1."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import struct
import subprocess

import hivex

from enroll import enroll, serial
from install import BCD, ESP, HERE, guest_file, install, qemu, run
import runtime


def variables(phase):
    output = Path(f"{phase}.json")
    run("virt-fw-vars", "-i", "vars.fd", "--output-json", output)
    return {v["name"]: bytes.fromhex(v["data"]) for v in json.loads(output.read_text())["variables"]}


def stage(signed, shim, payload):
    cert = (signed / "UefiSeven.cer").read_bytes()
    initial = variables("before")
    if cert in initial["db"] or any(k.startswith("Mok") for k in initial):
        raise ValueError("Use a separate, unenrolled signer and a fresh OVMF variable store")
    run("openssl", "x509", "-inform", "DER", "-in", signed / "UefiSeven.cer", "-out", "signer.pem")
    run("sbverify", "--cert", "signer.pem", signed / "UefiSeven.signed.efi")
    password = secrets.token_hex(8)
    guest_file("test.ps1", "test.ps1", PASSWORD=password)
    guest_file("go.cmd", "go.cmd")
    tools = HERE.parents[1] / "SecureBoot"
    run("mmd", "-i", ESP, "::/PS2Test")
    run("mcopy", "-s", "-i", ESP, payload / "Windows", payload / "ps2.reg", "go.cmd", "test.ps1",
        tools / "Request-UefiSevenMok.ps1", tools / "Common.ps1", tools / "Mok.ps1", tools / "Firmware.cs",
        "UefiSeven.ini", signed / "UefiSeven.cer", signed / "UefiSeven.signed.efi",
        shim / "mmx64.efi.signed", shim / "shimx64.efi.signed", "::/PS2Test/")
    print("Testing live firmware registration on NTFS (live.serial)", flush=True)
    enroll(cert, password)
    return initial


def check(condition, message):
    if not condition:
        raise RuntimeError("Failed check: " + message)
    print("PASS", message, flush=True)


def loader_settings(path):
    hive = hivex.Hivex(path)
    objects = hive.node_get_child(hive.root(), "Objects")
    # Windows Boot Manager and the NTFS loader created by setup.cmd.
    result = {}
    for guid in ("{9dea862c-5cdd-4e70-acc1-f32b344d4795}", "{5298d55b-d60b-4462-b361-85ce52d8bb9d}"):
        obj = hive.node_get_child(objects, guid)
        elements = hive.node_get_child(obj, "Elements")
        for element in hive.node_children(elements):
            kind, value = hive.value_value(hive.node_get_value(element, "Element"))
            # Windows can rewrite the REG_SZ loader path with an extra trailing NUL.
            if kind == 1:
                value = value.decode("utf-16le").rstrip("\0")
            result[guid, hive.node_name(element)] = kind, value
    return result


def verify_disk(signed, shim):
    run("mcopy", "-i", ESP, BCD, "bcd-after")
    original, final = loader_settings("bcd-before"), loader_settings("bcd-after")
    check(all(final.get(k) == v for k, v in original.items()), "Original BCD loader settings preserved")
    run("mcopy", "-i", ESP, "::/EFI/Microsoft/Boot/bootmgfw.efi", "original.efi")
    check(Path("original.efi").read_bytes() == Path("manager.efi").read_bytes(), "Boot manager unchanged")
    folder = "::/EFI/UefiSeven"
    listing = subprocess.check_output(["mdir", "-b", "-i", ESP, folder]).lower()
    check(b"grubx64.efi" not in listing, "No default GRUB loader beside shim")
    expected = {"UefiSeven.efi": (signed / "UefiSeven.signed.efi").read_bytes(),
                "UefiSeven.cer": (signed / "UefiSeven.cer").read_bytes(),
                "options.csv": "UefiSeven.efi,".encode("utf-16le"),
                "shimx64.efi": (shim / "shimx64.efi.signed").read_bytes(),
                "mmx64.efi": (shim / "mmx64.efi.signed").read_bytes()}
    Path("staged").mkdir()
    for name, data in expected.items():
        dst = Path("staged") / name
        run("mcopy", "-i", ESP, f"{folder}/{name}", dst)
        check(dst.read_bytes() == data, f"Exact staged {name}")
    run("mcopy", "-i", ESP, folder + "/UefiSeven.log", "shim.log")
    log = Path("shim.log").read_text()
    check(r"Launch: Loaded '\EFI\Microsoft\Boot\bootmgfw.efi'" in log
          and "Launch: Found the Windows boot manager GUID" in log, "UefiSeven launched Windows via shim")


def verify_boot(phase, initial, cert, previous=None):
    text = serial(phase)
    final = variables(phase)
    cold = phase == "cold"
    boots = 1 if cold else 2
    samples = re.findall(r"BootCurrent=([0-9A-F]{4}) BootOrder=([0-9A-F,]+)", text)
    check(len(samples) == (1 if cold else 3) and text.count("UEFISEVEN_LOCAL_WPEINIT_0") == boots
          and text.count(r"BOOT_VOLUME X: \Device\HarddiskVolume") == len(samples)
          and text.count("SecureBoot=1 SetupMode=0") == len(samples), f"{phase} local WinPE under Secure Boot")
    order = [f"{n:04X}" for n, in struct.iter_unpack("<H", final["BootOrder"])]
    first = order[0]
    option = final["Boot" + first]
    check(option[0] & 1 and "\\EFI\\UefiSeven\\shimx64.efi\0".encode("utf-16le") in option
          and samples[-1] == (first, ",".join(order)), "BootCurrent and persisted first entry point to shim")
    check("BootNext" not in initial and "BootNext" not in final
          and text.count(f'BdsDxe: starting Boot{first} "UefiSeven (shim)"') == boots,
          "OVMF selected shim without a one-time boot override")
    check(all(final[k] == initial[k] for k in ("PK", "KEK", "db", "dbx"))
          and final["MokList"][44:] == cert and not any(k in final for k in ("MokNew", "MokAuth", "MokSBState")),
          "Exact MOK enrolled, request consumed and firmware trust databases unchanged")
    check("PS2_CHECKONLY_AFTER_OK" in text and "UEFISEVEN_PS2_BCD_OK Verify" in text
          and "UEFISEVEN_LOCAL_DONE" in text, "Installer and live BCDEdit checks passed after startup")
    if cold:
        check(previous["BootOrder"] == final["BootOrder"] and previous["Boot" + first] == option
              and "perform MOK management" not in text and "UEFISEVEN_GUEST_REBOOT" not in text,
              "Cold start used the same entry without another enrollment")
    else:
        old = samples[0][1].split(",")
        check(first not in old and order[1:] == old and samples[1][1] == ",".join(order)
              and "PS2_REQUEST_PENDING_OK" in text and "UEFISEVEN_PS2_BCD_OK Register" in text,
              f"New Boot{first} first with all previous entries retained in order")
    return final


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path, help="fresh disk created by tests/create_pe31.py")
    parser.add_argument("bootstrap", type=Path, help="public DER certificate used for that disk")
    parser.add_argument("signed", type=Path, help="directory with a separately signed EFI and public certificate")
    parser.add_argument("dvd", type=Path, help="mounted English x64 WES7 SP1 IBW DVD")
    parser.add_argument("work", type=Path, help="new scratch directory outside the repository")
    parser.add_argument("--shim", type=Path, default=Path("shim"), help="output from SecureBoot/get-shim.sh")
    args = parser.parse_args()
    image, bootstrap, signed, dvd, shim = (p.resolve(strict=True) for p in
                                           (args.image, args.bootstrap, args.signed, args.dvd, args.shim))
    if not image.is_file() or not dvd.is_dir():
        parser.error("supply a create_pe31.py image file and a mounted DVD directory")
    for path in (bootstrap, signed / "UefiSeven.cer", signed / "UefiSeven.signed.efi",
                 shim / "shimx64.efi.signed", shim / "mmx64.efi.signed"):
        if not path.is_file():
            parser.error(f"missing input: {path}")
    if bootstrap.read_bytes() == (signed / "UefiSeven.cer").read_bytes():
        parser.error("use different certificates for the bootstrap and MOK")
    if args.work.exists():
        parser.error("supply a new scratch directory")
    os.umask(0o077)
    args.work.mkdir()
    os.chdir(args.work)
    payload = Path("payload")
    payload.mkdir()
    runtime.build(dvd, payload)
    install(image, bootstrap)
    before = stage(signed, shim, payload)
    cert = (signed / "UefiSeven.cer").read_bytes()
    live = verify_boot("live", before, cert)
    verify_disk(signed, shim)
    print("Cold starting the same disk and firmware in a new QEMU process (cold.serial)", flush=True)
    run(*qemu("cold"), timeout=1200)
    verify_boot("cold", before, cert, live)


if __name__ == "__main__":
    main()
