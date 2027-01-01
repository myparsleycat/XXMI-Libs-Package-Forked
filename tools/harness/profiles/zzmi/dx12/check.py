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
""", encoding="utf-8")

    scene = capture.build_scene(source, 2, 2, shader_info=shader_info)
    capture.attach_buffers(scene, [source])
    replay = capture.run_analysis(root, scene, capture_pipelines=True)
    capture.compare(source, replay.directory, frame=2, count=2, strict_mods=True, shader_info=shader_info)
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
