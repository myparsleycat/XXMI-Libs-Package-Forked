from pathlib import Path
import struct
import sys

from lod_cache import crc32c


def buffer_hash(data, bind=1):
    desc = b''
    if sys.argv[2] in ('dx11', 'dx12'):
        desc = struct.pack('<6I', len(data), int(sys.argv[2] == 'dx11'), bind, 0, 0, 0)
    return f'{crc32c(data + desc):08x}'


folder = Path(sys.argv[1]) / 'Mods'
folder.mkdir(exist_ok=True)
positions = struct.pack('<12f', -.5, -.5, .5, .5, -.5, .5, .5, .5, .5, -.5, .5, .5)
uv = bytes(16)
weights = struct.pack('<4f4I', .75, .25, 0, 0, 0, 1, 0, 0) * 4
replacement = struct.pack('<4f4I', .25, .75, 0, 0, 0, 1, 0, 0) * 4
mode = sys.argv[3] if len(sys.argv) > 3 else 'direct'
base = 3 if 'shifted' in sys.argv[4:] else 0
level = '' if base else 'lod_level = 1'
poses = mode in ('poses', 'diverged', 'ambiguous')
if mode in ('remap', 'missing') or poses:
    replacement = struct.pack('<4f4I', .25, .75, 0, 0, 1, 2, 0, 0) * 4
    if sys.argv[2] == 'dx11':
        replacement = replacement[:64] + struct.pack('<2f', .5, .5) + replacement[72:]
    table = struct.pack('<3H', 0, 0, 1)
    (folder / 'bones.buf').write_bytes(table[:4] if mode == 'missing' else table)
