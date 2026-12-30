"""Build the x64 PowerShell 2 fixture from verified Hyper-V Server WIM resources."""
from concurrent.futures import ThreadPoolExecutor
import ctypes as c
from ctypes.util import find_library
from hashlib import sha256
import json
from pathlib import Path
import struct

HERE = Path(__file__).resolve().parent
# Download Center 20196, Hyper-V Server 2008 R2 SP1, sources/install.wim.
URL = ("https://download.microsoft.com/download/4/5/c/"
       "45caac5a-fd6b-45b0-aa79-f8c612a69dee/Hyper-V_Server_R2_SP1_MultiLang.iso")
ISO_SIZE = 1644988416
CHUNK = 32768
RANGES_HASH = "6c57b618572247cbb471a3f1c9664f21bf3144ea7a949577ac465749f0893d8c"


def check(data, expected, name):
    if sha256(data).hexdigest() != expected:
        raise ValueError(f"{name}: SHA-256 mismatch")
    return data


def library():
    # Debian wimtools includes the versioned runtime even without the development symlink.
    lib = c.CDLL(find_library("wim") or "libwim.so.15")
    lib.wimlib_create_decompressor.argtypes = [c.c_int, c.c_size_t, c.POINTER(c.c_void_p)]
    lib.wimlib_decompress.argtypes = [c.c_void_p, c.c_size_t, c.c_void_p, c.c_size_t, c.c_void_p]
    lib.wimlib_free_decompressor.argtypes = [c.c_void_p]
    lib.wimlib_free_decompressor.restype = None
    return lib


def unpack(data, length, lib, handle):
    if len(data) == length:
        return data
    # Non-solid WIM. Offsets after the first chunk are relative to the end of the table.
    count = (length - 1) // CHUNK
    offsets = (0, *struct.unpack_from(f"<{count}I", data), len(data) - count * 4)
    data = data[count * 4:]
    result = bytearray()
    for first, last in zip(offsets, offsets[1:]):
        size = min(CHUNK, length - len(result))
        if not 0 <= first < last <= len(data) or last - first > size:
            raise ValueError("Invalid WIM chunk")
        part = data[first:last]
        if len(part) == size:
            result.extend(part)
        else:
            out = c.create_string_buffer(size)
            if lib.wimlib_decompress(part, len(part), out, size, handle):
                raise ValueError("LZX decompression failed")
            result.extend(out.raw)
    return bytes(result)


def extract(root, files, block, lib, handle):
    pos = 0
    for item in files:
        end = pos + item["size"]
        data = unpack(block[pos:end], item["unpacked"], lib, handle)
        pos = end
        if item["paths"][0].endswith("/Microsoft.VC80.CRT.manifest"):
            # Private assembly identity required by the CLR. DLLs remain unchanged.
            data = data.replace(b' version="8.0.50727.4940"', b' version="8.0.50608.0"')
        check(data, item["sha256"], item["paths"][0])
        for name in item["paths"]:
            target = root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("xb") as f:
                f.write(data)
    if pos != len(block):
        raise ValueError("Unexpected trailing WIM data")


def build(root, cache, fetch):
    manifest = (HERE / "ranges.json").read_text(encoding="ascii").encode()
    spans = json.loads(check(manifest, RANGES_HASH, "ranges.json"))
    cache.mkdir(parents=True, exist_ok=True)

    def download(span):
        offset = span["offset"]
        return fetch(cache, f"{offset}.bin", URL, span["size"], span["sha256"], offset, ISO_SIZE)

    print(f"PowerShell 2.0: {len(spans)} ranges, {sum(s['size'] for s in spans):,} bytes", flush=True)
    lib = library()
    handle = c.c_void_p()
    if lib.wimlib_create_decompressor(2, CHUNK, c.byref(handle)):  # WIMLIB_COMPRESSION_TYPE_LZX
        raise RuntimeError("Cannot initialize libwim")
    try:
        with ThreadPoolExecutor(max_workers=4) as pool:
            for span, path in zip(spans, pool.map(download, spans)):
                extract(root, span["files"], path.read_bytes(), lib, handle)
    finally:
        lib.wimlib_free_decompressor(handle)

    registry = (HERE / "ps2.reg.in").read_text(encoding="ascii")
    (root / "ps2.reg").write_text(registry, encoding="utf-16", newline="\r\n")
    script = (HERE / "ps2.cmd").read_text(encoding="ascii")
    (root / "ps2.cmd").write_text(script, encoding="ascii", newline="\r\n")
