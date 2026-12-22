import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def shader(name, variable, digest):
    root = Path(__file__).resolve().parents[1]
    source = root / f"DirectX11/{name}.hlsl"
    bundled = root / f"DirectX11/vk/{name}.spv"
    compiler = Path(os.environ.get("VULKAN_SDK", "")) / "Bin/dxc.exe"
    if compiler.is_file():
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "dhash.spv"
            subprocess.run([compiler, "-spirv", "-fspv-target-env=vulkan1.1",
                            "-fvk-s-shift", "1", "0", "-fvk-u-shift", "2", "0",
                            "-T", "cs_6_0", "-E", "main", "-D", "DHASH_VULKAN",
                            "-Fo", binary, source], check=True)
            data = binary.read_bytes()
    else:
        if hashlib.sha256(source.read_text(encoding="utf-8").encode()).hexdigest() != digest:
            raise SystemExit(f"Install Vulkan SDK to compile the changed {name}.hlsl")
        data = bundled.read_bytes()
    words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", data)]
    rows = (", ".join(words[i:i + 8]) for i in range(0, len(words), 8))
    return f"static constexpr uint32_t {variable}[] = {{\n" + ",\n".join(rows) + "\n};\n"


def main(output):
    legacy = shader("DHash64", "dhash_spirv", "2c1ad39bd490bbb877d50156d297ee9be9e70878d9b076cc7b74bd282de129ea")
    fingerprint = shader("Fingerprint", "fingerprint_spirv", "9d7ec579391ad4b8785e8620f889eaaced5a7c9efb4ce1e3b6013a66803bb19c")
    output.write_text(legacy + fingerprint, encoding="ascii")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