indices = struct.pack('<6H', 0, 1, 2, 0, 2, 3)
if mode == 'mesh':
    variant = sys.argv[4]
    if variant not in ('original', 'updated', 'rival', 'retargeted', 'competing', 'multiple',
                       'filter', 'short', 'partial', 'descriptor', 'unchecked', 'missing-binding', 'rebound'):
        raise ValueError(variant)
    anchor = sys.argv[5] if len(sys.argv) > 5 else 'ib'
    selector = sys.argv[6] if len(sys.argv) > 6 else None
    original_positions = b''.join(struct.pack('<3fI', *p, 0) for p in struct.iter_unpack('<3f', positions))
    original_weights = weights
    if variant == 'original':
        positions = original_positions
    else:
        positions = b''.join(struct.pack('<3fI', *p, 1) for p in struct.iter_unpack('<3f', positions))
        if anchor == 'vb2' and variant != 'descriptor':
            weights = bytearray(weights)
            struct.pack_into('<I', weights, 28, 5)
    if variant == 'rival':
        weights = bytearray(weights)
        struct.pack_into('<I', weights, 32 + 16, 3)
    current = indices if variant == 'original' else struct.pack('<6I', *struct.unpack('<6H', indices))
    anchors = {
        'ib': buffer_hash(current if variant == 'retargeted' else indices, 2),
        'vb0': buffer_hash(positions if variant == 'retargeted' else original_positions),
        'vb2': buffer_hash(weights if variant == 'retargeted' else original_weights),
    }
    (folder / 'streams.buf').write_bytes(positions + uv + weights + current)
    (folder / 'replacement.buf').write_bytes(replacement[:-32] if variant == 'short' else replacement)
    if selector:
        log = next(folder.parent.glob('FrameAnalysis/FrameAnalysis-*/log.txt'))
        tokens = {}
        for line in log.read_text(encoding='utf-8', errors='replace').splitlines():
            fields = line.split()
            if not fields or fields[0] == 'skinning':
                continue
            for field in fields:
                if not field.startswith('fingerprint=bf1:'):
                    continue
                token = field.partition('=')[2]
                _, role, slot, *_ = token.split(':')
                key = 'ib' if role == 'ib' else 'vb' + slot
                previous = tokens.setdefault(key, token)
                assert previous == token
        required = {'vb0', 'vb1', 'vb2', 'ib'} if anchor == 'independent' else {'ib'}
        assert required <= tokens.keys(), f'Missing original buffer fingerprints: {required - tokens.keys()}'

    def identify(slot, source):
        exact = f"hash = {buffer_hash(source, 2 if slot == 'ib' else 1)}"
        if not selector:
            return exact
        token = tokens[slot]
        if selector == 'dual':
            return f"{exact}\nfingerprint = {token[:-64]}{'f' * 64}\nfingerprint = {token}"
        if selector == 'invalid-dual':
            return f'{exact}\nfingerprint = {token[:-1]}'
        if selector == 'empty-dual':
            return f'{exact}\nfingerprint ='
        if selector == 'invalid-exact':
            return f'hash = {buffer_hash(current, 2)}\nfingerprint = {token[:-1]}'
        if selector in ('exact-first', 'exact-last'):
            hashes = [buffer_hash(current, 2), buffer_hash(indices, 2)]
            if selector == 'exact-last':
                hashes.reverse()
            return f'''hash = {hashes[0]}
fingerprint = {token}
match_index_count = 6
ib = ResourceIndices

[TextureOverrideOther]
hash = {hashes[1]}
fingerprint = {token}'''
        if selector == 'malformed':
            token = token[:-1]
        if selector == 'filtered':
            return f'fingerprint = {token}\nmatch_instance_count = 7'
        return f'fingerprint = {token}'

    check = 'pre checktextureoverride = vb2' if anchor == 'vb2' else f'checktextureoverride = {anchor}'
    if anchor != 'ib':
        check += '\nchecktextureoverride = ib'
    def override(key):
        condition = 'match_instance_count = 7' if variant == 'filter' else ''
        return f'''[TextureOverrideMesh{key}]
hash = {anchors[key]}
match_index_count = 6
{condition}
handling = skip
ResourceSaved = ref vb2
vb2 = ResourceReplacement
drawindexed = 6, 0, 0
post vb2 = ref ResourceSaved
'''
    if anchor == 'index':
        check = 'checktextureoverride = ib'
        (folder / 'index.buf').write_bytes(bytes(12))
        action = 'handling = skip' if selector in ('skip', 'parts') else 'ib = ResourceIndices'
        declarations = f'''[TextureOverrideIndices]
{identify('ib', indices) if selector else 'hash = ' + anchors['ib']}
match_index_count = {3 if selector == 'range' else 6}
{action}

[ResourceIndices]
type = Buffer
format = R16_UINT
filename = index.buf
'''
        if selector == 'dual-post':
            check += '\nif $seen\n  handling = skip\nendif'
            declarations = f'''[Constants]
global $seen = 0

[TextureOverrideIndices]
hash = {anchors['ib']}
{identify('ib', indices)}
post $seen = 1
'''
        if selector == 'filter-index':
            check += '\nif ib == 17\n  handling = skip\nendif'
            declarations = f'''[TextureOverrideIndices]
{identify('ib', indices)}
filter_index = 17
'''
        if selector in ('post', 'post-rebound'):
            (folder / 'index.buf').write_bytes(current)
            declarations = f'''[Constants]
global $seen = 0

[TextureOverrideIndices]
{identify('ib', indices)}
match_index_count = 6
if $seen
  handling = skip
endif
draw = 0, 0
{'ib = ResourceIndices' if selector == 'post-rebound' else ''}
post $seen = 1

[ResourceIndices]
type = Buffer
format = R32_UINT
filename = index.buf
'''
        if selector == 'parts':
            check = 'checktextureoverride = vb1'
            (folder / 'index.buf').write_bytes(indices * 2)
            declarations += f'''
[TextureOverrideStream]
{identify('vb1', uv)}
checktextureoverride = ib

[TextureOverridePart]
{identify('ib', indices)}
match_first_index = 0
handling = skip
if index_count == 6
  run = CommandListPart
endif

[CommandListPart]
ib = ResourceIndices
vb2 = ResourceReplacement
drawindexed = 6, 6, 0
'''
        if variant == 'rebound':
            check = 'ib = ResourceOther\n' + check
            (folder / 'other.buf').write_bytes(current)
            declarations += '''
[ResourceOther]
type = Buffer
format = R32_UINT
filename = other.buf
'''
    elif anchor == 'independent':
        checks, resources = [], []
        for slot, source, dest, spec in (
            ('vb0', original_positions, struct.pack('<4f', .125, 0, 0, 0) * 4, 'stride = 16'),
            ('vb1', uv, struct.pack('<4f', *([.375] * 4)), 'stride = 4'),
            ('vb2', original_weights, replacement, 'stride = 32'),
            ('ib', indices, struct.pack('<6H', 2, 1, 0, 2, 0, 3), 'format = R16_UINT'),
        ):
            checks.append(f'checktextureoverride = {slot}')
            (folder / f'{slot}.buf').write_bytes(dest)
            resources.append(f'''[TextureOverride{slot}]
{identify(slot, source)}
{slot} = Resource{slot}

[Resource{slot}]
type = Buffer
{spec}
filename = {slot}.buf
''')
        declarations = '\n'.join(resources)
        if selector == 'dynamic':
            checks[1] = 'checktextureoverride = vb[$slot]'
            declarations = '[Constants]\nglobal $slot = 1\n\n' + declarations
        check = '\n'.join(checks)
        if selector in ('run', 'short-run', 'short-pre-run'):
            if selector != 'run':
                (folder / 'vb0.buf').write_bytes(struct.pack('<4f', .125, 0, 0, 0) * 3)
            declarations = f'''[TextureOverridePosition]
{identify('vb0', original_positions)}
{'pre run' if selector == 'short-pre-run' else 'run'} = CommandListPosition

[CommandListPosition]
vb0 = ResourcePosition

[ResourcePosition]
type = Buffer
stride = 16
filename = vb0.buf
'''
        if selector in ('skin-resize', 'skin-shared'):
            (folder / 'vb0.buf').write_bytes(struct.pack('<4f', .125, 0, 0, 0) * 10)
            (folder / 'vb2.buf').write_bytes(replacement[:32] * 10)
            declarations = f'''[TextureOverrideCapacity]
{identify('vb2', original_weights)}
override_byte_stride = 16
override_vertex_count = 10

[TextureOverrideSkin]
{identify('vb2', original_weights)}
handling = skip
vb0 = Resourcevb0
vb2 = Resourcevb2
draw = 10, 0

[Resourcevb0]
type = Buffer
stride = 16
filename = vb0.buf

[Resourcevb2]
type = Buffer
stride = 32
filename = vb2.buf
'''
            if selector == 'skin-shared':
                descriptor = struct.pack('<6I', len(original_positions), 0, 1 | 8 | 16, 0, 0, 0)
                declarations += f'''
[TextureOverrideOtherOutput]
hash = {crc32c(descriptor):08x}
override_byte_stride = 16
override_vertex_count = 6
'''
        if selector == 'resize':
            declarations = resources[0] + f'''
[TextureOverrideCapacity]
{identify('vb0', original_positions)}
override_byte_stride = 16
override_vertex_count = 8
'''
        if selector in ('conflict', 'priority', 'filtered-hash', 'group'):
            other = 'fingerprint = ' + tokens['ib'] if selector in ('conflict', 'group') else 'hash = ' + buffer_hash(current, 2)
            if selector == 'group':
                other += '\nmatch_priority = 2\nmatch_first_index = 0'
            if selector == 'filtered-hash':
                other += '\nmatch_instance_count = 7'
            (folder / 'other.buf').write_bytes(struct.pack('<6H', 1, 0, 2, 1, 2, 3))
            declarations += f'''
[TextureOverrideAnother]
{other}
ib = ResourceOther

[ResourceOther]
type = Buffer
format = R16_UINT
filename = other.buf
'''
    elif anchor == 'position':
        check = 'checktextureoverride = vb0'
        declarations = f'''[TextureOverridePosition]
hash = {anchors['vb0']}
vb0 = ResourcePosition

[ResourcePosition]
type = Buffer
stride = 16
filename = position.buf
'''
        (folder / 'position.buf').write_bytes(b''.join(
            struct.pack('<4f', x + .5, y, z, 0) for x, y, z, _ in struct.iter_unpack('<4f', original_positions)))
    elif anchor in ('bindings', 'binding'):
        check = 'checktextureoverride = vb2'
        declarations = f'''[TextureOverrideBlend]
hash = {anchors['vb2']}
vb2 = ResourceReplacement
'''
        if anchor == 'bindings':
            if variant != 'unchecked':
                check = 'checktextureoverride = vb0\n' + check
            if variant != 'missing-binding':
                declarations += f'''
[TextureOverridePosition]
hash = {anchors['vb0']}
vb0 = ResourcePosition

[ResourcePosition]
type = Buffer
stride = 16
filename = position.buf
'''
                (folder / 'position.buf').write_bytes(struct.pack('<4f', .125, 0, 0, 0) * 4)
    else:
        declarations = override(anchor)
    if variant == 'competing':
        declarations += '\n' + override('ib')
    elif variant == 'multiple':
        check = 'checktextureoverride = vb0\nchecktextureoverride = ib'
        declarations = f'''[TextureOverrideMeshSave]
hash = {anchors['ib']}
match_priority = 0
match_index_count = 6
ResourceSaved = ref vb2
post vb2 = ref ResourceSaved

[TextureOverrideMeshDraw]
hash = {anchors['ib']}
match_priority = 1
match_index_count = 6
handling = skip
vb2 = ResourceReplacement
drawindexed = 6, 0, 0
'''
    elif variant == 'rebound' and anchor == 'ib':
        check = '''ResourcePreviousUV = ref vb1
vb1 = null
checktextureoverride = ib
post vb1 = ref ResourcePreviousUV'''
        declarations += '\n[ResourcePreviousUV]\n'
    elif variant == 'partial':
        check = 'checktextureoverride = vb0\nchecktextureoverride = ib'
        declarations += f'''
[TextureOverrideExact]
hash = {buffer_hash(positions)}
match_index_count = 6
ResourceExact = ref vb0

[ResourceExact]
'''
    (folder / 'test.ini').write_text(f'''[ShaderRegexInputs]
shader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1
{check}

{declarations}

[ResourceSaved]

[ResourceReplacement]
type = Buffer
stride = 32
filename = replacement.buf
''')
    sys.exit(0)
