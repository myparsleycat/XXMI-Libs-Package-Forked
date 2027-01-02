# Texture selection, materials and resource bindings

Paths below refer to `docs/ini-language-extensions/`. The examples are independent. Substitute the target assets and measured values. For a draw, the relevant observations are the bound slot, SRV format, sample order, mask channels and render targets.

## Texture selectors

### Original texture hash

A hash replacement can affect every draw that checks that texture. Confirm the importer runs `checktextureoverride = ps-tN` for the original view on each intended pass. For the example below, put `Coat.dds` beside the INI, fill in the original hash and choose an unused key. If other passes share this texture and must keep it, bind the replacement inside the existing pass-specific command list instead.

```ini
namespace = CoatVariant

[Constants]
global persist $enabled = 0

[KeyCoatVariant]
key = no_modifiers K
type = cycle
$enabled = 0, 1

[ResourceCoat]
filename = Coat.dds

[TextureOverrideCoat]
hash = <original-texture-hash>
if $enabled
    this = ResourceCoat
endif
```

Check the bound slot with the toggle off and on, then check the next draw. Avoid duplicate declarations when incorporating a snippet into an existing mod.

### Fixed slots and color space

A verified fixed binding such as `ps-tN = ref ResourceName` is sufficient when the slot is stable. Use `override_color_space = sRGB` or `Linear` when the DDS metadata disagrees with the intended sampling. Check that normal and packed data channels avoid unintended gamma conversion.

### Original and current views

