import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def main(output):
    root = Path(__file__).resolve().parents[1]
    source = root / "DirectX11/DHash64.hlsl"
    bundled = root / "DirectX11/vk/DHash64.spv"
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
        digest = hashlib.sha256(source.read_text(encoding="utf-8").encode()).hexdigest()
        if digest != "2c1ad39bd490bbb877d50156d297ee9be9e70878d9b076cc7b74bd282de129ea":
            raise SystemExit("Install Vulkan SDK to compile the changed DHash64.hlsl")
        data = bundled.read_bytes()
    words = [f"0x{word:08x}" for (word,) in struct.iter_unpack("<I", data)]
    output.write_text("static constexpr uint32_t dhash_spirv[] = {\n" +
                      ",\n".join(", ".join(words[i:i + 8]) for i in range(0, len(words), 8)) +
                      "\n};\n", encoding="ascii")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
