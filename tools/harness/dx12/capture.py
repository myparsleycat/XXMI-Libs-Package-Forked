"""Replay D3D12 Desktop Frame Analysis with generated or captured pipelines."""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from collections import Counter, defaultdict
from contextlib import contextmanager
from dataclasses import asdict, dataclass, field
from itertools import pairwise
from pathlib import Path


ARGUMENTS = {
    "DrawIndexedInstanced": ("IndexCountPerInstance", "InstanceCount", "StartIndexLocation",
                             "BaseVertexLocation", "StartInstanceLocation"),
    "DrawInstanced": ("VertexCountPerInstance", "InstanceCount", "StartVertexLocation", "StartInstanceLocation"),
    "Dispatch": ("ThreadGroupCountX", "ThreadGroupCountY", "ThreadGroupCountZ"),
}
INDIRECT = {name + "Indirect" for name in ARGUMENTS}
STAGES = ("vs", "hs", "ds", "gs", "ps", "cs")


@dataclass
class ShaderLayout:
    format: str
    constants: dict[int, int] = field(default_factory=dict)
    samplers: dict[int, int] = field(default_factory=dict)
    buffers: dict[str, int] = field(default_factory=dict)
    images: dict[str, int] = field(default_factory=dict)


@dataclass
class PipelineCapture:
    pipelines: list[dict]
    blobs: dict[str, dict]
    shaders: dict[str, dict]
    draws: dict[tuple[int, int], dict]
    binary: bytes

    @classmethod
    def load(cls, directory):
        manifest = directory / "pipelines.json"
        if manifest.stat().st_size > 64 << 20:
            raise ValueError("oversized pipeline manifest")
        data = json.loads(manifest.read_bytes())
        if data["version"] != 1 or len(data["pipelines"]) > 4096 or len(data["draws"]) > 50000:
            raise ValueError("unsupported pipeline capture")
        draws = {}
        for row in data["draws"]:
            key = row["frame"], row["draw"]
            if key in draws or not 0 <= row["pipeline"] < len(data["pipelines"]):
                raise ValueError(f"invalid pipeline record at {key}")
            draws[key] = row
        return cls(data["pipelines"], data["blobs"], data["shaders"], draws,
                   read_bytecode(directory / "pipelines.bin"))

    def draw(self, call):
        row = self.draws.get(call.key)
        if not row or self.pipelines[row["pipeline"]]["shaders"] != call.shaders:
            raise ValueError(f"missing or mismatched original pipeline at frame {call.frame} draw {call.draw}")
        return row

    def state(self, call):
        row = self.draw(call)
        return (self.pipelines[row["pipeline"]], row.get("topology"), row.get("strides"),
                row.get("index") if call.name.startswith("DrawIndexed") else None, row.get("constants"))

    def blob(self, key):
        blob = self.blobs[key]
        offset, size = blob["offset"], blob["bytes"]
        if offset < 0 or size <= 0 or offset + size > len(self.binary):
            raise ValueError(f"invalid pipeline blob {key}")
        return memoryview(self.binary)[offset:offset + size]


def read_bytecode(path):
    if path.is_symlink() or not path.is_file() or not 0 < path.stat().st_size <= 512 << 20:
        raise ValueError(f"missing or oversized pipeline data: {path}")
    return path.read_bytes()


@dataclass
class ReplayScene:
    data: dict
    bytecode: bytes = b""
    buffers: dict[int, bytes] = field(default_factory=dict)

    @classmethod
    def load(cls, path):
        if not path.is_file() or path.stat().st_size > 64 << 20:
            raise ValueError(f"missing or oversized replay scene: {path}")
        data = json.loads(path.read_bytes())
        result = cls(data, read_bytecode(Path(f"{path}.pso")) if data["version"] == 2 else b"")
        sizes = {i: r["bytes"] for i, r in enumerate(data["resources"]) if r.get("captured")}
        if sizes:
            sidecar = Path(f"{path}.buf")
            if (any(not 0 < size <= 256 << 20 for size in sizes.values()) or sum(sizes.values()) > 768 << 20
                    or sidecar.is_symlink() or not sidecar.is_file() or sidecar.stat().st_size != sum(sizes.values())):
                raise ValueError(f"missing or invalid replay buffers: {sidecar}")
            with sidecar.open("rb") as stream:
                result.buffers = {i: stream.read(size) for i, size in sizes.items()}
        return result

    def write(self, path):
        created = []
        try:
            payloads = tuple(self.buffers[i] for i in sorted(self.buffers))
            for suffix, blocks in ((".pso", (self.bytecode,) if self.bytecode else ()), (".buf", payloads)):
                if blocks:
                    sidecar = Path(f"{path}{suffix}")
                    with sidecar.open("xb") as out:
                        created.append(sidecar)
                        out.writelines(blocks)
            with path.open("x", encoding="utf-8") as out:
                created.append(path)
                json.dump(self.data, out, separators=(",", ":"))
        except BaseException:
            for file in reversed(created):
                file.unlink(missing_ok=True)
            raise


def shader_layouts(directory, shader_info=None, pipelines=None):
    layouts = {}

    def add(stage, h, fmt, record):
        if not record.get("resources_known"):
            return
        if stage not in STAGES or fmt not in ("DXIL", "DXBC"):
            raise ValueError(f"unsupported shader {stage} {fmt}")
        layout = ShaderLayout(fmt)
        for r in record.get("resources", ()):
            if r["space"]:
                raise ValueError(f"shader {h}: nonzero register space")
            slot, kind = r["slot"], r["kind"]
            if kind == 0:
                layout.constants[slot] = r["bytes"]
            elif kind == 1:
                layout.samplers[slot] = r.get("sampler_mode", 1)
            else:
                name = f"{stage}-{'u' if kind == 5 else 't'}{slot}"
                if r["dimension"] == 1:
                    layout.buffers[name] = r["bytes"]
                else:
                    layout.images[name] = r["dimension"]
        if layouts.setdefault((stage, h), layout) != layout:
            raise ValueError(f"conflicting shader records for {stage} {h}")

    if pipelines:
        for h, record in pipelines.shaders.items():
            add(record["stage"], h, record["format"], record)
    if shader_info:
        with shader_info.open(encoding="utf-8-sig") as rows:
            for line in rows:
                row = json.loads(line)
                add(row["stage"], row["hash"].lower(), row["format"].upper(), row)
    for path in directory.glob("shader-*.sfc"):
        record = json.loads(path.read_bytes())
        if record["version"] != 1:
            raise ValueError(f"unsupported shader record: {path.name}")
        features = record["features"]
        add(STAGES[features["stage"]], f"{record['hash']:016x}", ("DXBC", "DXIL")[features["format"]], features)
    return layouts


