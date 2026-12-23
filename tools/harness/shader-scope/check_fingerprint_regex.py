"""Exercise fingerprint and pattern conjunction with persistent DX11 caches."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from check import execute, text


def main(exe, dll, features, corpus):
    rows = subprocess.check_output([features, corpus, "--measure"], text=True).splitlines()
    tokens = {row.split("\t")[0]: row.split("\t")[2] for row in rows if "\t" in row}
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        for name in ("d3d11.dll", "dxcompiler.dll", "dxil.dll", "d3dcompiler_47.dll"):
            shutil.copyfile(dll.with_name(name), root / name)
        text(root / "d3dx.ini", f"""[Loader]
target = {exe.name}
require_admin = false
[System]
skip_early_includes_load = false
[Include]
include_recursive = Mods
[Rendering]
extended_rendering = true
shader_hash = 3dmigoto
cache_shaders = 1
shader_regex_background = 0
""")
        execute(exe, ["compile", root], root)
        shutil.copyfile(corpus / "day.dxbc", root / "ps.bin")

        def patch(reference, register):
            return fr"""[FingerprintRegexColor]
shader_model = ps_5_0
match_fingerprint = {tokens[reference + '.dxbc']}
[FingerprintRegexColor.Pattern]
mov o{register}\.xyzw, l\([^\n]+\)
[FingerprintRegexColor.Pattern.Replace]
mov o0.xyzw, l(0,1.000000,0,1.000000)
"""

        for reference, register, expected in (("day", 0, "green"), ("discard", 0, "red"),
                                               ("day", 7, "red"), ("day", 0, "green")):
            text(root / "Mods" / "shader.ini", patch(reference, register))
            for run in range(2):
                result = json.loads(execute(exe, ["dx11", root / "d3d11.dll", root], root))
                if result[expected] != 256:
                    raise AssertionError(f"{reference} o{register} run {run}: {result}")
            print(reference, register, expected)
        shutil.copyfile(corpus / "night.dxbc", root / "Mods/night.dxbc")
        for gate, expected in (("day", "green"), ("discard", "other")):
            text(root / "Mods/shader.ini", f"""[FingerprintOverrideOther]
match_fingerprint = {tokens['discard.dxbc']}
handling = skip
[FingerprintFixMap]
match_fingerprint = {tokens['day.dxbc']}
replace_dxbc = night.dxbc
{patch(gate, 0)}
""")
            result = json.loads(execute(exe, ["dx11", root / "d3d11.dll", root], root))
            if result[expected] != 256:
                raise AssertionError(f"wrong replacement priority for {gate}: {result}")
        text(root / "Mods" / "shader.ini", f"""[FingerprintRegexEmpty]
shader_model = ps_5_0
match_fingerprint = {tokens['day.dxbc']}
handling = skip
[FingerprintRegexEmpty.Pattern]
""")
        result = json.loads(execute(exe, ["dx11", root / "d3d11.dll", root], root))
        if result["red"] != 256:
            raise AssertionError("empty pattern ran a command")


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
