"""Round-trip a skinned stream across frames with an intervening mod draw."""

import json
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from dx12 import capture


with capture.replay_directory(analysis=True) as root:
    source = root / "source"
    source.mkdir()
    (source / "log.txt").write_text("""D3D12: commands in recording order

1.000001 Dispatch(ThreadGroupCountX:5, ThreadGroupCountY:1, ThreadGroupCountZ:1) list=0x1
       cs=0000000000000011
       skinning vertex_count=300 vertex_stride=40 virtual_vlr_hash=d0c85681 virtual_blend_hash=69bfccb7 virtual_position_hash=b96ad156
2.000002 Dispatch(ThreadGroupCountX:5, ThreadGroupCountY:1, ThreadGroupCountZ:1) list=0x1
       cs=0000000000000011
       skinning vertex_count=300 vertex_stride=40 virtual_vlr_hash=d0c85681 virtual_position_hash=b96ad156
2.000003 mod DrawIndexedInstanced(IndexCountPerInstance:3, InstanceCount:1, StartIndexLocation:0, BaseVertexLocation:0, StartInstanceLocation:0) list=0x2
       vs=0000000000000012-ps=0000000000000013
2.000004 DrawIndexedInstanced(IndexCountPerInstance:3, InstanceCount:1, StartIndexLocation:3, BaseVertexLocation:0, StartInstanceLocation:0) skipped list=0x2
       vs=0000000000000012-ps=0000000000000013
       ib=abcd1234
       vb0=00000000
       vb1=00000000
       ps-t0=1a2b3c4d 256x256 format=98 mips=1
       ps-t2=ca5e9876 16x16 format=28 mips=4
2.000005 DrawIndexedInstanced(IndexCountPerInstance:3, InstanceCount:1, StartIndexLocation:0, BaseVertexLocation:0, StartInstanceLocation:0) list=0x2
       vs=0000000000000012-ps=0000000000000013
       ib=abcd1234
       vb0=00000000
       vb1=00000000
       ps-t0=1a2b3c4d 256x256 format=98 mips=1
       ps-t2=ca5e9876 16x16 format=28 mips=4
3.000006 Dispatch(ThreadGroupCountX:5, ThreadGroupCountY:1, ThreadGroupCountZ:1) list=0x2
       cs=0000000000000011
       skinning vertex_count=300 vertex_stride=40 virtual_vlr_hash=d0c85681 virtual_blend_hash=69bfccb7 virtual_position_hash=b96ad156
3.000007 DrawIndexedInstanced(IndexCountPerInstance:3, InstanceCount:1, StartIndexLocation:0, BaseVertexLocation:0, StartInstanceLocation:0) list=0x1
       vs=0000000000000012-ps=0000000000000013
       ib=abcd1234
       vb0=00000000
       vb1=1234abcd
       ps-t0=1a2b3c4d 256x256 format=98 mips=1
3.000008 DrawIndexedInstanced(IndexCountPerInstance:3, InstanceCount:1, StartIndexLocation:0, BaseVertexLocation:0, StartInstanceLocation:0) skipped list=0x1
       vs=0000000000000012-ps=0000000000000013
       ib=abcd1234
       vb0=00000000
       vb1=1b174c86
       ps-t0=1a2b3c4d 256x256 format=98 mips=1
3.000009 Dispatch(ThreadGroupCountX:1, ThreadGroupCountY:1, ThreadGroupCountZ:1) list=0x1
       cs=0000000000000014
3.000010 DrawInstancedIndirect list=0x1
       vs=0000000000000015-ps=0000000000000016
""", encoding="utf-8")
    rows = [
        dict(version=1),
        dict(id=1, resource=1, slot="skin", bytes=12000, offset=0),
        dict(id=2, resource=2, slot="cs-t0", bytes=12000, offset=0),
        dict(id=3, resource=3, slot="cs-t1", bytes=9600, offset=0),
        dict(id=4, resource=4, slot="cs-t2", bytes=64, offset=0),
        dict(id=5, resource=1, slot="vb0", bytes=12000, offset=0),
        dict(id=6, resource=5, slot="o0", width=640, height=360, format=28, mip=0, layer=0, plane=0),
        dict(id=7, resource=6, slot="ps-t0", width=256, height=256, format=98, mip=0, layer=0, plane=0),
        dict(id=8, resource=4, slot="ps-t1", bytes=64, offset=0),
        dict(id=9, resource=7, slot="vb1", bytes=6000, offset=0),
        dict(id=10, resource=8, slot="vb1", bytes=32, offset=0),
        dict(id=11, resource=9, slot="oD", width=640, height=360, format=55, mip=0, layer=1, plane=0),
        dict(frame=1, draw=1, views=[1, 2, 3, 4]),
        dict(frame=2, draw=2),
        dict(frame=2, draw=3, views=[6], partial=True),
        dict(frame=2, draw=4, views=[6, 5, 9, 7, 8]),
        dict(frame=2, draw=5),
        dict(frame=3, draw=6, views=[1, 2, 3, 4]),
        dict(frame=3, draw=7, views=[6, 5, 9, 7]),
        dict(frame=3, draw=8, views=[6, 11, 5, 10, 7]),
        dict(frame=3, draw=9, views=[]),
        dict(frame=3, draw=10, partial=True),
    ]
    (source / "passes.jsonl").write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
    coords = b"".join(struct.pack("<Iee", 0, u, v) for u, v in [(0, 0), (1, 0), (1, 1), (0, 1)])
    (source / "3.000008-vb1=1b174c86-vs=0000000000000012-ps=0000000000000013.buf").write_bytes(coords)
    bindings = [
        dict(version=1, layout=1, elements=[{"class": "per-vertex", "slot": 1, "semantic": "TEXCOORD",
                                              "index": 0, "offset": 4, "format": "R16G16_FLOAT"}]),
        dict(version=1, frame=3, draw=8, slot="vb1", stride=8, layout=1, bytes=32, source_offset=0, dump_offset=0),
    ]
    (source / "bindings.jsonl").write_text("".join(json.dumps(row) + "\n" for row in bindings), encoding="utf-8")
    pixel = dict(stage="ps", hash="0000000000000013", format="DXIL", resources_known=True, resources=[
        dict(kind=0, space=0, slot=2, bytes=20),
        dict(kind=1, space=0, slot=3, sampler_mode=1),
        dict(kind=2, space=0, slot=0, dimension=4),
        dict(kind=2, space=0, slot=2, dimension=5),
        dict(kind=4, space=0, slot=1, dimension=1, bytes=0),
    ])
    volume = dict(stage="cs", hash="0000000000000014", format="DXIL", resources_known=True,
                  resources=[dict(kind=5, space=0, slot=0, dimension=8)])
    shader_info = source / "shaders.jsonl"
    shader_info.write_text("".join(json.dumps(row) + "\n" for row in (pixel, volume)), encoding="utf-8")
    links = [
        dict(frame=2, draw=2, execution=1, mod=False, outcome="issued"),
        dict(frame=2, draw=3, execution=2, mod=True, outcome="skipped"),
        dict(frame=2, draw=4, execution=2, mod=False, outcome="skipped"),
        dict(frame=2, draw=5, execution=3, mod=False, outcome="issued"),
        dict(frame=3, draw=6, execution=4, mod=False, outcome="issued"),
        dict(frame=3, draw=7, execution=5, mod=False, outcome="issued"),
        dict(frame=3, draw=8, execution=6, mod=False, outcome="skipped"),
        dict(frame=3, draw=9, execution=7, mod=False, outcome="issued"),
        dict(frame=3, draw=10, execution=8, mod=False, outcome="issued"),
    ]
    (source / "commands.jsonl").write_text(
        "".join(json.dumps(dict(version=1, count=0, **link)) + "\n" for link in links), encoding="utf-8")
    mods = root / "Mods"
    shutil.copyfile(Path(capture.__file__).parent / "case/Mods/harness.ini", mods / "harness.ini")
    (mods / "mesh.ini").write_text("""[TextureOverridePart]
hash = abcd1234
match_first_index = 3
handling = skip
drawindexed = 3, 0, 0

[TextureOverrideCoords]
fingerprint = bf1:texcoord:1:8:4:34:4:642085842618763c6e6c08ea45faf4d6c4d7717f0274d3e192b0bf20efd30e7e
handling = skip

[ShaderRegexOldLayout]
shader_model = ps_5_0
dx12_match_registers = b2 t0
dx12_match_cb2_size = 16
handling = skip

[ShaderRegexOtherLayout]
shader_model = ps_5_0
dx12_match_registers = b2 t3
dx12_match_cb2_size = 16
handling = skip
""", encoding="utf-8")

    scene = capture.build_scene(source, 2, 2, shader_info=shader_info)
    capture.attach_buffers(scene, [source])
    replay = capture.run_analysis(root, scene, capture_pipelines=True)
    capture.compare(source, replay.directory, frame=2, count=2, strict_mods=True, shader_info=shader_info)
    calls = capture.read_log(replay.directory, None, count=2)
    executions = capture.read_executions(replay.directory, calls)
    draw = next(call for call in calls if not call.mod and "ps" in call.shaders and not call.skipped)
    misses = [event for event in executions[draw.key].events if event.result == "cb_size_mismatch"]
    assert len(misses) == 1 and misses[0].section.endswith("OldLayout"), misses
    assert misses[0].text == f"ps {draw.shaders['ps']} dx12_match_cb2_size expected 16, actual 20", misses
    pipelines = capture.PipelineCapture.load(replay.directory)
    original = capture.build_scene(replay.directory, count=2, pipelines=pipelines)
    capture.attach_buffers(original, [source])
    saved = root / "captured.json"
    original.write(saved)
    with capture.replay_directory(analysis=True) as second:
        shutil.copytree(mods, second / "Mods", dirs_exist_ok=True)
        native = capture.run_analysis(second, capture.ReplayScene.load(saved))
        capture.compare(replay.directory, native.directory, count=2, strict_commands=True, pipelines=True)
    print("capture replay: OK")