@dataclass
class Call:
    frame: int
    draw: int
    name: str
    args: list[int]
    command_list: str
    mod: bool
    skipped: bool
    shaders: dict[str, str] = field(default_factory=dict)
    hashes: dict[str, int] = field(default_factory=dict)
    skin: dict[str, str] = field(default_factory=dict)
    images: dict[str, tuple[int, int, int, int]] = field(default_factory=dict)
    static_images: set[str] = field(default_factory=set)
    views: list[dict] = field(default_factory=list)
    partial: bool = False
    blended: bool = False
    fallback: bool = False

    @property
    def key(self):
        return self.frame, self.draw

    def skin_hash(self, slot):
        value = (self.skin.get("original_position_hash", self.skin.get("virtual_position_hash"))
                 if slot == "cs-t0" else self.skin.get("virtual_blend_hash"))
        return int(value or "0", 16)


def parse_call(frame, draw, text):
    body, sep, command_list = text.rpartition(" list=")
    if not sep or not command_list.startswith("0x"):
        raise ValueError(f"draw {draw}: missing command list")
    mod = body.startswith("mod ")
    skipped = body.endswith(" skipped")
    body = body.removeprefix("mod ").removesuffix(" skipped")
    if body in INDIRECT:
        return Call(frame, draw, body, [], command_list, mod, skipped)
    name, sep, values = body.partition("(")
    if not sep or not values.endswith(")") or name not in ARGUMENTS:
        raise ValueError(f"draw {draw}: unsupported call {body}")
    fields = [pair.strip().split(":") for pair in values[:-1].split(",")]
    if tuple(k for k, v in fields) != ARGUMENTS[name]:
        raise ValueError(f"draw {draw}: unexpected arguments for {name}")
    return Call(frame, draw, name, [int(v) for k, v in fields], command_list, mod, skipped)


def read_log(directory, frame, count=1):
    if count is not None and not 1 <= count <= 60:
        raise ValueError("select 1 to 60 consecutive frames")
    calls = []
    current = None
    previous_frame, previous_draw = None, 0
    with (directory / "log.txt").open(encoding="utf-8-sig", errors="replace") as log:
        if log.readline().strip() != "D3D12: commands in recording order":
            raise ValueError("expected a D3D12 Frame Analysis log")
        for line in log:
            if line[0].isdigit():
                prefix, _, body = line.strip().partition(" ")
                number, _, draw = prefix.rpartition(".")
                if not draw.isdecimal():
                    continue
                number = int(number or 0)
                if frame is None:
                    frame = number
                if count is not None and number >= frame + count:
                    break
                draw = int(draw)
                if number == previous_frame:
                    if draw != previous_draw + 1:
                        raise ValueError(f"frame {number}: nonconsecutive draw {draw}")
                elif previous_frame is not None and number != previous_frame + 1:
                    raise ValueError(f"missing frame after {previous_frame}")
                elif draw not in (1, previous_draw + 1):
                    raise ValueError(f"frame {number}: invalid first draw {draw}")
                previous_frame, previous_draw = number, draw
                if number < frame:
                    continue
                current = parse_call(number, draw, body)
                calls.append(current)
            elif current and line.startswith("       ") and line.strip():
                parts = line.split()
                key, _, value = parts[0].partition("=")
                if key in STAGES:
                    current.shaders.update(item.split("=") for item in parts[0].split("-"))
                elif key == "skinning":
                    current.skin = dict(item.split("=", 1) for item in parts[1:])
                elif key == "ib" or key.startswith("vb") or "-t" in key:
                    current.hashes[key] = int(value, 16)
                    if "-t" in key and len(parts) >= 3 and parts[2].startswith("format="):
                        width, height = parts[1].split("x")
                        mips = int(parts[3][5:]) if len(parts) > 3 and parts[3].startswith("mips=") else 1
                        current.images[key] = (int(width), int(height), int(parts[2][7:]), mips)
                        if "(hash of the description alone)" not in line:
                            current.static_images.add(key)
    if not calls or calls[0].frame != frame or (count is not None and calls[-1].frame != frame + count - 1):
        raise ValueError(f"no complete range of {count} frames starting at {frame}")
    return calls


def read_passes(directory, calls):
    views = {}
    index = 0
    # Delta encoding spans frame boundaries, including mod draws.
    active = []
    with (directory / "passes.jsonl").open(encoding="utf-8") as rows:
        if json.loads(rows.readline()) != {"version": 1}:
            raise ValueError("unsupported pass metadata version")
        for line in rows:
            row = json.loads(line)
            if "slot" in row:
                views[row["id"]] = row
            elif "draw" in row:
                if row["frame"] > calls[-1].frame:
                    break
                if "views" in row:
                    active = [views[i] for i in row["views"]]
                if row["frame"] >= calls[0].frame:
                    if index >= len(calls) or calls[index].key != (row["frame"], row["draw"]):
                        raise ValueError("out-of-order pass metadata")
                    call = calls[index]
                    call.views = active
                    call.blended = row.get("blended", False)
                    call.partial = row.get("partial", False)
                    call.fallback = row.get("fallback", False)
                    index += 1
    if index != len(calls):
        missing = calls[index]
        raise ValueError(f"missing pass metadata at frame {missing.frame} draw {missing.draw} "
                         f"({len(calls)} log calls, {index} pass records)")


def read_bindings(directory, calls):
    path = directory / "bindings.jsonl"
    bindings = {}
    layouts = {}
    if path.exists():
        with path.open(encoding="utf-8") as rows:
            for line in rows:
                row = json.loads(line)
                if row["version"] != 1:
                    raise ValueError("unsupported binding metadata version")
                if "elements" in row:
                    layouts[row["layout"]] = row["elements"]
                elif calls[0].frame <= row["frame"] <= calls[-1].frame:
                    if "layout" in row:
                        row["elements"] = layouts[row["layout"]]
                    bindings[row["frame"], row["draw"], row["slot"]] = row
    return bindings


@dataclass(frozen=True)
class VertexInput:
    slot: int
    semantic: str
    format: int
    offset: int


@dataclass(frozen=True)
class BufferDump:
    data: bytes
    stride: int
    attributes: tuple[VertexInput, ...] = ()


