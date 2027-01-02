---
name: xxmi-dx12-modding
description: Use for XXMI mods on D3D12 (DX12), including ZZMI and WWMI compute skinning, missing submeshes, DXBC and DXIL rules, D3D11 compatibility, inherited render targets, DXR reflections and capture replay.
---

# D3D12 modding reference

Use the [fork checkout](https://github.com/myparsleycat/XXMI-Libs-Package-Forked) matching the DLL. In the repository the root is `../..` from here. If a linked skill is missing, look under `skills/` in that checkout. `INI/` below means `docs/ini-language-extensions/`.

## Runtime and submission model

The startup log identifies the D3D12 device, submission path and loaded DLL. Vulkan also returns 1 for `DX12`. A change to `[Rendering] extended_rendering = 1` requires a restart. See `Dependencies/d3dx.ini` for defaults. DXIL compilation and validation depend on the deployed `dxcompiler.dll` and `dxil.dll`. Core callbacks, D3D11 providers and toggles can remain part of the D3D12 path.

Compute skinning connects a producer dispatch to an indexed draw through its output buffer. The indexed draw may issue several replacement subdraws. Recording order can differ from queue submission order. GPU-generated indirect arguments require direct evidence.

## Skinning inputs, outputs and mesh identity

`dx12_skin_group` and `dx12_skin_role` associate overrides when automatic inference is ambiguous. This example shows the metadata for two hash-based sections. Keep the corresponding commands and bindings in those sections. See `INI/resources/README.md`, `docs/mesh-fingerprints.md` and `docs/common-lod.md`.

```ini
[TextureOverrideBodyPosition]
hash = <position-hash>
dx12_skin_group = Body
dx12_skin_role = position

[TextureOverrideBodyBlend]
hash = <weights-hash>
dx12_skin_group = Body
dx12_skin_role = blend
```

Within a namespace, group names are case-insensitive and cannot contain a backslash. Use one original hash per role. Adding `output` together with `index` or `texcoord` also supports identification at a subsequent draw. Treat `lod_group` and `fingerprint = bf1:...` as separate matching mechanisms.

- **Capacity and ordering.** Separate producer positions and weights from the consumer's vb0, UV stream and IB. Verify the replacement vertex count, vb2 weight coverage and available bytes at the game's output stride. `override_vertex_count` and `override_byte_stride` specify capacity. The draw determines work. Check intervening writes, cross-queue ordering and previous poses.
- **Input fingerprints.** For direct fingerprints, take the Position (vb0) or Blend (vb2) token from the original `skinning` record in `log.txt`. If a size-only rule is needed, repeat the producer's input token and size it using the output stride.
- **Learned UV metadata.** During a dispatch, the vb1 filter index, `vb1->size` and `vb1->stride` can describe UVs learned from a submitted indexed draw. The first dispatch or a reload can leave them unavailable. Conflicting observations disable the association. This metadata cannot supply a GPU `ref`, `copy` or UV `checktextureoverride`.
- **Shared Blend lists.** Reuse across LODs depends on matching guards, actual files, constants, command order, fixed draw arguments and palettes. See [Meshes and LOD](../xxmi-mod-authoring/references/mesh.md) for LOD-specific rules.

## Shader declarations and binding rules

Check `docs/unified-shader.md` and [shader patching](../xxmi-shader-patching/SKILL.md) for existing translation support. Identify the container first. D3D12 can run DXBC. Use `DxilPattern` only on DXIL disassembly. Use `hash_dx12` for one known original. For a declaration-only callback, replace the example's numbers with measured values.

```ini
[ShaderRegexBody]
shader_model = ps_5_0
dx12_match_registers = t0 t1 b2
dx12_match_render_targets = >=4
dx12_match_cb1_size = 64
run = CommandListBody
```

- `dx12_match_registers` tests space 0. `dx12_match_cbN_size` takes bytes for b0 through b15. `ps->cb_size(n)` reports 16-byte vectors. On supported builds request `metadata=["commands"]` in `xxmi_start_analysis` and use `xxmi_trace_override` on the game draw. `cb_size_mismatch` only reports a known size failing a single-equals comparison. Check other matching rules as well. See `docs/desktop-channel.md`, `DirectX11/ShaderRegex.cpp` and `DirectX11/dx12/HashDump.cpp`.
- Follow `INI/dxil-shader-regex/README.md` for `InsertDeclarations` and `%zz_d3dmigoto_tN` handles. Choose unused space 0 slots. A single bound additional SRV can activate a patch while missing SRVs read zero. Guard every eligible draw for IniParams-only groups or groups with no extra SRVs. Exclude directly indexed heaps, failed reflection, shaders already using UAVs, native UAV additions and compute `DxilPattern` groups from this rewrite path.
- Compare `ps->srv_original_format(n)` with the current view at the same physical slot. A legacy `ps-tN->format` check can remap the sampled span covered by the checks. Use `ps-t[$slot]->format` for a known physical index. See `INI/shader-resources/README.md`. Read initialized root constants in the current root signature or upload views with `->Uint(byteOffset)` and `->Float(byteOffset)`. `store_async` runs synchronously here.
- `DLL_SAMPLER_SLOTS` returns 0. Graphics mod shaders and patches can add sampler registers absent from the original root signature. Leave game samplers and compute samplers intact. See `INI/resources/sampler-states.md`.

## Draw scope, inherited targets and copies

Run the actual replacement draws inside `CustomShader`. A late PS callback cannot affect completed subdraws, and `from_caller` supplies the parent's arguments. Inspect the input layout, inherited RT/DS state, gaps between targets and restored bindings. See `INI/command-lists/shader-draw-scope.md`.

Check `DLL_GAME_TARGETS` and `DLL_GAME_TEXTURE_COPY` independently, then inspect the actual `o0`–`o7` and `od` bindings and states. A `ref` does not extend a game's allocation lifetime. Plan only compatible whole-resource copies with one mip and one slice. Explicit render passes or bundles can prevent target changes, copies and dispatches. A capture copied at Present may include later writes.

Use `tools/harness/dx12/case/dxil-iniparams.ini` for parameter injection, `tools/harness/dx12/case/dxil-sampler.ini` for sampler declarations and `tools/harness/dx12/case/game-targets.ini` for once-per-frame composition. Adapt registers, resolution and declaration checks to the game.

## DXR registration and reflection eligibility

Follow `docs/dx12-ray-tracing.md` for supported WWMI and ZZMI paths. Compare the main view and reflections under matching camera, animation, toggles and distance. `[Rendering] dx12_ray_tracing` uses 0 for off, 1 for startup and 2 for automatic. Restart after changing it. Check the game's own ray tracing setting separately.

Use `[Hunting] dx12_trace_rays` and `dx12_trace_ray_meshes` to distinguish mesh registration from use by a ray dispatch. Check whether the base pass can write color, whether the outline indices form an ordered subset, and how material, depth, stencil and sample mask affect eligibility. Restore diagnostic settings.

## Draw diagnostics

`docs/frame-analysis.md` describes capture options. With `[Hunting] dx12_dump_hashes = 1`, `dx12_shaders.csv`, `dx12_draws.csv` and `dx12_report.txt` provide stage, declaration, hash and execution evidence.

- **Missing geometry.** Check whether the original was skipped, how many replacement draws ran, the index ranges, output capacity, skinning order and the PSO input layout, render targets and depth state.
- **Wrong color.** Compare original texture formats, bound SRVs and the shader actually selected.
- **Distance or motion artifacts.** Compare LODs and previous-frame poses. Check the first frame after reload, settled frames and a fresh start separately.

## ZZMI capture replay

See `tools/harness/profiles/zzmi/dx12/README.md` and `tools/harness/dx12/capture.py`. The `--installed` setup links Core, Mods and ShaderFixes. For an isolated run point `XXMI_ROOT` at the parent of a copied importer. `check-scene` compares DLLs using one mod configuration. To evaluate an INI change, replay each configuration against the same scene and DLL and compare the resulting captures.

- For shader fingerprints use original pipelines and the `.pso` sidecar. For mesh fingerprints verify that `.buf` contains the relevant inputs. Missing CB data can read as zero. If `capture-pipelines` is unrecognized, rebuild the harness from the matching checkout.
- Confirm the intended section and its subdraws in `commands.jsonl`. If a frame exceeds the trace limit, repeat both runs on a smaller range retaining producer dispatches, consumer draws and adjacent control passes. Report the reduced scope and check for missing calls or truncated events.
- Compare `skip/fallback`, replacement positions and arguments, bindings and targets. Inspect `command path and values` even when the comparison exits successfully. Resource IDs such as `@cs-u0` can differ between processes. Verify a one-to-one correspondence that preserves reuse and distinct resources. Investigate other changes in values and branches separately.

Replay establishes call and binding behavior for the selected workload. Verify visual quality and FPS in the game.
