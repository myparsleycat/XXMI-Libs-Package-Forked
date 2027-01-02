---
name: xxmi-vulkan-modding
description: Use for XXMI Vulkan and EFMI modding, including descriptor sets, material slots, original texture formats, normal maps, missing draws, D3D11 compatibility and SPIR-V ShaderRegex patches.
---

# Vulkan modding reference

Use the [fork checkout](https://github.com/myparsleycat/XXMI-Libs-Package-Forked) matching the target DLL. In the repository, start at `../..` relative to this directory. If a linked skill is missing, look under `skills/` in that checkout. `INI/` refers to `docs/ini-language-extensions/`.

## Runtime backends and dependencies

The startup log identifies the game API, importer, active providers, DLL build and selected backend. Vulkan reports `DX12` as 1. A change to `[Rendering] extended_rendering = 1` requires a restart. See `Dependencies/d3dx.ini`.

- The default `vk_backend = native` uses the game's Vulkan device. If SPIR-V compilation is unavailable, the runtime can fall back to D3D12. Only the D3D12 backend needs the driver to present through a D3D12 swap chain.
- Check `dxcompiler.dll` for HLSL to SPIR-V compilation and `SPIRV-Tools-shared.dll` for SPIR-V pattern support beside the DLL. See `docs/runtime-dependencies.md`. Retain the D3D11 Core and providers such as RabbitFX. Check `docs/unified-shader.md` for supported translations.
- `hash_vulkan` selects the original module hash. Without it, `hash_dx12` or `hash` can apply. Two passes can bind the same textures, so compare module, stage and entry point when distinguishing them.

## Indexed draws and mesh overrides

Locate the original indexed draw and `checktextureoverride = ib`. With `track_region_hashes`, check which range the hash identifies. Compare first index, count, base vertex, replacement VB strides, `ElementFormat`, IB width and subdraw bounds. If `handling = skip` ran without a replacement draw, fix that path first. See [Meshes and LOD](../xxmi-mod-authoring/references/mesh.md) for buffer and LOD checks.

## Descriptor sets, slot numbering and buffer reads

For each stage record the descriptor set, binding, array element, resource type, XXMI slot and sample ordinal. Keep these identifiers separate.

- `cbN` follows uniform block order within the stage. `tN` follows declaration order for textures and read-only storage buffers. Check the startup setting `vk_buffers_first`, which places storage buffers first for graphics stages before the pixel shader. See `DirectX11/vk/VkDrawPath.cpp`.
- `ps->cb_size(n)` reports a count of 16-byte vectors derived from the accessed range when known, otherwise from the block size. The descriptor range itself stays unchanged. `->Uint(byteOffset)` and `->Float(byteOffset)` read the game's mapped UBO with its dynamic offset applied. GPU-writable buffers, including storage or transfer destinations, are ineligible. Handle unavailable reads returning -1. `store_async` is synchronous here.
- Fixed pixel texture slots can follow a unique candidate in the same set when CB size, formats and slot spacing agree. Ambiguity preserves the original numbering. Check the direct caller, nested lists and post commands on the same draw. Dynamic slots and `ps->srv_sampled(n)` use physical indices. Consult `INI/shader-resources/README.md` and check the separate limits of fingerprint `map_resources`.

## Pass identification and texture restoration

Follow the Core's `OverrideTextures` and `checktextureoverride` calls in execution order. For each branch identify the views that classify the pass, the destination to replace and the current view to restore. Preserve toggle conditions, branch priority and the fallback draw.

Suppose t18, t19 and t20 have formats 99, 83 and 28, and the mod writes a color texture to t18. BC5 at t19 helps identify the pass. If a prior replacement at t19 should leave this decision unchanged, check the original view there. Save the current t18 immediately before writing and restore that saved view when the draw finishes.

**Resolve the physical slot before changing a format test.** In `tools/harness/vk/case/tests/material.ini`, fixed t5 can map to physical t0. After a replacement, both `ps-t5->format` and `ps-t[0]->format` can read 71. In that case `ps->srv_original_format(0)` still reports 28 and `ps->srv_original_format(5)` returns -1 if the game left slot 5 empty. Substituting `ps->srv_original_format(n)` for `ps-tN->format` can silently change a branch. For a dynamic slot, compare `ps-t[$slot]->format` with `ps->srv_original_format($slot)` at the same index. If the mapping is unknown, retain the current condition and capture the slots with and without the earlier override.

For a verified pass where the second distinct sample is the normal map, place this fragment in the caller's save/restore scope. The caller declares `$slot` and `ResourceNormal`. If another override must survive the subdraw, save the current view at the resolved slot immediately before writing it. A second `SnapshotInitialTextures` call in the same draw cannot capture a newer view.

```ini
$slot = ps->srv_sampled(1)
if $slot >= 0
    if ps->srv_original_format($slot) == 83
        ps-t[$slot] = ref ResourceNormal
    endif
endif
```

An original BC5_UNORM view (83) can coexist with a current BC7_UNORM view (98). Treat -1 as unknown. Check channel encoding, sRGB, coordinates and subsequent writes. For several passes consider TextureLayout in `INI/materials/README.md`. For more fixtures see `tools/harness/vk/case/tests/lod_texture.ini` for `this` replacement and `tools/harness/vk/case/tests/filter_restore.ini` for snapshots. Use the game's observed hashes and ranges.

## Texture filtering and attachment access

For dHash and RGBA v1 filtering, verify an initialized sampled 2D color view, stable descriptors and a compute-capable queue. Exclude storage images, render targets and update-after-bind descriptors. Recheck after upload and in later frames because results arrive asynchronously. See `INI/filters/texture-filtering.md`.

Vulkan ignores `ps-sN` writes. `DLL_GAME_TEXTURE_COPY` is 0. `DLL_GAME_TARGETS` can expose metadata for supported single-sample 2D attachments in single-subpass framebuffers. That capability does not grant copy or write access to game attachments. Distinguish dynamic rendering and imageless framebuffers.

## SPIR-V pattern rules

Use `INI/spirv-shader-regex/README.md` and [shader patching](../xxmi-shader-patching/SKILL.md).

- **Draw eligibility.** `SpirvPattern` applies to vertex and pixel stages on mod draws that inherit game shaders. Original game draws and paths that supply their own `vs` or `ps` are ineligible. Fingerprint callbacks and whole-binary replacements have separate eligibility rules.
- **Group syntax.** Give each group a `shader_model` and the required `InsertDeclarations`. Use `.SpirvPatternA` and `.SpirvPatternA.Replace` for edits. A legacy `.Pattern` in this group checks reflection declarations only. Keep `.Pattern.Replace` and DXIL patterns out of the group. Check `spirv_projection` restrictions for explicit projections.
- **Insertion points.** Work from `vk_patched\<hash>-<vs|ps>.before.spvasm`. Insert types and constants at `@zz_globals` and entry code at `@zz_entry`. Preserve markers needed by later patterns. Branches at entry must rejoin the marker's block. Allocate fresh IDs with `temps`. Vertex shaders cannot use OpKill or implicit-LOD sampling.
- **Activation.** Match the 1D declaration to `[Rendering] ini_params`. Choose unused t registers per stage and verify the mod binds the declared texture on that stage. A collision with a game register can prevent use of the patch. A group with no additional texture can affect other mod draws. Preserve the original output when the IniParams flag is off.
- **Pipeline selection.** Compare `.after.spvasm`, validator output and patched shader demand in `vk_report.txt` with the pipeline used on the target draw. Early frames can use the original while the worker builds the patch. Distinguish `vk_cache_patched_shaders` from `vk_cache_pipelines`. The HLSL checker in `tools/harness/vk-shader/README.md` compares DXC and FXC registers. Check appearance separately in the game.

## Draw diagnostics

With `[Hunting] vk_dump_hashes = 1`, `vk_shaders.csv`, `vk_draws.csv`, `vk_report.txt` and `vk_shaders/` connect module hashes and entry points to game and mod draws. See `docs/frame-analysis.md` for captures under matching scene conditions.

For missing capture data, check transient attachments, multiple subpasses, active queries, dynamic rendering and uncertain array elements. Cross-check the log. Test the disabled toggle and other characters, repeat after reload and restart, then restore diagnostic settings.