def vertex_inputs(elements):
    formats = {"R32G32B32A32_FLOAT": 2, "R32G32B32_FLOAT": 6, "R32G32_FLOAT": 16,
               "R16G16_FLOAT": 34, "R32_FLOAT": 41}
    inputs = {}
    for e in elements:
        semantic = e["semantic"].upper()
        if e["class"] != "per-vertex" or e["index"] or e["format"] not in formats:
            continue
        fmt = formats[e["format"]]
        if ((semantic == "POSITION" and fmt == 6) or (semantic == "TEXCOORD" and fmt in (16, 34, 41))
                or (semantic == "COLOR" and fmt == 2)):
            inputs[semantic] = VertexInput(e["slot"], semantic, fmt, e["offset"])
    # Some depth passes expose only COLOR0 of the texture coordinate stream.
    coord = inputs.get("TEXCOORD", inputs.get("COLOR"))
    position = inputs.get("POSITION")
    if position and coord and position.slot == coord.slot:
        return (position,)
    return tuple(a for a in (position, coord) if a)


def buffer_name(call, slot, value=0):
    prefix = (f"{call.frame}." if call.frame else "") + f"{call.draw:06}-"
    suffix = "".join(f"-{stage}={h}" for stage, h in call.shaders.items())
    return prefix + slot + (f"={value:08x}" if value else "") + suffix + ".buf"


def buffer_dumps(directory, wanted):
    calls = read_log(directory, frame=None, count=None)
    bindings = read_bindings(directory, calls)
    files = {p.name: p for p in directory.glob("*.buf") if p.is_file() and not p.is_symlink()}
    for call in calls:
        if call.mod:
            continue
        for slot, h in call.hashes.items():
            skin = slot in ("cs-t0", "cs-t1")
            key = slot, call.skin_hash(slot) if skin else h
            if key not in wanted:
                continue
            path = files.get(buffer_name(call, slot, h))
            if not path:
                continue
            size = path.stat().st_size
            if not 4 <= size <= 256 << 20:
                raise ValueError(f"unsupported buffer size in {path}")
            attributes = ()
            if skin:
                vertices = int(call.skin["vertex_count"])
                if vertices <= 0 or size % vertices:
                    raise ValueError(f"invalid skin buffer size in {path}")
                stride = size // vertices
            else:
                row = bindings.get((*call.key, slot))
                if not row or row["source_offset"] or row["dump_offset"] or row["bytes"] != size:
                    raise ValueError(f"expected full buffer binding metadata for {path}")
                if slot == "ib":
                    stride = {"R16_UINT": 2, "R32_UINT": 4}[row["format"]]
                else:
                    stride = row["stride"]
                    attributes = vertex_inputs(row.get("elements", ()))
            yield key, BufferDump(path.read_bytes(), stride, attributes)


def attach_buffers(replay, directories):
    if not directories:
        return
    scene = replay.data
    resources, views = scene["resources"], scene["views"]
    changing = {copy["dest"] for frame in scene["frames"] for copy in frame.get("copies", ())}
    targets = defaultdict(list)
    for i, desc in enumerate(resources):
        if desc.get("index") and desc.get("hash"):
            targets["ib", desc["hash"]].append((i, None))
    for j, view in enumerate(views):
        i = view["resource"]
        if i is None or i in changing or view["role"] not in ("vb", "cs-t") or "bytes" not in view:
            continue
        if view["role"] == "cs-t" and view["slot"] not in (0, 1):
            continue
        desc = resources[i]
        if desc.get("hash") and not desc.get("uav") and not view["offset"] and view["bytes"] == desc["bytes"]:
            targets[f"{view['role']}{view['slot']}", desc["hash"]].append((i, j))
    buffers, attributes = {}, {}
    for directory in directories:
        for key, dump in buffer_dumps(directory, targets):
            for i, j in targets[key]:
                desc = resources[i]
                if j is None:
                    if desc["index"] != dump.stride or desc["bytes"] - 4 > len(dump.data):
                        raise ValueError(f"incompatible index buffer {key[1]:08x}")
                    desc["bytes"] = len(dump.data)
                else:
                    view = views[j]
                    if len(dump.data) != view["bytes"] or (view["role"] == "cs-t" and view["stride"] != dump.stride):
                        raise ValueError(f"incompatible buffer for {key[0]}={key[1]:08x}")
                    if scene["version"] == 2 and view["stride"] != dump.stride:
                        raise ValueError(f"captured stride differs for {key[0]}={key[1]:08x}")
                    view["stride"] = dump.stride
                    if dump.attributes and scene["version"] == 1:
                        attributes[j] = dump.attributes
                if buffers.setdefault(i, dump) != dump or (i in replay.buffers and replay.buffers[i] != dump.data):
                    raise ValueError(f"conflicting captures for {key[0]}={key[1]:08x}")
                desc["captured"] = True
    if not buffers:
        raise ValueError("no captured buffers match the scene")
    signatures = {}
    for frame in scene["frames"]:
        for cmd in frame["calls"]:
            for j in cmd["views"]:
                if j in attributes:
                    vs = cmd["shaders"]["vs"]
                    inputs = [a for a in attributes[j] if cmd["inputs"] & (1 << a.slot)]
                    signature = tuple((a.slot, a.semantic) for a in inputs)
                    if signatures.setdefault(vs, signature) != signature:
                        raise ValueError(f"conflicting vertex inputs for scene shader {vs}")
                    cmd["attributes"] = [asdict(a) for a in inputs]
    # Keep the same shader for other draws without assuming their streams have the captured offsets.
    for frame in scene["frames"]:
        for cmd in frame["calls"]:
            signature = signatures.get(cmd["shaders"].get("vs"))
            if signature and "attributes" not in cmd:
                cmd["attributes"] = [asdict(VertexInput(slot, name, 41, 0)) for slot, name in signature]
    replay.buffers.update((i, dump.data) for i, dump in buffers.items())
    print(f"Captured buffers: {len(buffers)}, {sum(len(d.data) for d in buffers.values())} bytes", flush=True)


def slot_parts(slot):
    if slot in ("skin", "oD"):
        return slot, 0
    role = slot.rstrip("0123456789")
    return role, int(slot[len(role):])