if 'padded' in sys.argv[4:]:
    positions += positions[:12] * 2
    uv += bytes(8)
    weights += weights[:64]
    replacement += replacement[:64]
if mode in ('packed', 'unrelated', 'uniform', 'changed_source', 'rival'):
    positions = b''.join(struct.pack('<4f', *p, 0) for p in struct.iter_unpack('<3f', positions))
    positions += b''.join(struct.pack('<4f', i / 100, .5, .5, 0) for i in range(36))
    weights = struct.pack('<3f', .75, .25, 0) * 40
    near = indices + struct.pack('<36H', *range(4, 40))
    first = struct.pack('<6H', 1, 2, 0, 0, 2, 3) if mode == 'uniform' else indices
    far = first + struct.pack('<36H', *reversed(range(4, 40)))
    uv = struct.pack('<2f', 1, 1) * 40 if mode == 'unrelated' else bytes(320)
    original_uv = bytes(320 if mode == 'uniform' else 480)
    if mode == 'changed_source':
        original_uv = struct.pack('<3f', 1, 1, 0) * 40
    observed = near
    if mode == 'rival':
        observed = struct.pack('<3H', 1, 2, 0) + near[6:]
    lower = b''.join(struct.pack('<4f', x, y + 2.5e-7, z, w) for x, y, z, w in struct.iter_unpack('<4f', positions))
    (folder / 'streams.buf').write_bytes(positions + original_uv + weights + observed + lower + uv + weights + far)
    (folder / 'Position.buf').write_bytes(positions)
    (folder / 'UV.buf').write_bytes(uv)
    (folder / 'Weights.buf').write_bytes(struct.pack('<3f', .25, .75, 0) * 40)
    post = 'post $enabled = 1 - $lod_level' if sys.argv[2] == 'dx11' else ''
    models = ''.join(f'''[TextureOverrideModel{i}]
hash = {buffer_hash(data, 2)}
match_index_count = 42
$detected = 1
$lod_level = 0
if $enabled
    handling = skip
    run = CommandListModel
endif
{post}
''' for i, data in enumerate(dict.fromkeys((near, observed))))
    (folder / 'test.ini').write_text(f'''namespace = Packed
[Constants]
global $detected = 0
global $lod_level = 0
global $enabled = 1

[TextureOverrideObserver]
hash = {buffer_hash(near, 2)}
match_index_count = 42
match_priority = -100
$detected = 1

[ShaderRegexInputs]
shader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1
checktextureoverride = ib

{models}
[CommandListModel]
if $lod_level == 0
    vb0 = ref ResourcePosition
elif $lod_level == 1
    vb0 = ref ResourcePosition
    vb1 = ref ResourceUV
    vb2 = ref ResourceWeights
endif
drawindexedinstanced = 42, 1, 0, 0, 0

[ResourcePosition]
type = Buffer
stride = 16
filename = Position.buf

[ResourceUV]
type = Buffer
stride = 8
filename = UV.buf

[ResourceWeights]
type = Buffer
stride = 12
filename = Weights.buf
''')
    sys.exit(0)