On D3D12 and Vulkan compare `ps->srv_original_format($slot)` with `ps-t[$slot]->format` at the same physical slot. An original BC5 view can still report 83 after a BC7 replacement reports 98. Fixed slots can move on both APIs. Check the slot mapping rules for [D3D12](../../xxmi-dx12-modding/SKILL.md#shader-declarations-and-binding-rules) or [Vulkan](../../xxmi-vulkan-modding/SKILL.md#descriptor-sets-slot-numbering-and-buffer-reads). In this example the second distinct sample has already been identified as the normal map. Declare `$slot` and place the binding inside the existing save/restore scope.

```ini
$slot = ps->srv_sampled(1)
if $slot >= 0
    if ps->srv_original_format($slot) == 83
        ps-t[$slot] = ref ResourceNormal
    endif
endif
```

Treat -1 as unknown. See `shader-resources/README.md`.

### Image filters

For a recognizable layout across changing slots, try `match_dhash` with `match_confidence` in a `[Filter...]` section. If color, alpha or packed channels distinguish the target, use an RGBA v1 fingerprint. Enable `[Rendering] analyse_fingerprints = 1` and hunting before resource load. Record `fingerprint=v1:...`, the original view format and mip from the log. See `filters/fingerprints.md`.

```ini
[FilterNormal]
match_format = BC5_UNORM
match_fingerprint = <captured-v1-token>
match_distance = 64

[CommandListDrawNormal]
run = SnapshotInitialTextures
ps-t[FilterNormal] = ref ResourceNormal
run = CommandListDrawParts
run = RestoreInitialTextures
```

`SnapshotInitialTextures` captures once per draw. Further calls in that draw reuse the first snapshot. `RestoreInitialTextures` restores the captured slots, which can undo changes made by other lists after the snapshot. Reuse the importer's snapshot scope when that is the intended result. To preserve an intervening override, save the current destination with `ref` just before the write and restore that slot after the subdraw. See `commands/README.md`.

- Keep the two algorithms in separate filters. `->FingerprintDistance(FilterNormal)` measures v1 distance for one candidate. `->HammingDistance(...)` measures dHash. Negative or pending results cannot establish a match.
- A v1 token summarizes 16 regions. Even an exact match can collide. With competing candidates the best distance must satisfy `2 * best < second`. Specify the exact format for FLOAT views. Calibrate `match_distance` against both intended and excluded views, including scenes without the target.
- On D3D12 and Vulkan, compare the first draw with later frames after results arrive. See `filters/texture-filtering.md` and `filters/filter-operations.md`.

## Material scope across passes

See `materials/README.md` for supported fields. Here the first distinct sample supplies diffuse color. `CommandListDrawCoat` wraps `CommandListDrawParts`, so the caller invokes only the wrapper.

```ini
[ResourceCoat]
filename = coat.dds

[ResourceMask]
filename = mask.dds

[MaterialCoat]
diffuse = ResourceCoat
diffuse_slot = ps->srv_sampled(0)
cutout = ResourceMask
cutout_threshold = 0.5

[CommandListDrawCoat]
material = MaterialCoat
run = CommandListDrawParts
material = null
```

Choose `material` for the entire binding or restrict the change to `material_textures`, `material_effects` (cutout and emission) or `material_color` (masked color). Include only the relevant fields. Assign `null` to the same command to restore the preceding bindings. A conflicting destination, missing file or false condition can clear the selected part. Check later direct writes for accidental overrides.

### Texture roles and layouts

- Pick meaningful role names. A per-role `<role>_slot` expression that returns -1 omits that role. For shared automatic selection include `materials/TexturePolicy.ini` once or supply `[TexturePolicy]` with `automatic_slots = 1` and verified candidates such as `slot.diffuse = sampled 0`. Format and sample ordinals start at zero. Automatic format matching uses original views on Vulkan and current views on the other APIs.
- For different pass layouts, assign `layout` to a `[TextureLayout...]` with a `condition`, ordered `match` rules and `ps-tN = role` bindings. A required layout slot resolving to -1 fails the rule. When one texture is read several times, consult the `output_sample`, `sample_bias`, `branch_pair`, `sample_range`, `sample_after_discard` and `supplement` examples.
- Use `normal = ResourceSelectedNormal optional` to retain other roles if the source is empty or automatic selection fails. Conflicts and invalid explicit slots still matter.
- Inspect `ps->material_pass(TextureLayoutCharacter)` for the first matching rule's positive `filter_index`, 1 if unspecified, or 0 if no rule matched. `ps->material_slot(diffuse)` returns the first physical slot of the active role and -1 after it is cleared.
- Inspect consecutive reads with `ps->sample_bias_run(n)`. For DXBC, `ps->sample_identity(i)` returns 1 for explicit xyzw, 0 for another swizzle and -1 when unknown. DXIL and SPIR-V return -1. Look up `sample_count`, `srv_dimension` and other query arguments by their `->` names in `DirectX11/CommandList.cpp`.

### Masks, emission and color outputs

Use the red channel of `color_mask` with `hue`, `saturation`, `value` and `interpolate`. Cutout uses alpha. Emission uses RGB, alpha and `brightness`. Set `emission_blend` to 0 for replacement, 1 for maximum or 2 for addition. For emission shared between draws, trace `[EmissionSource...]` from `capture_emission` through `emission_source` to `clear_emission`.

The settings `material_uv`, `material_slot`, `material_target`, `material_bloom_target` and `material_color_sample` apply globally. Restart to verify shaders created at startup.

## Buffer offsets and readback units

- Game constants use byte offsets relative to the view. For example, `cs-cb0->Uint(65 * 16 + 4)` reads component y of vector 65 and `Float(12)` reads w of vector zero. Supported sources include D3D12 upload views, initialized root constants and readable mapped Vulkan UBOs. D3D11, mod buffers and out-of-range reads return -1. If -1 is a valid float, use Uint at the same offset to check availability. INI floats can lose integer precision above 2²⁴. See `resources/resource-metadata.md`.
- Mod buffer reads such as `store = $value, ResourceState, 2` use an index in 32-bit values. On a D3D11 immediate context `store_async` allows up to four outstanding reads per command. Issue it each frame against the same source and handle the initial value and latency. The previous value remains until a result arrives. Deferred contexts, D3D12 and Vulkan use synchronous reads. See `commands/README.md`.

## Sampler support by API

Declare `[ResourceLinearClamp]` with `type = SamplerState`, `filter = linear` and `address = clamp`. Bind it with `ps-s0 = ResourceLinearClamp` on D3D11. Only D3D11 reports full `DLL_SAMPLER_SLOTS` support. D3D12 supports additional graphics registers and Vulkan ignores sampler slot writes. See `resources/sampler-states.md` for replacement shaders and the existing `sampler` key.