def complete_shader_views(frames, views, declarations):
    # A shader keeps its declarations when a draw leaves an SRV or UAV unbound.
    bindings = [("cs-u" if v["role"] == "skin" else v["role"], v["slot"]) for v in views]
    layouts = defaultdict(dict)
    for frame in frames:
        for call in frame["calls"]:
            for index in call["views"]:
                role, slot = bindings[index]
                if role.endswith(("-t", "-u")):
                    shader = call["shaders"][role[:2]]
                    layouts[shader].setdefault((role, slot), index)

    for shader, layout in declarations.items():
        for name in sorted(layout.images.keys() | layout.buffers.keys()):
            role, slot = slot_parts(name)
            if (role, slot) in layouts[shader]:
                continue
            layouts[shader][role, slot] = len(views)
            stride = layout.buffers.get(name)
            views.append(dict(resource=None, role=role, slot=slot, stride=0 if stride is None else stride or 4,
                              raw=stride == 0, format=28 if stride is None else 0, dimension=layout.images.get(name, 4)))
    ordered = {shader: sorted(layout.items()) for shader, layout in layouts.items()}
    unbound = {}
    for frame in frames:
        for call in frame["calls"]:
            slots, bound = [], {}
            for index in call["views"]:
                role, slot = bindings[index]
                if role.endswith(("-t", "-u")):
                    bound[role, slot] = index
                else:
                    slots.append(index)
            for shader in call["shaders"].values():
                for (role, slot), example in ordered.get(shader, ()):
                    index = bound.get((role, slot))
                    if index is None:
                        if views[example]["resource"] is None:
                            index = example
                        elif example in unbound:
                            index = unbound[example]
                        else:
                            view = views[example]
                            index = unbound[example] = len(views)
                            views.append(dict(resource=None, role=role, slot=slot,
                                              stride=view.get("stride", 0), format=view.get("format", 0),
                                              dimension=view.get("dimension", 4), raw=view.get("raw", False)))
                    slots.append(index)
            call["views"] = slots