with capture.replay_directory(analysis=True) as root:
    shutil.copyfile(Path(capture.__file__).parent / "case/game-targets.hlsl", root / "Mods/read.hlsl")
    (root / "Mods/targets.ini").write_text("""[ShaderRegexTarget]
shader_model = vs_5_0
if first_index == 0
    ResourceColor = copy_desc o0
    ResourceDepth = copy_desc od
    clear = ResourceDepth 1 0
else
    run = CustomShaderRead
endif
if first_index != 9
    run = CustomShaderDepth
endif

[ResourceColor]
type = Texture2D
bind_flags = render_target shader_resource

[ResourceOther]
type = Texture2D
bind_flags = render_target

[ResourceDepth]
type = Texture2D
bind_flags = shader_resource depth_stencil

[CustomShaderRead]
ps = read.hlsl
depth_enable = false
od = null
if first_index == 9 || first_index == 12
    ResourceOther = copy_desc o0
    o0 = ResourceOther
else
    o0 = ResourceColor
endif
if first_index == 12
    ps-t0 = ResourceColor
else
    ps-t0 = ResourceDepth
endif
drawindexed = 3, 0, 0
ps-t0 = null

[CustomShaderDepth]
depth_enable = true
depth_write_mask = all
o0 = ResourceColor
od = ResourceDepth
drawindexed = 3, 0, 0
""")
    # Only the first two lists share the game's writable depth surface.
    calls = [dict(draw=i + 1, list=i, shaders=dict(vs=1, ps=2), op="DrawIndexedInstanced",
                  args=[3, 1, 3 * i, 0, 0], ib=0, views=[0, 1 if i < 2 else 2]) for i in range(3)]
    depth = dict(width=64, height=64, format=45, depth=True)
    # A repeated read under another game depth surface breaks the ordering with the last list.
    switched = [calls[0], dict(calls[1], list=0), dict(calls[2], list=0, args=[3, 1, 9, 0, 0]), dict(calls[1], draw=4)]
    frames = [dict(number=0, calls=calls), dict(number=1, calls=calls[:2]), dict(number=2, calls=switched)]
    # Lighting samples the GBuffer on a second list with the same color and read-only depth.
    gbuffer = dict(calls[0], views=[3, 4])
    lighting = dict(calls[1], views=[3, 5, 6])
    frames.append(dict(number=3, calls=[gbuffer, lighting, dict(lighting, draw=3, args=[3, 1, 12, 0, 0])]))
    frames.append(dict(number=4, calls=[gbuffer, dict(lighting, views=[7, 5, 6])]))
    scene_color = dict(width=64, height=64, format=10, target=True)
    scene = capture.ReplayScene(dict(version=1, frames=frames, shaders=[],
        resources=[dict(bytes=48, index=2, hash=0xabcd1234, bias=0), dict(width=64, height=64, format=28, target=True), depth, depth,
                   scene_color, dict(depth, format=20), scene_color],
        views=[dict(role="o", slot=0, resource=1), dict(role="oD", slot=0, resource=2), dict(role="oD", slot=0, resource=3),
               dict(role="o", slot=0, resource=4), dict(role="oD", slot=0, resource=5),
               dict(role="oD", slot=0, resource=5, read_only=True), dict(role="ps-t", slot=0, resource=5),
               dict(role="o", slot=0, resource=6)]))
    result = capture.run_analysis(root, scene, debug=True)
    recorded = capture.read_log(result.directory, None, count=len(frames))
    shared = [True, False, True, True, False]
    # The rejected third list must not poison a newly declared attachment next frame.
    expected = [shared + [False], shared, shared + [True, False, False], shared + [True, True, False], [True, False, False]]
    for frame, sequence in enumerate(expected, 1):
        actual = [call.mod for call in recorded if call.frame == frame]
        assert actual == sequence, (frame, actual, sequence)
    print("split targets: OK")

