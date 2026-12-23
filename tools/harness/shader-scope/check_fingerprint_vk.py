"""Compare original, skipped and reloaded Vulkan pictures with a retained module."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from check import execute, fnv64


def main(features, corpus):
    harness = Path(__file__).resolve().parents[1]
    release = harness.parents[1] / "x64" / "Release"
    rows = subprocess.check_output([features, corpus, "--measure"], text=True).splitlines()
    token = next(row.split("\t")[2] for row in rows if row.startswith("day.spirv\t"))
    original = ""
    family = f"[FingerprintOverrideMap]\nmatch_mode = family\nmatch_fingerprint = {token}\nhandling = skip\n"
    strict = family.replace("family", "strict")
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        for name in ("d3d11.dll", "dxcompiler.dll", "dxil.dll", "d3dcompiler_47.dll", "SPIRV-Tools-shared.dll"):
            shutil.copyfile(release / name, root / name)
        vk = harness / "vk/bin"
        for name in ("harness.exe", "vs.spv"):
            shutil.copyfile(vk / name, root / name)
        subprocess.run(["dxc", "-spirv", "-fspv-entrypoint-name=main", "-DUPDATE", "-O3", "-T", "ps_6_0",
                        "-E", "mapPS", "-Fo", root / "ps.spv", Path(__file__).with_name("fingerprint.hlsl")], check=True)
        exact = f"[ShaderOverrideSkip]\nhash = {fnv64((root / 'ps.spv').read_bytes())}\nhandling = skip\n"
        regex = f"""[FingerprintRegexSkip]
shader_model = ps_5_0
match_mode = family
match_fingerprint = {token}
handling = skip
[FingerprintRegexSkip.SpirvPattern]
OpStore
"""
        for name, define in [("night", "NIGHT"), ("partial", "PARTIAL")]:
            subprocess.run(["dxc", "-spirv", "-fspv-entrypoint-name=main", f"-D{define}", "-O3", "-T", "ps_6_0",
                            "-E", "mapPS", "-Fo", root / f"{name}.spv", Path(__file__).with_name("fingerprint.hlsl")], check=True)
        fix = f"[FingerprintFixMap]\nmatch_mode = family\nmatch_fingerprint = {token}\nreplace_spirv = night.spv\n"
        results = []
        for before, after in [(original, original), (exact, exact), (strict, family), (family, strict),
                              (regex, regex), (regex, regex.replace("OpStore", "OpKill")), (regex, regex.replace("family", "strict")),
                              (fix, fix), (fix, original), (fix, fix.replace("night", "partial")), (original, original)]:
            if len(results) == 10:
                shutil.copyfile(root / "night.spv", root / "ps.spv")
            for path, rule in [("d3dx.ini", before), ("next.ini", after)]:
                ini = root / path
                subprocess.run([sys.executable, harness / "common/make_ini.py", ini, "Loader.target=harness.exe",
                                "Loader.require_admin=false", "System.check_foreground_window=0",
                                "Hunting.reload_config=NO_VK_F22" if path == "d3dx.ini" else "Hunting.reload_config=VK_F10",
                                "Rendering.vk_backend=native"], check=True)
                with ini.open("a") as output:
                    output.write("\n" + rule)
            result = execute(root / "harness.exe", ["--pool", "--frames", "16", "--min-seconds", "0.2", "--switch-ini"], root)
            results.append(next(line for line in result.splitlines() if line.startswith(b"picture checksum")))
        print(results)
        assert results[4:7] == [results[1], results[0], results[0]]
        assert results[10] not in results[:2] and results[7:10] == [results[10], results[0], results[0]]
        assert results[0] != results[1] and results[2] == results[1] and results[3] == results[0]


if __name__ == "__main__":
    main(*sys.argv[1:])
