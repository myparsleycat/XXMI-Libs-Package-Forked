"""Compare a learned far draw with native and explicit replacements on the same device."""
import hashlib
import json
import math
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HARNESS = Path(__file__).resolve().parents[1]
ROOT = HARNESS.parents[1]


def render(folder, backend, mode, frames, explicit=False, readback=False, blend=None, profile=False, scenario=None):
    skin = backend == "dx12"
    case = HARNESS / ("skin" if skin else "vk")
    exe = "skin.exe" if skin else "harness.exe"
    mods = folder / "Mods"
    mods.mkdir(exist_ok=True)
    for source in [*(ROOT / "Dependencies").glob("*.dll"), ROOT / "x64/Release/d3d11.dll",
                   case / "bin" / exe, *(case / "bin").glob("*.cso" if skin else "*.spv")]:
        shutil.copy(source, folder)
    options = [f"Loader.target={exe}", "Loader.require_admin=false", "System.check_foreground_window=0",
               f"Hunting.lod_capture_frames={0 if profile else 110}", f"Hunting.lod_mode={mode}",
               "Logging.log_level=info", "Logging.unbuffered=1",
               f"Rendering.track_region_hashes={int(not skin)}"]
    if skin:
        shutil.copy(HARNESS / "dx12/case/Mods/harness.ini", mods)
        subprocess.run([sys.executable, case / "make_mod.py", mods / "skin", "0"], check=True)
        ini = mods / "skin/skin.ini"
        if explicit:
            with ini.open("a") as file:
                file.write("\n[TextureOverrideCoarse]\nhash = 429ffed6\nhandling = skip\n"
                           "ib = ResourceSkinIB\ndrawindexed = 5046, 0, 0\n")
        args = [scenario or ("lodread" if readback else "lod"), f"frames={frames}", "dump=out.bmp"]
    else:
        for source in (case / "case/Mods").glob("tri*.buf"):
            shutil.copy(source, mods)
        ini = mods / "test.ini"
        if scenario:
            (mods / "part.ib").write_bytes(struct.pack("<3H", 0, 1, 3))
            with ini.open("w") as file:
                file.write("""[ShaderRegexEnableTextureOverrides]
shader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1
CheckTextureOverride = ib
[ResourcePart]
type = Buffer
format = DXGI_FORMAT_R16_UINT
filename = part.ib
[TextureOverrideSource]
hash = f9cebfae
match_index_count = 6
""")
                if scenario == "partial_guard":
                    file.write("run = CommandListPart\nhandling = skip\n[CommandListPart]\nif INDEX_COUNT == 6\n")
                elif scenario == "run":
                    file.write("run = CommandListPart\n[CommandListPart]\n")
                if scenario == "toggle":
                    file.write("if FRAME_NUMBER < 36 || FRAME_NUMBER >= 42\n")
                if scenario != "partial_guard":
                    file.write("handling = skip\n")
                file.write("ib = ref ResourcePart\ndrawindexed = 3, 0, 0\n")
                if scenario in ("toggle", "partial_guard"):
                    file.write("endif\n")
        elif not blend:
            shutil.copy(case / "case/tests/test_plain.ini", ini)
        if explicit and not blend:
            with ini.open("a") as file:
                file.write("\n[TextureOverrideCoarse]\nhash = ad2ae6dc\nmatch_index_count = 3\n"
                           "if DRAW_TYPE == 4\nhandling = skip\nvb0 = ref ResourceTestVB\n"
                           "ib = ref ResourceTestIB\ndrawindexedinstanced = 3, INSTANCE_COUNT, 0, 0, FIRST_INSTANCE\nendif\n")
        if blend:
            target = {"hash": "ad2ae6dc", "first": 0, "count": 3, "blend": {
                "slot": 1, "format": "u8x4", "source_rows": [25, 23],
                "target_rows": [23, 25] if blend != "missing" else [23]}}
            (mods / "weights.buf").write_bytes(bytes([int(blend == "reference"), 0, 0, 0, 255, 0, 0, 0]) * 3)
            (mods / "positions.buf").write_bytes(bytes(12 * 3))
            with ini.open("w") as file:
                file.write("""[ShaderRegexEnableTextureOverrides]
shader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1
CheckTextureOverride = ib

[ResourcePosition]
type = Buffer
stride = 32
filename = tri_vb.buf

[ResourceBlend]
type = Buffer
stride = 8
filename = weights.buf

[ResourcePreviousPosition]
type = Buffer
stride = 12
filename = positions.buf

[ResourceIndices]
type = Buffer
format = DXGI_FORMAT_R16_UINT
filename = tri_ib.buf
""")
                for name, ib, count in [("Source", "f9cebfae", 6), ("Target", "ad2ae6dc", 3)][:2 if explicit else 1]:
                    file.write(f"\n[TextureOverride{name}]\nhash = {ib}\nmatch_index_count = {count}\n")
                    if not explicit and blend != "automatic":
                        file.write(f"lod_mapping = {json.dumps(target)}\n")
                    file.write("handling = skip\nvb0 = ref ResourcePosition\nvb1 = ref ResourceBlend\nvb2 = ref ResourcePreviousPosition\n"
                               "ib = ref ResourceIndices\ndrawindexed = 3, 0, 0\n")
        args = ["--lod-blend" if blend else "--lod", "--frames", str(frames)]
        if scenario == "bounded":
            args.append("--vb2")
        if scenario in ("disjoint", "budget", "late"):
            args.append(f"--lod-{scenario}")
        if not readback:
            args.append("--pool")
        options.append("Rendering.vk_backend=" + backend)
    if profile:
        args += ["lodstats"] if skin else ["--lod-stats", "--warmup", "60"]
    subprocess.run([sys.executable, HARNESS / "common/make_ini.py", folder / "d3dx.ini", *options], check=True)
    result = subprocess.run([folder / exe, *args], cwd=folder, timeout=90, capture_output=True,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    log = result.stdout.decode(errors="replace")
    if result.returncode:
        raise RuntimeError((log, result.stderr))
    if skin:
        picture = hashlib.sha256((folder / "out.bmp").read_bytes()).hexdigest()
    else:
        picture = next(line for line in log.splitlines() if "picture checksum" in line)
    if profile:
        samples = [line.split() for line in log.splitlines() if line.startswith("LOD ")]
        assert len(samples) == frames - 60
        for column, label in [(2, "CPU"), (3, "GPU")]:
            values = sorted(float(row[column]) for row in samples)
            print(backend, mode, explicit, label, *(values[math.ceil(p * len(values)) - 1]
                                                   for p in (0.5, 0.95, 0.99)), flush=True)
        return
    capture = max(folder.glob("lod-*.jsonl"), key=lambda path: path.stat().st_mtime_ns)
    rows = [json.loads(line) for line in capture.read_text().splitlines()]
    draws = [row for row in rows if row.get("kind") == "draw"]
    near_count, far_count = (1596, 6) if skin else (6, 3)
    if scenario:
        near = [row["mod_draw"] for row in draws if row["count"] == near_count]
        assert near and near[-1], scenario
        if scenario == "toggle":
            assert False in near[near.index(True):]
    far = [row for row in draws if row["count"] == far_count]
    print(backend, mode, explicit, picture, [(row["frame"], row["mod_draw"]) for row in far[::16]], flush=True)
    return picture, far


def compare(backend):
    with tempfile.TemporaryDirectory() as tmp:
        def run(name, mode, explicit=False, readback=False, blend=None, scenario=None):
            folder = Path(tmp) / name
            folder.mkdir(exist_ok=True)
            return render(folder, backend, mode, 124, explicit, readback, blend, scenario=scenario)

        original, _ = run("native", 0)
        reference, _ = run("explicit", 0, True)
        learned, far = run("learned", 1)
        assert reference != original
        assert far and not far[0]["mod_draw"] and far[-1]["skipped"] and far[-1]["mod_draw"]
        assert learned == reference
        precise, far = run("readback", 3, readback=True)
        assert precise == reference and far[-1]["mod_draw"]
        observed, far = run("observe", 2)
        assert observed == original and not any(row["mod_draw"] for row in far)
        reused, far = run("observe", 1)
        assert reused == reference and any(row["mod_draw"] for row in far[:12])
        cache = next((Path(tmp) / "observe").glob("*.lod.json"))
        cache.write_bytes(cache.read_bytes()[:-16])
        repaired, far = run("observe", 1)
        assert repaired == reference and not any(row["mod_draw"] for row in far[:12])
        if backend == "dx12":
            unknown, far = run("unknown", 1, scenario="lodunknown")
            assert unknown == original and far and not any(row["mod_draw"] or row["skipped"] for row in far)
            target = Path(tmp) / "observe/Mods/target.ini"
            target.write_text("[TextureOverrideTarget]\nhash = 429ffed6\nfilter_index = 99\n")
            filtered, far = run("observe", 1)
            assert filtered == reference and far[-1]["mod_draw"]
            target.write_text("[TextureOverrideTarget]\nhash = 429ffed6\nx90 = 4\n")
            occupied, far = run("observe", 1)
            assert occupied == original and not any(row["mod_draw"] for row in far)
        else:
            for scenario in ("run", "toggle", "bounded", "disjoint", "budget", "partial_guard", "late"):
                _, far = run(scenario, 3 if scenario == "late" else 1, readback=scenario == "budget", scenario=scenario)
                assert far and not far[0]["mod_draw"], scenario
                if scenario in ("bounded", "disjoint", "partial_guard"):
                    assert not any(row["mod_draw"] or row["skipped"] for row in far), scenario
                else:
                    assert far[-1]["mod_draw"] and far[-1]["skipped"], scenario
            _, disjoint = run("gpu_disjoint", 1, readback=True, scenario="disjoint")
            assert disjoint and not any(row["mod_draw"] or row["skipped"] for row in disjoint)
            shifted, _ = run("reference", 0, True, blend="reference")
            plain, _ = run("unshifted", 0, True, blend="plain")
            rebuilt, _ = run("rebuilt", 1, blend="rebuilt")
            automatic, _ = run("automatic", 1, blend="automatic")
            _, missing = run("missing", 1, blend="missing")
            assert shifted != plain and rebuilt == shifted and automatic == shifted
            assert not any(row["mod_draw"] for row in missing)
            for mode in (1, 3):
                _, unknown = run(f"gpu_automatic_{mode}", mode, readback=True, blend="automatic")
                assert unknown and not any(row["mod_draw"] or row["skipped"] for row in unknown)
            mapped, _ = run("gpu_rebuilt", 1, readback=True, blend="rebuilt")
            assert mapped == shifted


if __name__ == "__main__":
    profile = "--profile" in sys.argv
    for api in [arg for arg in sys.argv[1:] if arg != "--profile"] or ["dx12", "native", "d3d12"]:
        if profile:
            for mode, explicit in [(0, False), (0, False), (2, False), (3, False), (1, False), (0, True)]:
                with tempfile.TemporaryDirectory() as tmp:
                    render(Path(tmp), api, mode, 252, explicit, profile=True)
        else:
            compare(api)
