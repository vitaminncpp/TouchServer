"""Create a byte-reproducible source-only TouchDroid protocol archive."""
import hashlib
from pathlib import Path
import re
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "native" / "protocol"
FILES = (
    "CMakeLists.txt",
    "README.md",
    "dependencies.cmake",
    "include/touchdroid/codec.hpp",
    "include/touchdroid/protocol.hpp",
    "include/touchdroid/registry.inc",
    "src/codec.cpp",
    "tests/codec_tests.cpp",
    "touchdroid_v1.proto",
)


def main():
    manifest = (SOURCE / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(TouchDroidProtocol VERSION (\d+\.\d+\.\d+) ", manifest)
    if not version:
        raise ValueError("Missing CMake protocol version")
    name = f"touchdroid-wire-{version[1]}"
    output = ROOT / "artifacts" / "protocol"
    output.mkdir(parents=True, exist_ok=True)
    path = output / f"{name}.zip"
    with zipfile.ZipFile(path, "w") as archive:
        for filename in sorted((*FILES, "LICENSE")):
            source = (ROOT if filename == "LICENSE" else SOURCE) / filename
            data = source.read_bytes().replace(b"\r\n", b"\n")
            # Stored entries, fixed timestamp, POSIX modes and normalized newlines.
            entry = zipfile.ZipInfo(f"{name}/{filename}", (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            archive.writestr(entry, data)
    checksum = hashlib.sha256(path.read_bytes()).hexdigest()
    record = f"{checksum}  {path.name}\n"
    path.with_suffix(".zip.sha256").write_bytes(record.encode("ascii"))
    print(record, end="")


if __name__ == "__main__":
    main()
