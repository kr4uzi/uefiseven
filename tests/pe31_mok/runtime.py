"""Reconstruct the guest-only x64 PowerShell 2 runtime from a local English WES7 SP1 IBW DVD."""
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

HERE = Path(__file__).resolve().parent
PACKAGES = {
    "powershell": "eb0fc5d5c5caae0e31cf82c2c62c1d2aacb6b2529fce392bfab2a286029998b4",
    "netfx20": "9999d8b747ac85f7ee20736e76a5af3879efd535170f90c02f6adf099440723e",
    "netfx20client": "1171d975af5298236515e0ae7cfc988ec8ffd97856c134d08b7660d47fb9e471",
    "netfx35client": "ff18beb098abe40ac9a74a82dfcb1ec8ac1c45e2163649d6cbb0ab348f4ccc31",
    "lang": "5f6817ba027b9eb55c1823d36530cc049670ccfe326e83d9fccf562b082c9190",
}
# Digest of the sorted destination names and file digests, including shfolder.dll from the WIM.
RUNTIME_SHA256 = "7153892fe35a630e5274cbff5173e8b737f17ef76cd19bd7f0c92d3e11598cc3"


def registry(cabs, output):
    # Add only the CLR registration needed by the compiler used for Add-Type.
    def expand(value):
        value = value.replace("$(runtime.system32)", r"X:\Windows\System32")
        return value.replace("$(runtime.windows)", r"X:\Windows")

    def quote(value):
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'

    lines = [(HERE / "ps2.reg.in").read_text().strip()]
    for name in ("mscoree_dll", "mscorwks_dll", "shared_netfx_20_mscorwks"):
        manifest, = cabs.glob(f"netfx20*/amd64_netfx-{name}_*.manifest")
        for key in ET.parse(manifest).findall(".//{*}registryKey"):
            path = key.get("keyName", "")
            if not path.startswith("HKEY_CLASSES_ROOT\\") or "$(" in path:
                continue
            path = path.replace("HKEY_CLASSES_ROOT\\", "HKEY_LOCAL_MACHINE\\SOFTWARE\\Classes\\")
            lines.extend(("", f"[{path}]"))
            for item in key.findall("./{*}registryValue"):
                k = expand(item.get("name", ""))
                v = expand(item.get("value", ""))
                if "value" not in item.attrib or "$(" in k + v:
                    continue
                if item.get("valueType") == "REG_DWORD":
                    value = f"dword:{int(v, 0):08x}"
                elif item.get("valueType") == "REG_SZ":
                    value = quote(v)
                else:
                    continue
                lines.append((quote(k) if k else "@") + "=" + value)
    output.write_text("\n".join(lines) + "\n", encoding="utf-16", newline="\r\n")


def destinations():
    for line in (HERE / "runtime.txt").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            folder = Path(line[1:-1])
            continue
        for name in line.split():
            if str(folder).startswith("GAC_"):
                arch, version = folder.parts
                assembly = "mscorlib" if name.endswith(".nlp") else Path(name).stem
                if assembly == "System.EnterpriseServices.Wrapper":
                    assembly = "System.EnterpriseServices"
                yield Path("assembly") / arch / assembly / version / name
            else:
                yield folder / name


def build(dvd, output):
    packages = dvd / "DS/Packages"
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        cabs = Path(tmp)
        for name, expected in PACKAGES.items():
            if name == "lang":
                cab = packages / ("LanguagePack/amd64~microsoft-windows-embedded-languagepack-package"
                                  "~en-us~~~6.1.7601.17514~1.0/lp.cab")
            else:
                cab = packages / f"FeaturePack/amd64~winemb-{name}~~~~6.1.7601.17514~1.0/winemb-{name}.cab"
            if sha256(cab.read_bytes()).hexdigest() != expected:
                raise ValueError(f"Unexpected WES7 SP1 package: {cab}")
            subprocess.run(["cabextract", "-q", "-d", cabs / name, cab], check=True)

        # Prefer MSIL where the pinned packages also have a framework copy.
        files = {}
        for arch in ("amd64", "msil"):
            for src in sorted(cabs.glob(f"*/{arch}_*/*")):
                files[src.name.lower()] = src
        files["machine.config"] = files["machine.config.default"]
        files["csc.exe.config"] = files["vbc.exe.config"] = files["jsc.exe.config"]
        files["shfolder.dll"] = cabs / "shfolder.dll"
        files["shfolder.dll"].write_bytes(subprocess.check_output([
            "wimlib-imagex", "extract", dvd / "sources/install.wim", "1",
            "/Windows/System32/shfolder.dll", "--to-stdout"]))
        crt, = cabs.glob("netfx20client/amd64_microsoft.vc80.crt_*.manifest")
        # The CLR requests an older assembly identity. Keep the original SP1 DLLs.
        manifest = crt.read_bytes().replace(b' version="8.0.50727.4940"', b' version="8.0.50608.0"')
        root = output / "Windows"
        for dest in destinations():
            data = files[dest.name.lower()].read_bytes()
            folder = (root / dest).parent
            folder.mkdir(parents=True, exist_ok=True)
            (root / dest).write_bytes(data)
            if dest.name in ("powershell.exe", "mscorwks.dll") or (
                    dest.parts[0] == "assembly" and b'name="Microsoft.VC80.CRT"' in data):
                (folder / "Microsoft.VC80.CRT.manifest").write_bytes(manifest)
                for dll in ("msvcm80.dll", "msvcp80.dll", "msvcr80.dll"):
                    (folder / dll).write_bytes(files[dll].read_bytes())
        digest = sha256()
        for path in sorted((p for p in root.rglob("*") if p.is_file()), key=str):
            digest.update(path.relative_to(output).as_posix().encode() + b"\0" + sha256(path.read_bytes()).digest())
        if digest.hexdigest() != RUNTIME_SHA256:
            raise ValueError("Unexpected PowerShell runtime contents")
        registry(cabs, output / "ps2.reg")
