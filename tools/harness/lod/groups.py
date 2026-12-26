"""Check each side of a merged or split replacement against a directly mapped pair."""
import json
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from render import HARNESS, ROOT


def setup(folder, split_near, split_far, direct):
    mods = folder / "Mods"
    mods.mkdir(exist_ok=True)
    shaders = HARNESS / "vk/bin"
    for f in [*(ROOT / "Dependencies").glob("*.dll"), ROOT / "x64/Release/d3d11.dll", shaders / "harness.exe",
              *shaders.glob("*.spv")]:
        shutil.copy(f, folder)
    source = ["ad2ae6dc", "dcaaf792"] if split_near else ["f9cebfae"] * 2
    target = ["ee845570", "9f04443e"] if split_far else ["d9bbdf97"] * 2
    with (mods / "group.ini").open("w") as file:
        file.write("[ShaderRegexGroup]\nshader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1\nCheckTextureOverride = ib\n")
        for part, center in enumerate((-0.5, 0.5)):
            with (mods / f"part{part}.vb").open("wb") as out:
                for x, y in [(-0.35, -0.4), (0.0, 0.4), (0.35, -0.4)]:
                    out.write(struct.pack("<8f", center + x, y, 0.5, 1.0, part, 0, 1, 0))
            (mods / f"part{part}.ib").write_bytes(struct.pack("<3H", 0, 1, 2))
            file.write(f"""
[ResourcePart{part}VB]
type = Buffer
stride = 32
filename = part{part}.vb
[ResourcePart{part}IB]
type = Buffer
format = DXGI_FORMAT_R16_UINT
filename = part{part}.ib
""")
            draw = {"hash": target[part], "first": part * 3 if split_far else 0, "count": 3 if split_far else 6}
            for level in range(2 if direct else 1):
                split = split_far if level else split_near
                ib = (target if level else source)[part]
                file.write(f"""
[TextureOverrideLevel{level}Part{part}]
hash = {ib}
match_priority = {part}
match_first_index = {3 * part if split else 0}
match_index_count = {3 if split else 6}
lod_mapping = {json.dumps(draw)}
handling = skip
vb0 = ref ResourcePart{part}VB
ib = ref ResourcePart{part}IB
drawindexed = 3, 0, 0
""")
    return set(target)


def run(folder, backend, split_near, split_far, direct):
    target = setup(folder, split_near, split_far, direct)
    subprocess.run([sys.executable, HARNESS / "common/make_ini.py", folder / "d3dx.ini",
                    "Loader.target=harness.exe", "Loader.require_admin=false", "System.check_foreground_window=0",
                    "Hunting.lod_capture_frames=76", f"Hunting.lod_mode={int(not direct)}",
                    "Logging.log_level=info", "Logging.unbuffered=1", "Rendering.track_region_hashes=1",
                    f"Rendering.vk_backend={backend}"], check=True)
    args = [folder / "harness.exe", "--pool", "--frames", "92"]
    if split_near:
        args.append("--split-near")
    if split_far:
        args.append("--split-far")
    result = subprocess.run(args, cwd=folder, timeout=90, capture_output=True, check=True,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    picture = next(line for line in result.stdout.splitlines() if b"picture checksum" in line)
    rows = [json.loads(line) for line in next(folder.glob("lod-*.jsonl")).read_text().splitlines()]
    far = [r for r in rows if f'{r.get("index_hash", 0):08x}' in target]
    print(backend, split_near, split_far, direct, picture, [(r["frame"], r["mod_draw"]) for r in far[::16]], flush=True)
    assert far and far[0]["mod_draw"] == direct
    assert all(r["mod_draw"] and r["skipped"] for r in far[-(2 if split_far else 1):])
    return picture


if __name__ == "__main__":
    for api in sys.argv[1:] or ["native", "d3d12"]:
        for near, far in [(False, True), (True, False), (True, True)]:
            with tempfile.TemporaryDirectory() as first, tempfile.TemporaryDirectory() as second:
                reference = run(Path(first), api, near, far, True)
                learned = run(Path(second), api, near, far, False)
                assert reference == learned
