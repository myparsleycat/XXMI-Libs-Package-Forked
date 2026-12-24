"""Build a labelled shader corpus and replay the exact-hash / pattern baseline."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from check import execute, fnv64, text


# A negative for the map family can still satisfy the old declaration pattern.
# Keep the intended role independent of what either matcher happens to accept.
CASES = (
    ("day", "mapPS", None, "map", "reference"),
    ("update", "mapPS", "UPDATE", "map", "evaluation"),
    ("night", "mapPS", "NIGHT", "map", "training"),
    ("partial", "mapPS", "PARTIAL", "partial-output", "training"),
    ("discard", "mapPS", "OTHER_PASS", "cutout", "evaluation"),
    ("music", "musicPS", None, "music", "reference"),
    ("load", "loadPS", None, "load", "compatibility"),
    ("masked", "musicPS", "OTHER_PASS", "masked-ui", "evaluation"),
    ("effect", "effectPS", None, "effect", "evaluation"),
    ("prop", "propVS", None, "static", "reference"),
    ("precise", "propVS", "PRECISE", "precise", "evaluation"),
    ("instance", "propVS", "INSTANCED", "instanced", "evaluation"),
)

GBUFFER = r"""[ShaderRegexMap]
shader_model = ps_4_0 ps_5_0
handling = skip

[ShaderRegexMap.Pattern]
dcl_output o1\.xyzw\n
dcl_output o2\.xyzw\n
dcl_output o3\.xyzw\n
"""


def compile_cases(output, fxc, dxc, spirv_fixtures):
    records = []
    for fmt in ("dxbc", "dxil", "spirv"):
        cases = list(CASES)
        if fmt != "spirv":
            cases.extend((f"msaa{n}", "msaaPS", f"MSAA={n}", "msaa", "compatibility") for n in (2, 4))
        if fmt == "dxil":
            cases.extend([("storage", "storagePS", "STORAGE=0", "storage", "compatibility"),
                          ("counter", "storagePS", "STORAGE=1", "storage", "compatibility")])
        for name, entry, define, family, split in cases:
            stage = entry[-2:].lower()
            profile = stage + ("_5_0" if fmt == "dxbc" else "_6_0")
            args = [fxc if fmt == "dxbc" else dxc, "-nologo", "-O3", "-T", profile, "-E", entry]
            if define:
                args += ["-D", define]
            if fmt == "spirv":
                args += ["-spirv"]
            variants = [(name, split, [])]
            if name == "music" and fmt == "spirv":
                variants.append(("secondary", "compatibility", ["-D", "SECONDARY"]))
            if name == "instance" and fmt == "spirv":
                variants.append(("vertex-index", "compatibility", ["-D", "VERTEX_INDEX"]))
            if name == "load":
                variants.extend([("uint-load", split, ["-D", "UINT_LOAD"]),
                                 ("flat", split, ["-D", "INTERPOLATION=nointerpolation"])])
                if fmt == "dxbc":
                    variants.append(("linear-blue", split, ["-D", "BLUE"]))
                    variants.append(("flat-blue", split, ["-D", "INTERPOLATION=nointerpolation", "-D", "BLUE"]))
            if fmt != "spirv" and name == "day":
                variants.append(("early", "compatibility", ["-D", "EARLY"]))
            if fmt != "spirv" and name == "music":
                variants.append(("comparison", "compatibility", ["-D", "COMPARISON"]))
            if fmt == "dxbc" and name == "day":
                variants.append(("stripped", "evaluation", ["-Qstrip_reflect"]))
            for variant, subset, flags in variants:
                path = output / f"{variant}.{fmt}"
                if fmt == "spirv" and spirv_fixtures:
                    shutil.copyfile(spirv_fixtures / path.name, path)
                else:
                    subprocess.run([*args, *flags, "-Fo", path, Path(__file__).with_name("fingerprint.hlsl")],
                                   check=True, stdout=subprocess.DEVNULL)
                records.append(dict(file=path.name, format=fmt, stage=stage,
                                    entry=entry if fmt == "spirv" else None,
                                    hash=fnv64(path.read_bytes()), family=family,
                                    split=subset))
    for variant, offset, count in (("runtime", 0, ""), ("offset", 16, ""), ("one", 0, 1), ("four", 0, 4)):
        path = output / f"ssbo-{variant}.spirv"
        if spirv_fixtures:
            shutil.copyfile(spirv_fixtures / path.name, path)
        else:
            subprocess.run(["glslangValidator", "-V", f"-DOFFSET={offset}", f"-DCOUNT={count}", "-o", path,
                            Path(__file__).with_name("fingerprint.frag")], check=True, stdout=subprocess.DEVNULL)
        records.append(dict(file=path.name, format="spirv", stage="ps", entry="main",
                            hash=fnv64(path.read_bytes()), family="ssbo", split="compatibility"))
    return records


def render(exe, dll, shaders, rule, api="dx11", replacements=()):
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        shutil.copyfile(dll, root / "d3d11.dll")
        for name in ("dxcompiler.dll", "dxil.dll"):
            shutil.copyfile(dll.with_name(name), root / name)
        text(root / "d3dx.ini", f"""[Loader]
