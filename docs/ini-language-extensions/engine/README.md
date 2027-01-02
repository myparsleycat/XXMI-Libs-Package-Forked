# XXMI Mod Engine

Use the same INI for D3D11, D3D12 and Vulkan. The engine compiles declarations at
configuration load and runs them in the calling draw. Existing 3DMigoto and
XXMI syntax is called **Legacy** here. Existing files keep their behavior.
A mod can adopt individual features alongside Legacy commands, resources and
shader overrides. Each example assumes the referenced resources and command
lists exist in the same namespace unless otherwise specified.

## API and capabilities

```ini
[CommandListLighting]
if available(game_depth_copy)
    run = CommandListCopyDepth
else if api == vulkan
    run = CommandListLightingWithoutDepth
else
    run = CommandListUseMask
endif
```

Compare `api` with `d3d11`, `d3d12` or `vulkan`. Legacy `DX12` remains true
for both D3D12 and Vulkan. Use `supports(name)` for backend support, including
in key conditions. Use `available(name)` inside a command list to check
the current context. An unknown name is a configuration error.

| Feature | D3D11 | D3D12 | Vulkan | What availability checks |
| --- | --- | --- | --- | --- |
| `game_color` | Yes | Yes | Limited | Color view at o0 |
| `game_depth` | Yes | Yes | Limited | Depth view at od |
| `writable_depth` | Yes | Limited | No | Depth view permits depth writes |
| `submit` | Yes | Yes | Yes | A caller supplied a draw command list |
| `game_color_copy` | Yes | Limited | No | Source at o0 |
| `game_depth_copy` | Yes | Limited | No | Source at od |
| `target_switch` | Yes | Limited | No | Can change graphics targets |
| `sampler_slots` | Yes | No | No | Full Legacy sampler replacement |