def build_scene(directory, frame=None, count=1, *, shader_info=None, pipelines=None):
    calls = read_log(directory, frame, count)
    read_passes(directory, calls)
    bindings = read_bindings(directory, calls)
    layouts = shader_layouts(directory, shader_info, pipelines)
    resources, views, frames = [], [], []
    constants = {}
    constant_ids = {}
    constant_files = {p.name: p for p in directory.glob("*-cb*.buf") if p.is_file() and not p.is_symlink()} if pipelines else {}
    resource_ids, view_ids, shader_ids, lists = {}, {}, {}, {}
    image_hashes = defaultdict(set)
    description_hashes = defaultdict(set)
    buffer_hashes = defaultdict(list)
    inputs = defaultdict(int)
    strides = {}
    stats = Counter()
    for call in calls:
        if call.mod:
            continue
        for v in call.views:
            if v["slot"].startswith("vb"):
                slot = int(v["slot"][2:])
                if not 0 <= slot < 32:
                    raise ValueError(f"draw {call.draw}: invalid input slot {slot}")
                inputs[call.shaders.get("vs")] |= 1 << slot
            if call.skin and v["slot"] == "skin":
                strides[v["resource"]] = int(call.skin["vertex_stride"])

    for call in calls:
        if call.mod:
            stats["mod_calls"] += 1
            continue
        if not frames or frames[-1]["number"] != call.frame:
            frames.append(dict(number=call.frame, calls=[]))
        command = dict(draw=call.draw, op=call.name, args=call.args, views=[],
                       shaders={stage: shader_ids.setdefault((stage, h), len(shader_ids) + 1)
                                for stage, h in call.shaders.items()},
                       list=lists.setdefault(call.command_list, len(lists)))
        native = pipelines.draw(call) if pipelines else None
        if native:
            command["pipeline"] = native["pipeline"]
            for name in ("topology", "constants"):
                if name in native:
                    command[name] = native[name]
        if constant_files:
            for stage, h in call.shaders.items():
                layout = layouts.get((stage, h))
                if not layout:
                    continue
                for slot, declared in layout.constants.items():
                    name = f"{stage}-cb{slot}"
                    path = constant_files.get(buffer_name(call, name))
                    if path is None:
                        continue
                    binding = bindings.get((*call.key, name))
                    if (not binding or binding["kind"] != "cb" or binding["space"] or binding["binding"] != slot
                            or binding["source_offset"] or binding["dump_offset"] or binding["bytes"] != declared
                            or not 0 < declared <= 65536 or declared % 4 or path.stat().st_size != declared):
                        raise ValueError(f"invalid constant buffer binding for {path}")
                    payload = path.read_bytes()
                    if payload not in constant_ids:
                        constant_ids[payload] = len(resources)
                        constants[len(resources)] = payload
                        resources.append(dict(bytes=declared, captured=True, constant=True))
                    command.setdefault("cbvs", []).append([stage, slot, constant_ids[payload]])
                    stats["captured_cbvs"] += 1
        vertex_strides = dict(native.get("strides", ())) if native else {}
        if "vs" in call.shaders:
            command["inputs"] = inputs[call.shaders["vs"]]
        if call.blended:
            command["blended"] = True
        if call.partial:
            stats["partial"] += 1
        if call.name in INDIRECT:
            stats["indirect"] += 1
        if call.name.startswith("DrawIndexed"):
            ib = call.hashes.get("ib", 0)
            binding = bindings.get((call.frame, call.draw, "ib"), {})
            stride = 4 if binding.get("format") == "R32_UINT" or native and native["index"] == 42 else 2
            index_count, _, first, base, _ = call.args or [3, 1, 0, 0, 0]
            bias = max(0, -base)
            if bias > 65532:
                stride = 4
            key = ("ib", ib or call.key, stride, bias)
            if key not in resource_ids:
                resource_ids[key] = len(resources)
                resources.append(dict(bytes=0, hash=ib, index=stride, bias=bias))
            command["ib"] = resource_ids[key]
            buffer = resources[command["ib"]]
            buffer["bytes"] = max(buffer["bytes"], (first + index_count) * stride + 4)

        if call.skin:
            command["vertices"] = int(call.skin["vertex_count"])
            if command["vertices"] <= 0:
                raise ValueError(f"draw {call.draw}: invalid skin vertex count")
        writes = {(v["resource"], v.get("mip"), v.get("layer"), v.get("plane"))
                  for v in call.views if v["slot"].startswith(("o", "cs-u", "ps-u", "skin"))}
        observed = {v["slot"] for v in call.views}
        for v in call.views:
            slot = v["slot"]
            role, index = slot_parts(slot)
            rid = v["resource"]
            image = "width" in v
            if role.endswith("-t") and (rid, v.get("mip"), v.get("layer"), v.get("plane")) in writes:
                stats["overlapping_inputs"] += 1
                continue
            key = (rid, v["mip"], v["layer"], v["plane"]) if image else (rid,)
            if key not in resource_ids:
                resource_ids[key] = len(resources)
                resources.append(dict(width=v["width"], height=v["height"]) if image else dict(bytes=0))
            resource = resource_ids[key]
            desc = resources[resource]
            view = dict(resource=resource, role=role, slot=index)
            if image:
                if v.get("samples", 1) != 1:
                    raise ValueError(f"draw {call.draw}: multisampled images are unsupported")
                view["format"] = v["format"]
                desc.setdefault("format", v["format"])
                if slot in call.images:
                    width, height, _, mips = call.images[slot]
                    if v["mip"]:
                        if v["mip"] >= mips or (max(width >> v["mip"], 1), max(height >> v["mip"], 1)) != (v["width"], v["height"]):
                            raise ValueError(f"draw {call.draw}: inconsistent image mip for {slot}")
                        desc.update(width=width, height=height)
                        view["mip"] = v["mip"]
                    if mips > 1:
                        desc["mips"] = mips
                if slot in call.images and call.hashes[slot]:
                    hashes = image_hashes if slot in call.static_images else description_hashes
                    hashes[resource].add(call.hashes[slot])
                if role == "oD":
                    desc["depth"] = True
                    desc["format"] = v["format"]
                    if v["layer"]:
                        desc["depth_layer"] = v["layer"]
                if role == "o":
                    desc["target"] = True
                    desc["format"] = v["format"]
            else:
                size, offset = v["bytes"], v["offset"]
                desc["bytes"] = max(desc["bytes"], size + offset)
                stride = 4
                buffer_hash = None
                if role == "vb":
                    stride = (vertex_strides[index] if native else
                              bindings.get((call.frame, call.draw, slot), {}).get("stride", strides.get(rid, 4)))
                    if not offset:
                        buffer_hash = call.hashes.get(slot)
                else:
                    name = "cs-u0" if slot == "skin" else slot
                    stage = name[:2]
                    layout = layouts.get((stage, call.shaders.get(stage)))
                    if layout and name in layout.buffers:
                        stride = layout.buffers[name]
                        if not stride:
                            view["raw"] = True
                            stride = 4
                if call.skin and slot in ("skin", "cs-t0", "cs-t1"):
                    stride, remainder = divmod(size, command["vertices"])
                    if remainder or not stride:
                        raise ValueError(f"draw {call.draw}: invalid skin range for {slot}")
                    if slot != "skin":
                        buffer_hash = call.skin_hash(slot)
                if buffer_hash is not None:
                    history = buffer_hashes[resource]
                    if not history or history[-1][1] != buffer_hash:
                        if history and history[-1][0] == len(frames) - 1:
                            raise ValueError(f"draw {call.draw}: buffer hash changes within a frame")
                        history.append((len(frames) - 1, buffer_hash))
                view.update(offset=offset, bytes=size, stride=stride)
            if role in ("cs-u", "ps-u", "skin"):
                desc["uav"] = True
            signature = (v["id"], view.get("stride"), view.get("raw"))
            if signature not in view_ids:
                view_ids[signature] = len(views)
                views.append(view)
            command["views"].append(view_ids[signature])
        # Array and volume SRVs can appear in the text log without a resolvable pass view.
        for slot, (width, height, fmt, mips) in call.images.items():
            if slot in observed:
                continue
            role, index = slot_parts(slot)
            stats["log_only_images"] += 1
            image_hash = call.hashes[slot] if slot in call.static_images else 0
            layout = layouts.get((role[:2], call.shaders.get(role[:2])))
            dimension = layout.images.get(slot, 4) if layout else 4
            signature = (slot, width, height, fmt, mips, dimension, image_hash)
            if signature not in view_ids:
                view_ids[signature] = len(views)
                views.append(dict(resource=len(resources), role=role, slot=index, format=fmt, dimension=dimension))
                resources.append(dict(width=width, height=height, format=fmt, hash=image_hash,
                                      dimension=dimension, mips=mips))
            command["views"].append(view_ids[signature])
        frames[-1]["calls"].append(command)

    # GPU copies publish their hashes on submission, before the next frame is recorded.
    sources = {}
    for dest, history in buffer_hashes.items():
        initial = history[0][1]
        if initial:
            resources[dest]["hash"] = initial
        if len(history) == 1:
            continue
        size = resources[dest]["bytes"]
        for i, (at, value) in enumerate(history):
            if value == history[i - 1][1]:
                continue
            key = size, value
            if key not in sources:
                sources[key] = len(resources)
                resources.append(dict(bytes=size, hash=value))
            frames[at - 1].setdefault("copies", []).append(dict(dest=dest, source=sources[key]))
            stats["buffer_copies"] += 1
    for index, values in description_hashes.items():
        if len(values) == 1 and resources[index].get("target"):
            resources[index]["description_hash"] = next(iter(values))
    for index, values in image_hashes.items():
        desc = resources[index]
        if len(values) == 1 and not (desc.get("uav") or desc.get("depth") or desc.get("target")):
            desc["hash"] = next(iter(values))
        else:
            stats["dynamic_or_conflicting_hashes"] += 1
    if len(frames) != count:
        raise ValueError("a selected frame contains no game calls")
    declarations = {index: layouts[key] for key, index in shader_ids.items() if key in layouts}
    complete_shader_views(frames, views, declarations)
    shaders = [dict(id=index, format=layout.format, constants=sorted(layout.constants.items()),
                    samplers=sorted(layout.samplers.items())) for index, layout in declarations.items()]
    stats["shader_layouts"] = len(shaders)
    stats["shaders"] = len(shader_ids)
    data = dict(version=1, frames=frames, resources=resources, views=views, shaders=shaders, stats=dict(stats))
    if pipelines:
        data.update(version=2, pipelines=pipelines.pipelines, blobs=pipelines.blobs)
        stats["original_pipelines"] = len({cmd["pipeline"] for f in frames for cmd in f["calls"]})
        data["stats"] = dict(stats)
        return ReplayScene(data, pipelines.binary, constants)
    return ReplayScene(data)


@dataclass
class Matches:
    total: int = 0
    matched: int = 0
    first_difference: tuple[int, int] | None = None

    def compare(self, call, expected, actual):
        self.total += 1
        if expected == actual:
            self.matched += 1
        elif self.first_difference is None:
            self.first_difference = call.key


class Identities:
    def __init__(self):
        self.forward = {}
        self.reverse = {}

    def match(self, source, replay):
        return (replay is not None and self.forward.setdefault(source, replay) == replay
                and self.reverse.setdefault(replay, source) == source)


def skin_input(call):
    if call.skin:
        return (call.skin["vertex_count"], call.skin["vertex_stride"], call.skin.get("virtual_vlr_hash"),
                call.skin.get("virtual_blend_hash"), call.skin.get("original_position_hash",
                                                                  call.skin.get("virtual_position_hash")))