target = {exe.name}
require_admin = false
[System]
skip_early_includes_load = {int(api.endswith("-early"))}
check_foreground_window = 0
[Hunting]
reload_config = {"NO_VK_F22" if api.endswith("-reload") else "VK_F10"}
[Include]
include_recursive = Mods
[Rendering]
extended_rendering = true
shader_hash = {"bytecode" if api.startswith("dx11-collision") else "3dmigoto"}
shader_regex_background = 0
""")
        text(root / "Mods" / "case.ini", rule)
        for file in replacements:
            shutil.copyfile(file, root / "Mods" / file.name)
        try:
            return json.loads(execute(exe, [api, root / "d3d11.dll", shaders], root))
        except RuntimeError as error:
            raise RuntimeError((root / "stderr.log").read_text(errors="replace")) from error


def baseline(output, exe, dll):
    day = fnv64((output / "day.dxbc").read_bytes())
    exact = f"[ShaderOverrideMap]\nhash = {day}\nhandling = skip\n"
    observations = {}
    with tempfile.TemporaryDirectory() as temp:
        shaders = Path(temp)
        execute(exe, ["compile", shaders], shaders)
        for name in ("day", "stripped", "update", "night", "partial", "discard"):
            shutil.copyfile(output / f"{name}.dxbc", shaders / "ps.bin")
            pixels = {key: render(exe, dll, shaders, rule)
                      for key, rule in (("original", ""), ("hash", exact), ("regex", GBUFFER))}
            if pixels["original"]["black"] == 256:
                raise AssertionError(f"{name}: original draw cannot be distinguished from a skip")
            for key, skip in (("hash", name == "day"), ("regex", name != "partial")):
                expected = dict(red=0, green=0, black=256, other=0) if skip else pixels["original"]
                if pixels[key] != expected:
                    raise AssertionError(f"{name}/{key}: expected {expected}, got {pixels[key]}")
            observations[name] = pixels
    return observations


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--dll", required=True, type=Path)
    parser.add_argument("--fxc", default="fxc")
    parser.add_argument("--dxc", default="dxc")
    parser.add_argument("--spirv-fixtures", type=Path, help="use precompiled SPIR-V with the Windows SDK DXC")
    options = parser.parse_args()
    options.output.mkdir(parents=True, exist_ok=False)
    cases = compile_cases(options.output, options.fxc, options.dxc, options.spirv_fixtures)
    pixels = baseline(options.output, options.exe.resolve(), options.dll.resolve())
    text(options.output / "cases.json", json.dumps(
        dict(source="synthetic", dll_sha256=hashlib.sha256(options.dll.read_bytes()).hexdigest(),
             shaders=cases, dx11=pixels), indent=2))
    print(f"PASS: {len(cases)} shaders, {len(pixels)} DX11 baseline comparisons")