with capture.replay_directory(analysis=True) as root:
    (root / "Mods/engine.ini").write_text("""[ShaderRegexEngine]
shader_model = vs_5_0
run = PassWrite
run = PassFail
run = PassRead

[ResourceTransient]
lifetime = draw
type = Texture2D
bind_flags = shader_resource render_target

[ResourceHistory]
lifetime = history
type = Texture2D

[PassWrite]
match = first_index == 0
writes = ResourceTransient
ResourceTransient = copy o0

[PassFail]
match = first_index == 3
camera = 1
writes = ResourceTransient
previous = ResourceHistory
ResourceTransient = copy o0

[PassRead]
reads = ResourceTransient
if ResourceTransient->bound
    drawindexed = 3, 6, 0
endif
""")
    calls = [dict(draw=i + 1, list=0, shaders=dict(vs=1, ps=2), op="DrawIndexedInstanced",
                  args=[3, 1, 3 * i, 0, 0], ib=0, views=[0]) for i in range(2)]
    scene = capture.ReplayScene(dict(version=1, frames=[dict(number=0, calls=calls)], shaders=[],
        resources=[dict(bytes=48, index=2, hash=0xabcd1234, bias=0), dict(width=64, height=64, format=28, target=True)],
        views=[dict(role="o", slot=0, resource=1)]))
    result = capture.run_analysis(root, scene, debug=True)
    recorded = capture.read_log(result.directory, None, count=1)
    # The second writer has no history. It cannot publish the preceding draw's cached texture.
    assert [(call.mod, call.args[2]) for call in recorded] == [(True, 6), (False, 0), (False, 3)]
    print("managed draw lifetime: OK")