@dataclass
class Binding:
    command: str
    slot: str
    result: str
    post: bool


@dataclass(frozen=True, slots=True)
class CommandEvent:
    section: str
    text: str
    result: str
    slot: str
    post: bool
    depth: int
    parent: int


@dataclass
class Execution:
    outcome: str
    remaining: int
    calls: list[tuple[bool, str, list[int]]] = field(default_factory=list)
    bindings: list[Binding] = field(default_factory=list)
    events: list[CommandEvent] = field(default_factory=list)
    regex: list[CommandEvent] = field(default_factory=list)
    assignments: list[tuple[int, str]] = field(default_factory=list)


def read_executions(directory, calls):
    definitions, executions, by_draw = {}, {}, {}
    indexed = {call.key: call for call in calls}
    group = None
    with (directory / "commands.jsonl").open(encoding="utf-8") as rows:
        for line in rows:
            row = json.loads(line)
            if row["version"] != 1:
                raise ValueError("unsupported command metadata version")
            if "id" in row:
                definitions[row["id"]] = row["section"], row["text"]
                continue
            # All draws linked to one execution precede its shared command events.
            if "definition" in row:
                if group is not None:
                    group.remaining -= 1
                    section, text = definitions[row["definition"]]
                    event = CommandEvent(section, text, row.get("result", ""), row.get("slot", ""),
                                         row["post"], row["depth"], row["parent"])
                    group.events.append(event)
                    if text.casefold().startswith("[shaderregex"):
                        group.regex.append(event)
                    if "value" in row:
                        group.assignments.append((len(group.events), row["value"]))
                    if "slot" in row:
                        group.bindings.append(Binding(text, row["slot"], row["result"], row["post"]))
                continue
            if not calls[0].frame <= row["frame"] <= calls[-1].frame:
                group = None
                continue
            key = row["frame"], row["draw"]
            if key not in indexed or key in by_draw:
                raise ValueError(f"invalid command link for draw {key}")
            call = indexed[key]
            group = executions.setdefault(row["execution"], Execution(row["outcome"], row["count"]))
            if call.mod != row["mod"] or group.outcome != row["outcome"] or group.remaining != row["count"]:
                raise ValueError(f"inconsistent command link for draw {key}")
            group.calls.append((call.mod, call.name, call.args))
            by_draw[key] = group
    return by_draw


def mod_positions(calls):
    positions = {}
    frame = None
    for call in calls:
        if call.frame != frame:
            frame, game, ordinal = call.frame, 0, 0
        if call.mod:
            positions[frame - calls[0].frame, game, ordinal] = call
            ordinal += 1
        else:
            game += 1
            ordinal = 0
    return positions


