# make_mod.py <mods dir> <mode>: a character mod that replaces a skinned mesh, for skin.exe (check.sh
# lists the skin.exe arguments each mode is for and what it has to show)
# mode 0: vb0 = the mod's position buffer; mode 1: vb0 = what its compute shader made of a copy of it;
# mode 2: mode 0 without handling = skip on its skin section, as some hair sections have it;
# mode 3: mode 2 that binds the game's vb0 back after its draw; mode 4: the same with a copy of it;
# mode 5: an older mod that goes by ...Position (a hash D3D12 never gives) and ...VertexLimitRaise, no ...Blend
# mode 6: mode 5 plus another such mod for a different mesh of as many vertices: neither may be taken
# mode 7: mode 5, for skin.exe second: the second mesh has as many vertices as the mod's and no mod
# mode 8: mode 5, for skin.exe drawfirst, with draws that check vb0 and vb2 only (try.sh swaps harness.ini)
# mode 9: mode 5, for skin.exe unhashed second second_at=10: weights nothing has a hash of
# mode 10: mode 5, for skin.exe reuse_at=10: the buffer skinned to had another mesh of as many vertices first
# mode 11: mode 5, for skin.exe replace_at=10: a mesh of another size takes over the address a mesh of the mod's size was noted at
# mode 12: mode 0 that copies so0 after its draw and binds the copy as vb0 of its ...IB draw: so0 is as large as the mod's
#          900 vertices, more than the game's buffer of 300 has
# mode 13: mode 0 whose ...IB draw is made with shaders of its own that read IniParams (t120) and a buffer
#          of its own at b13, which the game's root signature has nothing for: green if both came through
# mode 14: mode 13 with a region of the game's constant buffer at b13; requires skin.exe bindings
# mode 15: mode 13 with a null SRV saved and rebound at t0; requires skin.exe bindings
# mode 22: numbered overrides with explicit DX12 skinning roles
# mode 23: consecutive numbered overrides with legacy resize and binding commands
# modes 24–26: the draw's skinned vertices through implicit copy, explicit copy, or an SRV reference
import os, struct, sys
out, mode = sys.argv[1], int(sys.argv[2])
os.makedirs(out, exist_ok=True)
GX, GY = 30, 30
pos, blend, ib = bytearray(), bytearray(), bytearray()
for y in range(GY):
    for x in range(GX):
        pos += struct.pack('<10f', 0.1 + 0.4 * x / (GX - 1), -0.2 + 0.4 * y / (GY - 1), 0.5, 0, 0, 1, 1, 0, 0, 1)
        blend += struct.pack('<4f4I', 1, 0, 0, 0, 0, 0, 0, 0)
count = 0
for y in range(GY - 1):
    for x in range(GX - 1):
        a = y * GX + x
        ib += struct.pack('<6I', a, a + 1, a + GX, a + 1, a + GX + 1, a + GX)
        count += 6
