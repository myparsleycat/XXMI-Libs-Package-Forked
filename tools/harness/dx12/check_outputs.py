"""Check rejected draws, depth-sorted capture and subsequent game rendering."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
run = Path(sys.argv[1]).resolve()


def render(root, *args, meshes=4):
    subprocess.run([root / "harness.exe", "frames=8", f"meshes={meshes}", "passes=1", "gpu-debug",
                    "dump=result.bmp", *args], cwd=root, check=True, timeout=60)
    data = (root / "result.bmp").read_bytes()
    pixels = data[struct.unpack_from("<I", data, 10)[0]:]
    assert len(pixels) == 640 * 360 * 4
    return pixels


with tempfile.TemporaryDirectory(dir=here / "bin") as folder:
    root = Path(folder)
    for name in ("harness.exe", "d3dx.ini", "d3d11.dll", "d3dcompiler_47.dll",
                 "dxcompiler.dll", "dxil.dll", "SPIRV-Tools-shared.dll"):
        shutil.copyfile(run / name, root / name)
    mods = root / "Mods"
    mods.mkdir()
    plain = render(root)
    for name in ("rejected-output.ini", "rejected-output.hlsl", "game-targets.hlsl", "layer-quad.hlsl"):
        shutil.copyfile(here / "case" / name, mods / name)
    assert render(root) == plain, "rejected draw changed the game target or suppressed a later draw"
    print("rejected-output: OK")
    pixels = render(root, "layers", meshes=1)
    assert all(pixels[i:i+3] == b"\x00\xff\xff" for i in range(0, len(pixels), 4)), "full UAV retry failed"
    print("retry-output: OK")
    (mods / "rejected-output.ini").unlink()
    shutil.copyfile(here / "case" / "vs-only.ini", mods / "vs-only.ini")
    for args in ((), ("stream",)):
        pixels = render(root, "layers", *args, meshes=1)
        colors = {pixels[i:i+3] for i in range(0, len(pixels), 4)}
        assert colors == {bytes(3), b"\xff\x00\xff"}, "expected indexed lines over the inherited pixel shader output"
        # The game VS spans half the screen and the custom VS spans the full width.
        for edge in (320, 640):
            assert any(pixels[(180*640+x)*4] for x in range(edge-1, min(edge+1, 640))), (args, edge)
        print("vs-only and indexed lines", *args, "OK")
    (mods / "vs-only.ini").unlink()
    target = mods / "target.ini"
    skip = """[ShaderRegexTarget]
shader_model = vs_5_0
handling = skip
"""
    target.write_text(skip)
    skipped = render(root, "layers", "full-root", meshes=1)
    (mods / "target.hlsl").write_text("""Texture1D<float4> params : register(t120);
float4 main() : SV_Target { return float4(1, params[0].x, 1, 1); }
""")
    target.write_text(skip + """ResourceTarget = ref o0
ResourceColor = copy_desc o0
clear = ResourceColor 0.0 1.0 0.0 1.0
run = CustomShaderTarget
ps-t0 = ResourceColor
run = CustomShaderDependent
ps-t0 = null

[ResourceTarget]
[ResourceColor]

[CustomShaderTarget]
ps = target.hlsl
depth_enable = false
blend = disable
run = BuiltInCommandListUnbindAllRenderTargets
o0 = set_viewport ResourceColor
drawindexed = 6, 0, 0

[CustomShaderDependent]
vs = game-targets.hlsl
ps = game-targets.hlsl
cull = none
depth_enable = false
topology = triangle_list
o0 = set_viewport ResourceTarget
draw = 3, 0
""")
    assert render(root, "layers", "rootconst", meshes=1) != skipped, "custom PS did not draw"
    assert render(root, "layers", "full-root", meshes=1) == skipped, "game PS wrote to the custom target"
    print("rejected target extension: OK")
    target.unlink()
    for name in ("layers.ini", "layer-mask.hlsl", "layer-composite.hlsl"):
        shutil.copyfile(here / "case" / name, mods / name)
    for args in (("layers",), ("layers", "stream"), ("layers", "dxil"), ("layers", "dxil", "stream"), ("layers-d24",)):
        meshes = 2 if "stream" in args else 1
        pixels = render(root, *args, meshes=meshes)
        # Alpha 0.5 over the occluder and the clear color, then an opaque strip.
        background = (108, 108, 19) if meshes == 1 else (149, 149, 10)
        for left, right, rgb in ((0, 320, (159, 0, 128)), (320, 560, background), (560, 640, (255, 0, 0))):
            colors = {pixels[i:i+3][::-1] for y in range(360)
                      for i in range((640*y + left)*4, (640*y + right)*4, 4)}
            for actual in colors:
                assert all(abs(a-b) <= 1 for a, b in zip(actual, rgb)), (args, left, tuple(actual), rgb)
        print(*args, "OK")