Vulkan exposes attachment metadata for supported single-subpass framebuffers.
The D3D12 copy checks require a tracked, live 2D source with one mip and
one slice, known plane states and a graphics list outside a render pass or
bundle. The query leaves the command list usable on failure. A successful
query cannot guarantee destination compatibility, queue ordering or resource
allocation. See [game render targets](../../unified-shader.md#game-render-targets).

## Resource properties

```ini
[CommandListFindLighting]
if ps-t1->format_class == depth && o3->is_srgb && o3->channels == 4
    run = CommandListCameraLighting
endif
```

Use these properties on a resource or a single slot, including indexed slots.
The query reads the binding at the time the command runs. No pixels are read
back. The Legacy `->format` keeps its numeric DXGI semantics.

| Property | Result |
| --- | --- |
| `->bound` | 1 when a resource resolves, including an untyped buffer |
| `->view_format` | DXGI format of a shader, output or UAV slot view, 0 without a typed slot view |
| `->resource_format` | Format of the backing texture, including typeless formats |
| `->format_class` | `depth`, `stencil`, `color`, `compressed`, `typeless` or 0 for unknown |
| `->is_depth`, `->is_srgb`, `->is_compressed` | Boolean checks on the effective format |
| `->component_type` | `component_float`, `component_unorm`, `component_snorm`, `component_uint`, `component_sint` or `component_typeless`. Negative for unknown or unbound |
| `->channels` | Number of logical channels for common texture formats, 0 for unsupported formats |
| `->samples` | Texture sample count, 0 for a buffer or empty slot |

Classification prefers the typed view, then the slot format, then the backing
texture. Both `R24_UNORM_X8_TYPELESS` and `R32_FLOAT_X8X24_TYPELESS` are depth
views. A stencil-only view remains stencil. `R32_FLOAT` and `R16_UNORM` require
a depth-stencil bind flag to count as depth. A block-compressed sRGB texture
can satisfy both `is_compressed` and `is_srgb`. An empty slot reports zero for
all properties in the table except `component_type`.

## Binding groups and passes

```ini
[BindingsScene]
depth = ps-t1
depth.vulkan = ps-t4
albedo = o3
mask = ps-t118

[PassCameraLighting]
match = scene.depth->is_depth && scene.albedo->is_srgb
scene.mask = ResourceMask
run = CommandListLighting

[CommandListLighting]
if pass == PassCameraLighting
    drawindexed = auto
endif
```

Add `run = PassCameraLighting` to an existing game event such as a
`FingerprintOverride` or a `TextureOverride`. A pass is called only there.
It evaluates the optional `match` once at entry. If true it runs its pre
and post commands together, then restores the caller's pass identity.
`post run = PassCameraLighting` moves the entire call after the original draw.
`pass` is zero outside a pass. A nested pass temporarily replaces that value.
Match expressions use global variables and draw properties. A malformed
match or unrecognized command disables the pass.

A binding group supplies named slots for expressions and both sides of
resource commands. Use one fixed slot per role and optional `.d3d11`,
`.d3d12`, `.vulkan` overrides of the same slot type and shader stage.
The group name follows `Bindings` and cannot start with `Resource`, `Pool`
or a digit. Use letters, digits and underscores in identifiers. The loader
rejects a duplicate role or an override with no default. An inherited
fingerprint mapping still applies to the selected slot. Use the normal
INI namespace rules, for example `run = Pass\Core\CameraLighting` and
`\Core\Scene.depth` for a group in the Core namespace. The numbers in this
example illustrate a game-specific mapping. Profile the actual pass first.

### Reusing attachments across game submissions

```ini
[PassLayerLighting]
order = game_targets
order_depth = scene.depth
match = scene.depth->is_depth && available(target_switch)
run = CommandListLightLayers
```

Use `order = game_targets` on the consuming pass only when the game already
orders its draws through the same scene color and depth targets. For example,
the camera fills a GBuffer and lighting blends into the same scene color.
The setting applies during the pass, including nested calls.

On D3D12 this lets a pass read or blend into a mod attachment written earlier
in the frame on another graphics queue. Each tracked use must return the
attachment to COMMON and use the same game depth texture and writable color
target at o0. A read-only depth view of the same texture is allowed.
If a lighting draw has no depth attachment, `order_depth` can name a pixel
shader resource from a binding group. The game shader must declare that
slot and bind a 2D depth view of the same depth-stencil resource. A bound
depth attachment takes precedence. Omit `order_depth` for passes that
always have a depth attachment.
The engine rejects conflicting targets and retains the usual checks for
bundles, native render passes and predicated draws. It inserts no queue waits.
Do not use this for independent cameras or unordered work. The setting has
no effect on D3D11 or Vulkan.

## Automatic binding restoration

```ini
[PassFabric]
match = scene.depth->is_depth
scoped = true
scene.mask = ResourceMask
run = ScopeTint
drawindexed = auto

[ScopeTint]
ps-t0 = ResourceTint
drawindexed = auto
```

`ScopeTint` runs immediately. Its draw sees the tint and mask. On return the
outer pass sees its own texture and the mask. When the pass ends the caller
gets its original bindings. A scope preserves the enclosing `pass` identity.
Use `scoped = true` on a pass for the same isolation. Restoration runs on
`abort` too, even when no post command can run.

The snapshot covers SRVs, constant buffer ranges, samplers, vertex and index
bindings, input layout, topology, color and depth outputs, UAV bindings,
blend, rasterizer, depth-stencil state, viewports, scissors and active material
bindings. Custom shaders keep their normal shader restoration. D3D12 and
Vulkan retain the difference between inherited descriptors and explicit nulls.
D3D11 reads the complete supported binding set, so use a scope around a group
of draws when possible. Stream-output cursors, UAV counter values, variables,
ordinary IniParams, resource contents and commands already issued are outside
this scope.

## Compatibility files for Legacy mods

Put a small INI in a separate folder. The guarded target is a fully qualified
Legacy `CommandList` or `CustomShader` section. To read its signature, load
the first example once and check the notice. It leaves all calls intact.

```ini
[CompatibilityFabric]
target = CommandList\Rover\Submit
signature = inspect
```

Review the target commands, then use the reported 16 hexadecimal digits.
The value below is illustrative.

```ini
[CompatibilityFabric]
target = CommandList\Rover\Submit
signature = 0123456789abcdef
api = d3d12
replace = ScopeFabric

[ScopeFabric]
if available(game_depth_copy)
    run = CommandListNewFabric
else
    run = CommandList\Rover\Submit
endif
```

The signature covers the parsed section name and ordered, trimmed source
lines. Renaming the namespace or editing a command can invalidate it. The
loader requires an exact target, one API and an unconditional replacement
pass or scope. Put runtime decisions **inside** the replacement. When the
replacement calls Legacy code, redirects are suspended so it can delegate
to the original. Missing or changed targets, duplicate redirects for the
same target and API, and invalid replacements keep the original behavior.

The replacement runs once where `run` normally enters the target, including
an explicit `post run`. For a plain two-part command list call the replacement
finishes before the game draw. Do not redirect a list whose logic needs to
span the original draw. Resource references, shader selectors and command
list copies keep their existing meaning. The original INI stays unchanged.

## Material roles

```ini
[BindingsCharacter]
diffuse = ps-t0
normal = ps-t2
diffuse.vulkan = ps-t4

[ResourceFabric]
filename = fabric.dds

[ResourceNormal]
filename = normal.dds

[MaterialDress]
layout = BindingsCharacter
diffuse = ResourceFabric
normal = ResourceNormal

[PassDress]
match = character.diffuse->bound
use_material = MaterialDress
drawindexed = auto
```

A binding group used as a material layout maps each texture role to the
pixel shader SRV with the same name. A local `<role>_slot` expression takes
precedence. A group is resolved in one namespace, including its overrides.
An incomplete local group cannot borrow missing roles from a global one.
For a layout with several match rules, a [TextureLayout](../materials/README.md)
can also use named destinations such as `character.diffuse = diffuse`.

`use_material` on a pass or scope enables binding restoration. It validates
the material on the current draw before running the body. A failed condition,
missing required texture, conflicting slots, incompatible shader inputs or
no active texture skips the body. Do not combine it with `scoped = false`
or use it as the outermost compatibility replacement. Existing `material =`
commands retain their normal lifetime.

## Managed resources

```ini
[ResourceSceneCopy]
lifetime = draw
type = Texture2D
bind_flags = shader_resource

[PassCapture]
match = available(game_color_copy)
writes = ResourceSceneCopy
ResourceSceneCopy = copy o0

[PassComposite]
reads = ResourceSceneCopy
scoped = true
ps-t7 = ResourceSceneCopy
run = CustomShaderComposite

[CommandListScene]
run = PassCapture
run = PassComposite
```

A resource with a `lifetime` is an engine-managed output. Leave the key out
for any Legacy resource, including files, initial data, samplers and videos.
Declare managed bindings on each pass or scope with comma-separated
`reads`, `writes` and `previous` lists. An output can be used later in its
own body. Each name may occur once per pass. Use direct resource names in
the body, including conditions. The entry `match` and `camera` expressions
run before these bindings are acquired.

| Lifetime | When a published binding can be read |
| --- | --- |
| `pass` | Within the writer and its nested calls |
| `draw` | Within this command list invocation, including nested calls and graphs |
| `frame` | In the same game frame |
| `camera` | In the same frame and camera |
| `history` | In the same camera, current frame with `reads` or immediately preceding frame with `previous` |
| `persistent` | Until replaced, configuration reload or device change |

Set `camera = $view_id` on every pass accessing a camera or history
resource. Derive an integer from 0 through 15 from the game's view selection.
Each camera has separate storage. History retains two versions per camera.
No previous value exists on the first frame or after a gap. Use separate
passes to consume the old version and publish the new one.

A missing input, invalid camera or busy resource skips the call. Writes
start unbound and publish together only if all declared outputs are bound
at return. Use `copy` for a snapshot. With `copy_desc`, initialize the
contents before sampling, either explicitly or with `initial_clear`.
Storage can reuse its allocation.
References to or from other resource variables and `checktextureoverride`
on managed targets are not supported. Bindings to pipeline slots remain
subject to normal scope rules. Binding lifetime alone does not synchronize
arbitrary GPU writes or wait for completion. Use a game draw hook for
these passes. They are disabled during
split frame-boundary and presentation replay.

### Clear a shared texture once per frame

Use `initial_clear` when several game draws accumulate into the same
mod-owned texture. Run `PassCollect` on each contributing draw and
`PassComposite` on a later draw that consumes the result.

```ini
[ResourceLayer]
type = Texture2D
lifetime = frame
initial_clear = 0 0 0 0

[ResourceLayerDepth]
type = Texture2D
bind_flags = depth_stencil shader_resource
lifetime = frame
initial_clear = 0

[PassCollect]
writes = ResourceLayer, ResourceLayerDepth
scoped = true
order = game_targets
ResourceLayer = copy_desc o0
ResourceLayerDepth = copy_desc od
o0 = ResourceLayer
od = ResourceLayerDepth
run = CustomShaderAccumulate

[PassComposite]
reads = ResourceLayer
scoped = true
order = game_targets
ps-t0 = ResourceLayer
run = CustomShaderComposite
```

The first successful `copy_desc` clears the entire allocation. Subsequent
calls in the same frame reuse its contents. Switching size or format can
select another allocation. Returning to the first allocation in that frame
preserves its earlier draws. Omit `lifetime` to keep Legacy references and
binding rules. In that case, run `copy_desc` before using the texture each
frame. Reading an old binding does not trigger a clear.

* For color use four finite RGBA values or one value for all channels.
  The default binding is a render target. When specifying `bind_flags`,
  use `render_target` or `depth_stencil`, optionally with `shader_resource`.
* For depth use a value from 0 to 1 and optionally an integer stencil
  value from 0 to 255. Stencil defaults to zero on formats with stencil.
* Use single-sample, single-mip, single-slice Texture2D outputs without
  a file or initial data. Use only `copy_desc` to assign them. Unsupported
  views or unavailable clears leave the output unbound. Use explicit
  `clear` for resets within a frame.

D3D11 requires the immediate context. D3D12 records the clear on the
shim queue before dependent game lists, even if their recording order
differs from submission order. Bundles, native render passes and
predicated draws cannot start the clear. Vulkan enqueues the clear on
the mod image command stream. The game must still order writers and
consumers. Use `order = game_targets` only where the game gives that
guarantee. Independent cameras sharing a frame need separate textures.

## Render graphs

```ini
[RenderGraphCloth]
passes = PassComposite, PassCapture, PassFinish
after.PassFinish = PassComposite
fallback.PassComposite = PassSimple

[PassSimple]
run = CommandListDrawOriginal

[PassFinish]
run = CommandListFinish
```

With the managed resources above, `run = RenderGraphCloth` first runs
`PassCapture` because it writes an input of `PassComposite`. If capture
is unavailable, the graph calls `PassSimple`. The final pass runs after
either path succeeds. Invoke graphs from the usual hooks, including
`post run`, or from a pass or scope. A graph runs synchronously in the
calling command list. It cannot move game work between draws or queues.

The compiler accepts 1 to 64 distinct passes. It derives edges from current
reads, never from `previous`. Inputs without a writer in the graph must
already be available. An explicit `after.<pass>` list requires all listed
nodes to succeed on both paths. Ready nodes run in declaration order.
Cycles, multiple writers, invalid nodes, and pass-local outputs used by a
sibling disable the graph. An invalid or cyclic engine call also disables
its direct engine callers so a compatibility file keeps the Legacy target.
A recursive call through Legacy code cannot re-enter an active graph, pass
or scope.

A fallback is a pass outside the node list. It must declare the same
outputs and can have different inputs. It runs when the primary node lacks
a dependency, fails its match, cannot acquire resources, cannot bind its
material or lacks a compiled required shader. An aborted call or a pass that entered its body and failed to
publish does not retry that node. Independent nodes continue unless the
command list was aborted. A successful call means the body ran and declared
bindings were published. GPU draw completion and the visual result still
need to be checked with frame analysis. Command capture records a result
for each attempted graph pass.

## Shared transparency library

Put [Transparency.ini](library/Transparency.ini) and
[Coverage.hlsl](library/Coverage.hlsl) together in a single subfolder of
`Mods` for all consumers. The library has no game hooks. A mod can select
an effect in the existing command list where it submits its geometry.

```ini
[ScopeDress]
submit = CommandListDrawDress
fallback_submit = CommandListDrawSimple
ps-t118 = ResourceCoverage
run = RenderGraph\XXMIEffects\ReverseZCoverage

[ScopeRibbon]
submit = CommandListDrawRibbon
run = RenderGraph\XXMIEffects\Alpha
```

For example, use `run = ScopeDress` at the selected camera draw. Supply
the original indexed draw in `CommandListDrawDress`. The optional
`CommandListDrawSimple` is the safe path for an unsupported camera.
To keep the original INI intact, put the scope in a
[compatibility file](#compatibility-files-for-legacy-mods) and use
qualified resource and command list names. Redirect the enclosing effect
call only when its signature matches. Do not redirect a draw that still
needs to run independently elsewhere.

* **Alpha** uses the game's pixel shader and straight source alpha on a
  single four-channel float or UNORM color target. It keeps the depth test
  and disables depth writes. Use a material that actually outputs opacity.
* **ReverseZCoverage** expects a single-sample, writable reverse-Z depth
  surface, R10G10B10A2_UNORM at o1 and B8G8R8A8_UNORM_SRGB at o3.
  It needs a camera vertex shader with the interpolator layout in
  `Coverage.hlsl`, a mask in the red channel at ps-t118 and a sampler at s0.
  It writes coverage to destination alpha, then draws the same geometry
  with the game's material at equal depth, blending RGB at o3 and replacing
  alpha. Choose this effect only when that channel is available for the
  intermediate value. It approximates transparency within the camera draw.
  It does not reproduce a separate layered lighting pass. Vulkan takes the
  fallback because writable depth is not exposed.

### Authoring effects

`submit` and `fallback_submit` on a pass or scope name Legacy command lists.
Inside the effect, `run = submit` and `run = fallback_submit` execute the
nearest caller's list immediately, with pre and post together. The latter
defaults to the former. These bindings last for that invocation, including
nested custom shaders. A callback cannot re-enter itself. Use
`available(submit)` to require a caller.

`requires_shader` lists local or qualified CustomShader sections. A missing
section invalidates the declaration. A failed load, compilation or command
parse makes the pass unavailable to the graph. Shader linkage, GPU pipeline
creation and draw success still depend on the active game pipeline.

## Inspecting a captured call

With a compatible Nahida Desktop MCP server, request `"metadata":["commands"]`
for a short frame capture. Run `xxmi_suggest_compatibility` with the session,
capture and draw IDs. The result lists executed Legacy calls, their signatures
and the available format information. Save the returned `baseline` and supply
it on the corresponding draw after switching APIs. Check shader and geometry
identity before interpreting a difference. Slot numbers can change across APIs.

For example, select a recorded call with a depth copy and request a preview.

```json
{
  "session": "SESSION",
  "capture": "CAPTURE",
  "draw": "000002",
  "target": "CommandList\\Cloth\\Submit",
  "strategy": "guard",
  "fallback": "CommandList\\Cloth\\Simple"
}
```

The preview calls the original list when the observed capabilities are
available. Supply an existing fallback that can run without them. Review
all call sites and put the INI in its own included folder. The tool never
writes the file. A split pre/post call cannot be replaced automatically.
Use `inspect` with a qualified target when a capture has no signatures.

The optional `compatibility.jsonl` file associates a Legacy call with its
one-based event sequence in `commands.jsonl`. Checks cover observed copies
from o0 and oD and assignments to output targets, including nested commands.
They sample availability at the command. An earlier guard runs at the call
boundary, where the attached resources can differ. Neither a check nor an
issued command proves that a shader produced the intended pixels.