open(os.path.join(out, 'pos.buf'), 'wb').write(pos)
open(os.path.join(out, 'blend.buf'), 'wb').write(blend)
open(os.path.join(out, 'ib.buf'), 'wb').write(ib)
V = GX * GY
open(os.path.join(out, 'anim.hlsl'), 'w').write('''struct Vertex { float3 position; float3 normal; float4 tangent; };
StructuredBuffer<Vertex> Live : register(t50);
RWStructuredBuffer<Vertex> Output : register(u5);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
	uint i = id.x;
	if (i >= %d) return;
	uint count, stride;
	Live.GetDimensions(count, stride);
	Vertex v = Output[i];
	v.position.x += 0.4;
	// Off the row the harness looks at when the game's vertices did not come through
	if (count != 300)
		v.position.y += 0.6;
	else if (stride != 40)
		v.position.y -= 0.6;
	else if (Live[0].position.x > -0.79 || Live[0].position.x < -0.81)
		v.position.y += 0.3;
	Output[i] = v;
}
''' % V)
open(os.path.join(out, 'skin.ini'), 'w').write('''[TextureOverrideSkinBlend]
hash = 69bfccb7
vb2 = ResourceSkinBlend
if DRAW_TYPE == 1
%s%s
	draw = %d, 0
%sendif

[TextureOverrideSkinIB]
hash = 52a140fd
handling = skip
ib = ResourceSkinIB
drawindexed = %d, 0, 0

[CustomShaderAnim]
cs = anim.hlsl
ResourceLive = copy vb0
cs-t50 = ref ResourceLive
cs-u5 = copy ResourceSkinPosition
ResourceAnimated = ref cs-u5
Dispatch = %d, 1, 1
cs-u5 = null
cs-t50 = null

[ResourceLive]
type = StructuredBuffer
stride = 40

[ResourceAnimated]

[ResourceGameVb0]

[ResourceSkinPosition]
type = Buffer
stride = 40
filename = pos.buf

[ResourceSkinBlend]
type = Buffer
stride = 32
filename = blend.buf

[ResourceSkinIB]
type = Buffer
format = DXGI_FORMAT_R32_UINT
filename = ib.buf
''' % ('' if mode in (2, 3, 4) else '\thandling = skip\n',
      '\tResourceGameVb0 = ref vb0\n\tvb0 = ResourceSkinPosition' if mode == 3 else
      '\tResourceGameVb0 = copy vb0\n\tvb0 = ResourceSkinPosition' if mode == 4 else
      '\tvb0 = ResourceSkinPosition' if mode in (0, 2, 12, 13, 14, 15, 17, 19, 20, 21, 24, 25, 26) else '\trun = CustomShaderAnim\n\tvb0 = ResourceAnimated',
      V, '\tvb0 = ResourceGameVb0\n' if mode in (3, 4) else '\tResourceSkinCopy = copy so0\n' if mode == 12 else '',
      count, (V + 63) // 64))

if mode in (17, 19, 20):
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('hash = 69bfccb7', 'hash = bac59802').replace('stride = 32\nfilename = blend.buf', 'stride = 8\nfilename = blend.buf')
    open(path, 'w').write(ini)
    open(os.path.join(out, 'blend.buf'), 'wb').write(struct.pack('<II', *( (1, 0) if mode == 20 else (0, 1) )) * V)
if mode == 19:
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('vb2 = ResourceSkinBlend', 'ResourceBlendCopy = copy ResourceSkinBlend\nvb2 = ResourceBlendCopy')
    open(path, 'w').write(ini + '\n[ResourceBlendCopy]\ntype = Buffer\nstride = 8\n')
# A legacy blend override skips all draws, including an unmatched IB section.
if mode == 21:
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('vb2 = ResourceSkinBlend\nif DRAW_TYPE', 'handling = skip\nvb2 = ResourceSkinBlend\nif DRAW_TYPE', 1)
    ini = ini.replace('hash = 52a140fd\nhandling = skip', 'hash = 52a140fd\nmatch_index_count = 1\nhandling = skip')
    open(path, 'w').write(ini)
if mode == 12:
    ini = open(os.path.join(out, 'skin.ini')).read()
    ini = ini.replace('ib = ResourceSkinIB\n', 'ib = ResourceSkinIB\nvb0 = ResourceSkinCopy\n')
    open(os.path.join(out, 'skin.ini'), 'w').write(ini + '''
[ResourceSkinCopy]
type = Buffer
stride = 40
''')

if mode in (5, 6, 7, 8, 9, 10, 11, 16, 18, 22, 23):
    def crc32c(b):
        c = 0xffffffff
        for x in b:
            c ^= x
            for _ in range(8):
                c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
        return c ^ 0xffffffff
    GAME_VERTICES = 20 * 15
    vlr = crc32c(struct.pack('<6I', GAME_VERTICES * 40, 0, 0x19, 0, 0, 0))
    ini = open(os.path.join(out, 'skin.ini')).read()
    head, rest = ini.split('[TextureOverrideSkinIB]', 1)
    open(os.path.join(out, 'skin.ini'), 'w').write('''[TextureOverrideSkinPosition]
hash = 0badf00d
handling = skip
vb0 = ResourceSkinPosition
vb2 = ResourceSkinBlend
draw = %d, 0

[TextureOverrideSkinTexcoord]
hash = 0badf00e

[TextureOverrideSkinVertexLimitRaise]
hash = %08x

[TextureOverrideSkinIB]''' % (V, vlr) + rest)

if mode in (24, 25, 26):
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('ib = ResourceSkinIB\n', '''ib = ResourceSkinIB
ResourceGameVb0 = ref vb0
run = CustomShaderPhysicsSim
run = CustomShaderPhysicsApply
vb0 = ResourcePhysicsVertices
''')
    capture = {
        24: 'cs-t24 = vb0',
        25: 'ResourceSkinCopy = copy vb0\ncs-t24 = ResourceSkinCopy',
        26: 'cs-t24 = ref vb0',
    }[mode]
    open(path, 'w').write(ini + f'''
[CustomShaderPhysicsSim]
cs = physics_sim.hlsl
vb0 = ResourceGameVb0
{capture}
cs-cb1 = vs-cb0
cs-u7 = ResourcePhysicsState
Dispatch = 1, 1, 1
cs-u7 = null

[CustomShaderPhysicsApply]
cs = physics_apply.hlsl
vb0 = ResourceGameVb0
ResourcePhysicsVertices = vb0
{capture}
cs-t7 = ResourcePhysicsState
cs-u5 = copy ResourcePhysicsVertices
Dispatch = {(V + 63) // 64}, 1, 1
vb0 = null
ResourcePhysicsVertices = copy cs-u5
cs-u5 = null
cs-t7 = null

[ResourcePhysicsVertices]
type = Buffer
stride = 40

[ResourcePhysicsState]
type = StructuredBuffer
stride = 4
array = 1

[ResourceSkinCopy]
type = StructuredBuffer
stride = 40
''')
    vertex = 'struct Vertex { float3 position; float3 normal; float4 tangent; };\n'
    open(os.path.join(out, 'physics_sim.hlsl'), 'w').write(vertex + '''
StructuredBuffer<Vertex> Live : register(t24);
RWStructuredBuffer<float> State : register(u7);
cbuffer Game : register(b1) { float4 place; };
[numthreads(1, 1, 1)]
void main() {
    uint count, stride;
    Live.GetDimensions(count, stride);
    State[0] = count == 900 && stride == 40 && place.w == 1.0 ? Live[899].position.y - 0.2 : -2.0;
}
''')
    open(os.path.join(out, 'physics_apply.hlsl'), 'w').write(vertex + '''
StructuredBuffer<Vertex> Live : register(t24);
StructuredBuffer<float> State : register(t7);
RWStructuredBuffer<Vertex> Output : register(u5);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= 900) return;
    uint count, stride;
    Live.GetDimensions(count, stride);
    Vertex v = Output[id.x];
    if (count == 900 && stride == 40 && abs(Live[899].position.y - State[0] - 0.2) < 0.01) {
        v.position.x += 0.4;
        v.position.y += State[0] - (Live[0].position.y + 0.2);
    } else {
        v.position = float3(2, 2, 0.5);
    }
    Output[id.x] = v;
}
''')

if mode == 22:
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read() + '\n[TextureOverrideSkinBlend]\nhash = 69bfccb7\n'
    for suffix, number, role in (
        ('VertexLimitRaise', '039', 'output'),
        ('Position', '001', 'position'),
        ('Blend', '105', 'blend'),
        ('Texcoord', '208', 'texcoord'),
        ('IB', '005', 'index'),
    ):
        ini = ini.replace(f'[TextureOverrideSkin{suffix}]',
                          f'[TextureOverride{number}]\ndx12_skin_group = Body\ndx12_skin_role = {role}')
    open(path, 'w').write('namespace = NumberedMesh\n\n' + ini)

if mode == 23:
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('vb2 = ResourceSkinBlend', 'vb2 = ref ResourceSkinBlend')
    ini = ini.replace('[TextureOverrideSkinPosition]', '[TextureOverride038]')
    ini = ini.replace('[TextureOverrideSkinTexcoord]', '[TextureOverride040]\nvb1 = ref ResourceTexcoord')
    ini = ini.replace('[TextureOverrideSkinVertexLimitRaise]', f'[TextureOverride037]\noverride_byte_stride = 40\noverride_vertex_count = {V}')
    ini = ini.replace('[TextureOverrideSkinIB]', '[TextureOverride044]')
    open(path, 'w').write(ini + '''
[TextureOverride039]
hash = 69bfccb7

[ResourceTexcoord]
type = Buffer
stride = 20
''')

if mode == 16:
    with open(os.path.join(out, 'skin.ini'), 'a') as f:
        f.write('''
[TextureOverrideSkinBlend]
hash = deadbeef
''')

if mode == 18:
    path = os.path.join(out, 'skin.ini')
    ini = open(path).read().replace('hash = %08x' % vlr, 'hash = %08x' % crc32c(struct.pack('<6I', (GAME_VERTICES + 1) * 40, 0, 0x19, 0, 0, 0)))
    open(path, 'w').write(ini + '\n[TextureOverrideSkinBlend]\nhash = 69bfccb7\n')
if mode == 6:
    open(os.path.join(out, 'other.ini'), 'w').write('''[TextureOverrideOtherPosition]
hash = 0badf0ff
handling = skip

[TextureOverrideOtherVertexLimitRaise]
hash = %08x
''' % vlr)

if mode in (13, 14, 15):
    open(os.path.join(out, 'tint.hlsl'), 'w').write('''Texture1D<float4> IniParams : register(t120);
cbuffer Tint : register(b13) { float4 tint; };
#ifdef VERTEX_SHADER
float4 main(float3 p : POSITION) : SV_Position { return float4(p, 1); }
#else
float4 main() : SV_Target0 {
	bool ok = abs(IniParams.Load(int2(150, 0)).x - 0.25) < 0.01 && abs(tint.y - 0.75) < 0.01;
	return ok ? float4(0.1, 0.9, 0.1, 1) : float4(0.9, 0.1, 0.9, 1);
}
#endif
''')
    ini = open(os.path.join(out, 'skin.ini')).read()
    ini = ini.replace('drawindexed = %d, 0, 0\n' % count, 'x150 = 0.25\nrun = CustomShaderTint\n')
    open(os.path.join(out, 'skin.ini'), 'w').write(ini + '''
[CustomShaderTint]
vs = tint.hlsl
ps = tint.hlsl
ps-cb13 = ResourceTint
drawindexed = %d, 0, 0

[ResourceTint]
type = Buffer
format = R32G32B32A32_FLOAT
data = 0 0.75 0 0
''' % count)

    if mode == 14:
        path = os.path.join(out, 'tint.hlsl')
        shader = open(path).read().replace('float4 tint;', 'float4 tint[32];')
        shader = shader.replace('abs(tint.y - 0.75) < 0.01', 'abs(tint[0].y - 0.75) < 0.01 && tint[16].y == 0')
        open(path, 'w').write(shader)
        path = os.path.join(out, 'skin.ini')
        ini = open(path).read().replace('ps-cb13 = ResourceTint', 'ps-cb13 = ref vs-cb0->Region(256, 256)')
        open(path, 'w').write(ini)
    elif mode == 15:
        path = os.path.join(out, 'tint.hlsl')
        shader = open(path).read().replace('cbuffer Tint', 'StructuredBuffer<float4> Missing : register(t0);\ncbuffer Tint')
        shader = shader.replace('bool ok = ', 'bool ok = all(Missing[0] == 0) && ')
        open(path, 'w').write(shader)
        path = os.path.join(out, 'skin.ini')
        ini = open(path).read().replace('ps-cb13 = ResourceTint', '''ps-cb13 = ResourceTint
ps-t0 = null
ResourceSaved = ref ps-t0
ps-t0 = ref ResourceSaved''')
        open(path, 'w').write(ini + '\n[ResourceSaved]\n')