def compare(source, replay, frame=None, replay_frame=None, *, count=1, strict_mods=False, shader_info=None,
            same_scene=False, pipelines=False, strict_commands=False):
    strict_mods = strict_mods or strict_commands
    original = read_log(source, frame, count)
    observed = read_log(replay, replay_frame, count)
    read_passes(source, original)
    read_passes(replay, observed)
    game = [c for c in original if not c.mod]
    recorded = [c for c in observed if not c.mod]
    print(f"game calls {len(game)} -> {len(recorded)}, mod calls "
          f"{len(original) - len(game)} -> {len(observed) - len(recorded)}")
    sizes = Counter(c.frame - original[0].frame for c in game)
    replay_sizes = Counter(c.frame - observed[0].frame for c in recorded)
    if len(sizes) != count or sizes != replay_sizes:
        raise ValueError(f"game calls per frame {list(sizes.values())} -> {list(replay_sizes.values())}")
    traces = all((path / "commands.jsonl").is_file() for path in (source, replay))
    if traces:
        runs = read_executions(source, original)
        reruns = read_executions(replay, observed)
    elif strict_mods:
        raise ValueError("strict mod comparison requires commands.jsonl in both captures")
    metrics = defaultdict(Matches)
    # Mod calls are interleaved with game calls, including in captures without command links.
    left_mods, right_mods = mod_positions(original), mod_positions(observed)
    for key in sorted(left_mods.keys() | right_mods.keys()):
        a, b = left_mods.get(key), right_mods.get(key)
        metrics["mod call at game position"].compare(a or b, a and (a.name, a.args), b and (b.name, b.args))
        if a and b:
            am = {v["slot"]: v for v in a.views if v["slot"].startswith("o")}
            bm = {v["slot"]: v for v in b.views if v["slot"].startswith("o")}
            metrics["mod targets and blend"].compare(a, (a.blended, {k: v["format"] for k, v in am.items()}),
                                                     (b.blended, {k: v["format"] for k, v in bm.items()}))
            metrics["native mod target layout"].compare(
                a, {k: (v["width"], v["height"], v["mip"], v["layer"]) for k, v in am.items()},
                {k: (v["width"], v["height"], v["mip"], v["layer"]) for k, v in bm.items()})
    resources, views, lists = Identities(), Identities(), Identities()
    shaders = defaultdict(Identities)
    expected = PipelineCapture.load(source) if pipelines else None
    actual = PipelineCapture.load(replay) if pipelines else None
    expected_layouts = shader_layouts(source, shader_info, expected)
    actual_layouts = shader_layouts(replay, pipelines=actual) if expected_layouts else {}
    verified = set()
    for a, b in zip(game, recorded):
        if pipelines:
            left, right = expected.state(a), actual.state(b)
            metrics["original pipeline state"].compare(a, left, right)
            metrics["original shader hashes"].compare(a, a.shaders, b.shaders)
            for key in (left[0]["root"], *a.shaders.values()):
                if key not in verified:
                    metrics["original pipeline binaries"].compare(
                        a, expected.blob(key), actual.blob(key) if key in actual.blobs else None)
                    verified.add(key)
        metrics["call and arguments"].compare(a, (a.name, a.args), (b.name, b.args))
        metrics["command list reuse"].compare(a, True, lists.match(a.command_list, b.command_list))
        metrics["shader stages"].compare(a, a.shaders.keys(), b.shaders.keys())
        for stage, shader in a.shaders.items():
            observed_shader = b.shaders.get(stage)
            metrics["shader reuse"].compare(a, True, shaders[stage].match(shader, observed_shader))
            layout = expected_layouts.get((stage, shader))
            if layout:
                metrics["shader declarations"].compare(a, layout, actual_layouts.get((stage, observed_shader)))
        if a.skin or b.skin:
            metrics["skin inputs"].compare(a, skin_input(a), skin_input(b))
        for slot, h in a.hashes.items():
            if h and (slot.startswith(("ib", "vb")) or slot in a.static_images):
                kind = "static texture" if slot in a.static_images else slot[:2]
                metrics[kind + " hash"].compare(a, h, b.hashes.get(slot))
            elif not h and slot.startswith(("ib", "vb")):
                metrics["unhashed buffers"].compare(a, 0, b.hashes.get(slot))
        metrics["blend"].compare(a, a.blended, b.blended)
        metrics["skip/fallback"].compare(a, (a.skipped, a.fallback), (b.skipped, b.fallback))
        if a.skipped or b.skipped:
            metrics["skipped game calls"].compare(a, a.skipped, b.skipped)
        if traces:
            left, right = runs.get(a.key), reruns.get(b.key)
            if left and right and not left.remaining and not right.remaining:
                metrics["command outcome"].compare(a, left.outcome, right.outcome)
                metrics["mod draw sequence"].compare(a, left.calls, right.calls)
                if left.bindings or right.bindings:
                    metrics["mod resource bindings"].compare(a, left.bindings, right.bindings)
                if left.regex or right.regex:
                    metrics["ShaderRegex command sequence"].compare(a, left.regex, right.regex)
                if left.events or right.events:
                    metrics["command path"].compare(a, left.events, right.events)
                    metrics["command path and values"].compare(a, (left.events, left.assignments),
                                                              (right.events, right.assignments))
        targets = {v["slot"]: v for v in b.views}
        expected_slots = {v["slot"] for v in a.views}
        metrics["bound slots"].compare(a, expected_slots | a.images.keys(), targets.keys() | b.images.keys())
        for view in a.views:
            other = targets.get(view["slot"])
            resource = (view["resource"], view.get("mip"), view.get("layer"), view.get("plane"))
            metrics["resource reuse"].compare(a, True, resources.match(resource, other and other["resource"]))
            metrics["view reuse"].compare(a, True, views.match(view["id"], other and other["id"]))
            if "bytes" in view:
                metrics["buffer range"].compare(a, (view["offset"], view["bytes"]),
                                                other and (other.get("offset"), other.get("bytes")))
            else:
                metrics["image format"].compare(a, view["format"], other and other.get("format"))
                if view["slot"] == "oD":
                    metrics["depth layer"].compare(a, view["layer"], other and other.get("layer"))
                metrics["native image size"].compare(a, (view["width"], view["height"]),
                                                     other and (other.get("width"), other.get("height")))
                if view["slot"] in a.images:
                    metrics["first mip"].compare(a, view["mip"], other and other.get("mip"))
        for slot, (width, height, fmt, mips) in a.images.items():
            image = b.images.get(slot)
            if slot not in expected_slots:
                metrics["log-only image format"].compare(a, fmt, image and image[2])
                metrics["native image size"].compare(a, (width, height), image and image[:2])
            metrics["native mip count"].compare(a, mips, image and image[3])
    for (a, b), (c, d) in zip(pairwise(game), pairwise(recorded)):
        if a.frame == b.frame:
            metrics["list boundary"].compare(b, a.command_list != b.command_list, c.command_list != d.command_list)
            metrics["shader change"].compare(b, a.shaders != b.shaders, c.shaders != d.shaders)
    for key, result in metrics.items():
        detail = ""
        if result.first_difference:
            number, draw = result.first_difference
            detail = f", first difference at frame {number} draw {draw}"
        print(f"{key}: {result.matched}/{result.total}{detail}")
    if strict_mods and (len(runs) != len(original) or len(reruns) != len(observed)
                        or any(run.remaining for log in (runs, reruns) for run in log.values())):
        raise ValueError("incomplete command trace, select a shorter range or capture command metadata again")
    if strict_mods and len(original) != len(observed):
        raise ValueError("mod call count differs")
    for key, result in metrics.items():
        if not same_scene and key in ("native image size", "native mip count", "first mip", "native mod target layout"):
            continue
        if key == "command path and values" or (key == "command path" and not strict_commands):
            continue
        if key == "ShaderRegex command sequence" and not (strict_commands or (strict_mods and pipelines)):
            continue
        if not strict_mods and key in ("skip/fallback", "skipped game calls", "command outcome", "mod draw sequence",
                                      "mod resource bindings", "mod call at game position", "mod targets and blend",
                                      "native mod target layout"):
            continue
        if result.first_difference:
            raise ValueError(f"replay mismatch: {key}")


@contextmanager
def replay_directory(*, analysis, installed=False, dll=None):
    harness = Path(__file__).resolve().parents[1]
    release = Path(os.environ.get("XXMI_HARNESS_RELEASE", harness.parents[1] / "x64/Release"))
    if dll is None:
        dll = release / "d3d11.dll"
    settings = ["Loader.target=harness.exe", "Loader.require_admin=false", "System.check_foreground_window=0",
                "System.config_initialization_delay=-1", "Rendering.extended_rendering=1",
                "Rendering.dx12_dump_hashes=0", f"Hunting.hunting={int(analysis)}", f"Desktop.channel={int(analysis)}"]
    if analysis:
        settings.extend(["Rendering.dx12_defer_upload_hash=0", "Rendering.shader_regex_background=2",
                         "Hunting.capture_shader_fingerprints=1"])
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        env = dict(os.environ, XH_RUNS=tmp)
        try:
            if installed:
                root = root / "ZZMI/replay"
                subprocess.run([sys.executable, "-B", harness / "cpu/setup.py", "ZZMI", "--name", "replay",
                                "--api", "none", "--dll", dll,
                                *(arg for setting in settings for arg in ("--set", setting))], env=env, check=True)
                shutil.copyfile(root / "d3dx_user.ini.start", root / "d3dx_user.ini")
            else:
                (root / "Mods").mkdir()
                shutil.copyfile(dll, root / "d3d11.dll")
                subprocess.run([sys.executable, harness / "common/make_ini.py", root / "d3dx.ini", *settings], check=True)
            shutil.copyfile(os.environ.get("XXMI_DX12_HARNESS", harness / "dx12/bin/harness.exe"), root / "harness.exe")
            for name in ("dxcompiler.dll", "dxil.dll", "d3dcompiler_47.dll", "SPIRV-Tools-shared.dll"):
                shutil.copyfile(release / name, root / name)
            yield root
        finally:
            if installed:
                subprocess.run([sys.executable, "-B", harness / "cpu/clean.py", "ZZMI"], env=env, check=True)