def replay_cloth_graph(root: Path, *, cycle: bool):
    (root / "Mods/cloth.ini").write_text("""namespace = Cloth
[CommandListSubmit]
drawindexed = 3, 0, 0

[ShaderRegexCloth]
shader_model = vs_5_0
run = CommandListSubmit
""")
    dependency = "after.PassCapture = PassFinish" if cycle else ""
    (root / "Mods/patch.ini").write_text(rf"""namespace = Patch
[CompatibilityCloth]
target = CommandList\Cloth\Submit
api = d3d12
signature = bb3efe9e629ad107
replace = ScopeCloth

[ScopeCloth]
run = RenderGraphCloth

[RenderGraphCloth]
passes = PassFinish, PassComposite, PassCapture
after.PassFinish = PassComposite
{dependency}
fallback.PassComposite = PassSimple

[BindingsScene]
color = o0
depth = od
light_depth = ps-t1

[ResourceScene]
lifetime = draw
type = Texture2D
bind_flags = shader_resource

[PassCapture]
match = api == d3d12 && available(game_color_copy) && scene.depth->is_depth && scene.light_depth->is_depth
writes = ResourceScene
ResourceScene = copy scene.color

[ScopeUnbind]
scene.color = null

[PassComposite]
reads = ResourceScene
run = ScopeUnbind
if scene.color->bound && pass == PassComposite && ResourceScene->channels == 4
    drawindexed = 3, 6, 0
endif

[PassSimple]
run = CommandList\Cloth\Submit

[PassFinish]
drawindexed = 3, 9, 0
""")
    # The light pass samples R32_FLOAT_X8X24 or R24_UNORM_X8. A color R32_FLOAT must take the fallback.
    calls = [dict(draw=i + 1, list=0, shaders=dict(vs=1, ps=2), op="DrawIndexedInstanced",
                  args=[3, 1, 3 * i, 0, 0], ib=0, views=[0, 1, 2 + i]) for i in range(3)]
    depth = dict(width=64, height=64, format=45, depth=True)
    scene = capture.ReplayScene(dict(version=1, frames=[dict(number=0, calls=calls)], shaders=[],
        resources=[dict(bytes=48, index=2, hash=0xabcd1234, bias=0), dict(width=64, height=64, format=28, target=True),
                   depth, dict(depth, format=20), depth, dict(width=64, height=64, format=41)],
        views=[dict(role="o", slot=0, resource=1), dict(role="oD", slot=0, resource=2),
               *(dict(role="ps-t", slot=1, resource=i) for i in (3, 4, 5))]))
    result = capture.run_analysis(root, scene, debug=True)
    recorded = capture.read_log(result.directory, None, count=1)
    if cycle:
        commands = (result.directory / "commands.jsonl").read_text(encoding="utf-8")
        executions = {row["execution"] for row in map(json.loads, commands.splitlines()) if "execution" in row}
        evidence = (result.directory / "compatibility.jsonl").read_text(encoding="utf-8")
        legacy = list(map(json.loads, evidence.splitlines()))
        assert legacy and {row["execution"] for row in legacy} == executions
        assert all(row["target"] == r"commandlist\cloth\submit" and not row["split"]
                   and row["signature"] == "bb3efe9e629ad107" for row in legacy), legacy
    return [(call.mod, call.args[2]) for call in recorded]