if mode in ('automatic', 'sparse', 'skin'):
    positions += b''.join(struct.pack('<3f', i / 100, .5, .5) for i in range(36))
    uv = bytes(160)
    weights *= 10
    if mode == 'sparse':
        replacement = struct.pack('<4f4I', .125, .375, .5, 0, 0, 1, 2, 0) * 4
    replacement += weights[len(replacement):]
    if mode == 'skin':
        positions = b''.join(struct.pack('<4f', *p, 0) for p in struct.iter_unpack('<3f', positions))
    if sys.argv[2] == 'dx11':
        indices = struct.pack('<6H', 0, 4, 5, 0, 5, 6)
    (folder / 'streams.buf').write_bytes(positions + uv + weights + indices)
    if sys.argv[2] == 'vk' and 'unreferenced' not in sys.argv[4:]:
        positions = positions[:48] + positions[:48] + positions[96:]
    with (folder / 'test.ini').open('w') as ini:
        partial = sys.argv[2] == 'dx11' and mode != 'skin'
        guarded = mode == 'skin' and 'guarded' in sys.argv[4:]
        separate_uv = mode == 'skin' and 'separate-uv' in sys.argv[4:]
        if separate_uv:
            uv = struct.pack('<f', .25) * 40
        if partial or guarded:
            ini.write('[Constants]\nglobal $ready = 0\n')
        ini.write('[ShaderRegexInputs]\nshader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1\n')
        for slot in ('vb0', 'vb1', 'vb2', 'ib'):
            if partial and slot == 'vb1':
                ini.write('if $ready\n    checktextureoverride = vb1\nendif\n$ready = 1\n')
            else:
                ini.write(f'checktextureoverride = {slot}\n')
        for i, (name, data, stride) in enumerate([
            ('Position', positions, 16 if mode == 'skin' else 12), ('UV', uv, 4), ('Weights', replacement, 32),
            ('Index', struct.pack('<6H', 0, 1, 2, 0, 2, 39), 0),
        ]):
            (folder / f'{name}.buf').write_bytes(data)
            ini.write(f'\n[Resource{name}]\ntype = Buffer\nfilename = {name}.buf\n')
            ini.write(f'stride = {stride}\n' if stride else 'format = R16_UINT\n')
            ini.write(f'\n[TextureOverride{name}]\nhash = 0badf00{i}\n')
            if separate_uv and i == 0:
                ini.write('vb0 = ResourcePosition\n\n[TextureOverrideOutput]\nhash = 0badf004\n')
            if mode == 'skin' and i == 0:
                ini.write('override_byte_stride = 16\noverride_vertex_count = 40\n')
            elif separate_uv and i == 2:
                ini.write('handling = skip\nvb1 = ResourceWeights\ndraw = 40, 0\n')
            elif mode == 'skin' and i == 2:
                ini.write('handling = skip\nvb2 = ResourceWeights\nif DRAW_TYPE == 1\n    vb0 = ResourcePosition\n    draw = 40, 0\nendif\n')
            elif guarded and i == 1:
                ini.write('vb1 = ResourceUV\nif $ready\n    handling = abort\nendif\n$ready = 1\n')
            elif stride:
                ini.write(f'vb{i} = Resource{name}\n')
            else:
                ini.write('handling = skip\nib = ResourceIndex\n')
                ini.write('if $ready\n    drawindexed = 6, 0, 0\nendif\n' if guarded else 'drawindexed = 6, 0, 0\n')
    if 'contested' in sys.argv[4:]:
        rival_stride = 8 if 'wide-uv' in sys.argv[4:] else 4
        (folder / 'RivalUV.buf').write_bytes(bytes(40 * rival_stride))
        (folder / 'Rival.buf').write_bytes(bytes(9 * 12) + positions[9 * 12:])
        with (folder / 'rival.ini').open('w') as ini:
            for i, (name, stride) in enumerate([('Rival', 12), ('RivalUV', rival_stride), ('Weights', 32), ('Index', 0)]):
                ini.write(f'[Resource{name}]\ntype = Buffer\nfilename = {name}.buf\n')
                ini.write(f'stride = {stride}\n' if stride else 'format = R16_UINT\n')
                ini.write(f'[TextureOverride{name}]\nhash = 0bade00{i}\n')
                ini.write(f'vb{i} = Resource{name}\n' if stride else 'handling = skip\nib = ResourceIndex\ndrawindexed = 6, 0, 0\n')
    sys.exit(0)