def run_replay(root, *options, debug=False, image_limit=None, timeout=None):
    args = [root / "harness.exe", "replay=scene.json", *options]
    if debug:
        args.append("debug")
    if image_limit is not None:
        args.append(f"image-limit={image_limit}")
    subprocess.run(args, cwd=root, timeout=timeout, check=True)


@dataclass
class ReplayCapture:
    directory: Path
    command_limit: bool


def run_analysis(root, scene, *, debug=False, image_limit=None, frame=None, capture_pipelines=False):
    scene.write(root / "scene.json")
    request = "replay-analysis" if frame is None else f"replay-analysis={frame}"
    flags = ["capture-pipelines"] if capture_pipelines or scene.bytecode else []
    limited = False
    try:
        run_replay(root, "warmup=4", request, *flags, debug=debug, image_limit=image_limit, timeout=120)
    except subprocess.CalledProcessError as error:
        if error.returncode != 2:
            raise
        limited = True
    folder, = root.glob("FrameAnalysis-*")
    return ReplayCapture(folder, limited)


def check_scene(scene, reference, *, installed, debug, image_limit):
    count = len(scene.data["frames"])

    def check(frame=None):
        with replay_directory(analysis=True, installed=installed, dll=reference) as ref:
            print(f"Reference DLL {reference}", flush=True)
            baseline = run_analysis(ref, scene, debug=debug, image_limit=image_limit, frame=frame)
            with replay_directory(analysis=True, installed=installed) as cur:
                print("Current DLL", flush=True)
                current = run_analysis(cur, scene, debug=debug, image_limit=image_limit, frame=frame)
                limited = baseline.command_limit or current.command_limit
                if limited and (frame is not None or count == 1):
                    raise ValueError("a single frame exceeds the command trace limit")
                compare(baseline.directory, current.directory, count=count if frame is None else 1,
                        strict_mods=not limited, same_scene=True, pipelines=bool(scene.bytecode))
                return not limited

    if not check():
        print("Command trace limit reached. Checking mod commands one frame at a time.", flush=True)
        for index in range(1, count + 1):
            print(f"Scene frame {index}/{count}", flush=True)
            check(index)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    build = actions.add_parser("build", help="write a reusable scene")
    replay = actions.add_parser("replay", help="run a saved scene offline")
    verify = actions.add_parser("check-scene", help="compare two DLLs on a saved scene, including mod decisions")
    check = actions.add_parser("check", help="replay in an isolated folder and compare the captured frames")
    diff = actions.add_parser("compare", help="compare a game frame with an existing Desktop harness capture")
    for action in (build, check, diff):
        action.add_argument("capture", type=Path)
        action.add_argument("--frame", type=int, help="capture-relative frame (default: first)")
        action.add_argument("--frames", type=int, default=1, help="consecutive frames to select (default: 1, maximum: 60)")
        action.add_argument("--shader-info", type=Path, help="JSON Lines of XXMI MCP inspect_shader resource results")
        action.add_argument("--pipelines", action="store_true",
                            help="require original D3D12 shader bytecode, root signatures and pipeline state")
    build.add_argument("scene", type=Path)
    for action in (replay, verify):
        action.add_argument("scene", type=Path)
    verify.add_argument("--reference", type=Path, required=True, help="reference d3d11.dll with Desktop Frame Analysis")
    replay.add_argument("--frames", type=int, default=120, help="total frames including warmup (default: 120)")
    replay.add_argument("--warmup", type=int, default=12, help="frames to exclude from timing (default: 12)")
    for action in (build, replay, verify, check):
        action.add_argument("--buffer-capture", type=Path, action="append", metavar="DIR",
                            help="load matching original .buf inputs from a D3D12 capture (repeatable)")
    for action in (replay, verify, check):
        action.add_argument("--installed", action="store_true", help="load ZZMI configuration and mods from XXMI_ROOT")
        action.add_argument("--debug", action="store_true", help="enable the D3D12 debug layer")
        action.add_argument("--image-limit", type=int, help="maximum image dimension, multiple of 4 from 4 to 4096 (default 4096)")
    diff.add_argument("replay", type=Path)
    diff.add_argument("--replay-frame", type=int)
    for action in (diff, check):
        action.add_argument("--strict-mods", action="store_true", help="also require matching command outcomes and mod draws")
        action.add_argument("--strict-commands", action="store_true",
                            help="require --strict-mods checks and matching command paths, excluding assigned values")
    args = parser.parse_args()
    if args.action in ("replay", "check-scene"):
        scene = ReplayScene.load(args.scene)
        attach_buffers(scene, args.buffer_capture)
    if args.action == "check-scene":
        check_scene(scene, args.reference, installed=args.installed, debug=args.debug,
                    image_limit=args.image_limit)
        return
    if args.action == "replay":
        if not 1 <= args.warmup < args.frames <= 2147483647:
            parser.error("expected 1 <= warmup < frames <= 2147483647")
        with replay_directory(analysis=False, installed=args.installed) as root:
            scene.write(root / "scene.json")
            run_replay(root, f"frames={args.frames}", f"warmup={args.warmup}",
                       debug=args.debug, image_limit=args.image_limit)
        return
    if args.action == "compare":
        compare(args.capture, args.replay, args.frame, args.replay_frame, count=args.frames, strict_mods=args.strict_mods,
                shader_info=args.shader_info, pipelines=args.pipelines, strict_commands=args.strict_commands)
        return
    scene = build_scene(args.capture, args.frame, args.frames, shader_info=args.shader_info,
                        pipelines=PipelineCapture.load(args.capture) if args.pipelines else None)
    frames = scene.data["frames"]
    sizes = [len(f["calls"]) for f in frames]
    print(f"from frame {frames[0]['number']}, game calls per frame {sizes}, {len(scene.data['resources'])} resources")
    print(json.dumps(scene.data["stats"], sort_keys=True), flush=True)
    attach_buffers(scene, args.buffer_capture)
    if args.action == "build":
        args.scene.parent.mkdir(parents=True, exist_ok=True)
        scene.write(args.scene)
    else:
        with replay_directory(analysis=True, installed=args.installed) as root:
            result = run_analysis(root, scene, debug=args.debug, image_limit=args.image_limit)
            if result.command_limit and (args.strict_mods or args.strict_commands):
                raise ValueError("command trace limit reached, select fewer frames")
            compare(args.capture, result.directory, args.frame, count=args.frames, strict_mods=args.strict_mods,
                    shader_info=args.shader_info, pipelines=args.pipelines, strict_commands=args.strict_commands)


if __name__ == "__main__":
    try:
        main()
    except (IndexError, KeyError, OSError, TypeError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"capture: {error}")
