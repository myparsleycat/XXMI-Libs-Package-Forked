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
    dxbc = next(row.split("\t")[2] for row in rows if row.startswith("day.dxbc\t"))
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
        for name, flags in [("night", ["-DNIGHT"]), ("partial", ["-DPARTIAL"]), ("depth", ["-DDEPTH"]),
                            ("depth-night", ["-DDEPTH", "-DNIGHT"])]:
            subprocess.run(["dxc", "-spirv", "-fspv-entrypoint-name=main", *flags, "-O3", "-T", "ps_6_0",
                            "-E", "mapPS", "-Fo", root / f"{name}.spv", Path(__file__).with_name("fingerprint.hlsl")], check=True)
        fix = f"[FingerprintFixMap]\nmatch_mode = family\nmatch_fingerprint = {token}\nreplace_spirv = night.spv\n"

        def render(before, after, marking=None):
            for path, rule in [("d3dx.ini", before), ("next.ini", after)]:
                ini = root / path
                hunting = ["Hunting.hunting=1", "Hunting.repeat_rate=1", "Hunting.next_indexbuffer=NO_VK_F22",
                           f"Hunting.marking_mode={marking}"] if marking else []
                subprocess.run([sys.executable, harness / "common/make_ini.py", ini, "Loader.target=harness.exe",
                                "Loader.require_admin=false", "System.check_foreground_window=0",
                                "Hunting.reload_config=NO_VK_F19" if path == "d3dx.ini" else "Hunting.reload_config=VK_F10",
                                "Rendering.vk_backend=native", *hunting], check=True)
                with ini.open("a") as output:
                    output.write("\n" + rule)
            result = execute(root / "harness.exe", ["--pool", "--frames", "16", "--min-seconds", "0.2", "--switch-ini"], root)
            return next(line for line in result.splitlines() if line.startswith(b"picture checksum"))

        base = render(original, original)
        skipped = render(exact, exact)
        replaced = render(fix, fix)
        print(base, skipped, replaced, flush=True)
        assert len({base, skipped, replaced}) == 3
        filtered = fix + regex.replace("handling = skip", "filter_index = 4")
        assert render(filtered, filtered) == replaced
        assert render(fix + regex, fix + regex) == skipped
        assert render(strict, family) == skipped
        assert render(family, strict) == base
        assert render(regex, regex) == skipped
        assert render(regex, regex.replace("OpStore", "OpKill")) == base
        assert render(regex, regex.replace("family", "strict")) == base
        assert render(fix, original) == base
        assert render(fix, fix.replace("night", "partial")) == base
        assert render(original, fix) == replaced
        assert render(fix, fix, "skip") == skipped
        assert render(fix, fix, "original") == base
        assert render(fix, fix.replace("night", "depth-night")) == base
        shutil.copyfile(root / "depth.spv", root / "ps.spv")
        depth = render(original, original)
        assert depth != skipped
        common = strict.replace(token, dxbc)
        assert render(common, common) == depth
        shutil.copyfile(root / "night.spv", root / "ps.spv")
        assert render(original, original) == replaced


if __name__ == "__main__":
    main(*sys.argv[1:])