if mode == 'chain':
    indices = indices[:6] + struct.pack('<3H', 0, 2, 1) + indices[6:]
(folder / 'streams.buf').write_bytes(positions + uv + weights + indices)
(folder / 'original.buf').write_bytes(weights)
(folder / 'replacement.buf').write_bytes(replacement)
with (folder / 'test.ini').open('w') as ini:
    ini.write(f'''[ShaderRegexInputs]
shader_model = vs_4_0 vs_4_1 vs_5_0 vs_5_1
checktextureoverride = vb{base + 2}
checktextureoverride = ib

[ResourceOriginal]
type = Buffer
stride = 32
filename = original.buf

[ResourceReplacement]
type = Buffer
stride = 32
filename = replacement.buf
''')
    parts = [indices[:6], indices[6:]] if mode == 'parts' else [indices]
    for role, key in [('position', buffer_hash(positions)), ('texcoord', buffer_hash(uv)), ('blend', '0bad1000')]:
        ini.write(f'''
[TextureOverride{role}]
hash = {key}
lod_group = Test
lod_role = {role}
{level}
''')
        if role == 'blend':
            ini.write(f'lod_reference = ResourceOriginal\nvb{base + 2} = ResourceReplacement\n')
        elif base:
            ini.write(f'lod_slot = {base + int(role == "texcoord")}\n')
    if mode in ('remap', 'missing'):
        ini.write('lod_bone_map = ResourceBones\n\n[ResourceBones]\ntype = Buffer\nformat = R16_UINT\nfilename = bones.buf\n')
    if poses:
        ini.write('lod_source_poses = ResourceSource0 ResourceSource1 ResourceSource2\n')
        ini.write('lod_target_poses = ResourceTarget0 ResourceTarget1 ResourceTarget2\n')
        for frame in range(3):
            def transform(x):
                return struct.pack('<12f', 1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0)
            a = transform(frame)
            b = transform(-frame)
            source = transform(42) + a + b
            target = a + (transform(3) if mode == 'diverged' and frame == 2 else b)
            if mode == 'ambiguous':
                target += a if frame < 2 else transform(20)
            for side, data in [('Source', source), ('Target', target)]:
                name = f'{side}{frame}'
                (folder / f'{name}.buf').write_bytes(data)
                ini.write(f'\n[Resource{name}]\ntype = Buffer\nstride = 48\nfilename = {name}.buf\n')
    if mode == 'parts':
        ini.write('lod_source_parts = ResourceFull\nlod_target_parts = ResourceA ResourceB\n')
        for name, data in zip(('Full', 'A', 'B'), [indices] + parts):
            (folder / f'{name}.buf').write_bytes(data)
            ini.write(f'\n[Resource{name}]\ntype = Buffer\nformat = R16_UINT\nfilename = {name}.buf\n')
    for number, part in enumerate(parts):
        ini.write(f'''
[TextureOverrideIndex{number}]
hash = {buffer_hash(part, 2)}
lod_group = Test
lod_role = index
{level}
match_index_count = {len(part) // 2}
''')