with capture.replay_directory(analysis=True) as root:
    actual = replay_cloth_graph(root, cycle=False)
    assert actual == [(True, 6), (True, 9), (False, 0), (True, 6), (True, 9), (False, 3),
                      (True, 0), (True, 9), (False, 6)], actual

with capture.replay_directory(analysis=True) as root:
    actual = replay_cloth_graph(root, cycle=True)
    assert actual == [(True, 0), (False, 0), (True, 0), (False, 3), (True, 0), (False, 6)], actual

print("render graph fallback: OK")

with capture.replay_directory(analysis=True) as root:
    library = Path(__file__).resolve().parents[5] / "docs/ini-language-extensions/engine/library"
    shutil.copytree(library, root / "Mods/Effects")
    (root / "Mods/fixture.ini").write_text(r"""[ShaderRegexTest]
shader_model = vs_5_0
run = ScopeAlpha
run = ScopeCoverage

[ScopeAlpha]
submit = CommandListBlend
fallback_submit = CommandListBase
run = RenderGraph\XXMIEffects\Alpha

[ScopeCoverage]
submit = CommandListMasked
fallback_submit = CommandListBase
ps-t118 = ResourceMask
run = RenderGraph\XXMIEffects\ReverseZCoverage

[ResourceMask]
type = Texture2D
width = 64
height = 64
mips = 1
msaa = 1
array = 1
format = R8G8B8A8_UNORM
bind_flags = shader_resource

[CommandListBlend]
drawindexed = 3, 3, 0
[CommandListMasked]
drawindexed = 3, 6, 0
[CommandListBase]
drawindexed = 3, 9, 0
""")
    calls = [dict(draw=i + 1, list=0, shaders=dict(vs=1, ps=2), op="DrawIndexedInstanced",
                  args=[3, 1, 0, 0, 0], ib=0, views=views)
             for i, views in enumerate([[0, 1], [0, 1, 2, 3, 4], [0, 5, 2, 3, 4]])]
    color = dict(width=64, height=64, format=28, target=True)
    scene = capture.ReplayScene(dict(version=1, frames=[dict(number=0, calls=calls)], shaders=[],
        resources=[dict(bytes=48, index=2, hash=0xabcd1234, bias=0), color, dict(width=64, height=64, format=45, depth=True),
                   dict(color, format=24), color, dict(color, format=91)],
        views=[dict(role="o", slot=0, resource=1), dict(role="oD", slot=0, resource=2),
               dict(role="o", slot=1, resource=3), dict(role="o", slot=2, resource=4), dict(role="o", slot=3, resource=5),
               dict(role="oD", slot=0, resource=2, read_only=True)]))
    result = capture.run_analysis(root, scene, debug=True)
    recorded = capture.read_log(result.directory, None, count=1)
    # Alpha on the single target, coverage and fabric only on the writable GBuffer.
    actual = [call.args[2] for call in recorded if call.mod and not call.skipped]
    assert actual == [3, 9, 9, 6, 6, 9, 9], actual
    print("transparency library: OK")
