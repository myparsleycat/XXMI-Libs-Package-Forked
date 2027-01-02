---
name: xxmi-mod-authoring
description: Use for XXMI fork modding in GIMI, SRMI, WWMI, ZZMI and EFMI. Covers INI syntax, command lists, resource selection, materials, mesh overrides, automatic LOD, menus, media and compatibility across DLL versions. For live session control alone use xxmi-runtime.
---

# XXMI modding reference

## Topics

| Question | Relevant knowledge |
| --- | --- |
| Which texture should a draw sample? | [Materials and resources](references/materials.md) covers texture hashes, dHash and RGBA `v1:` filters, slots, masks, emission, color, samplers and buffer reads. |
| Which geometry does a draw use? | [Meshes and LOD](references/mesh.md) covers VB/IB ranges, `bf1:` fingerprints, resizing, skinning and distance transitions. |
| Which shader or pass should run the effect? | [Shader patching](../xxmi-shader-patching/SKILL.md) covers shader hashes, `sfp1-` and `sff1-` selectors, patterns and replacement binaries. See `docs/ini-language-extensions/shader-fingerprints/README.md`. |
| How does a control affect the mod? | [Menus and media](references/interaction.md) covers WebView2 bindings, mouse capture, video textures and sound. |
| Which API rules affect the result? | [D3D12 modding](../xxmi-dx12-modding/SKILL.md) covers compute skinning, DXIL, render targets and DXR. [Vulkan modding](../xxmi-vulkan-modding/SKILL.md) covers descriptor mapping, attachments and SPIR-V. The `DX12` operand can be 1 on either API. |

These topics can overlap. For example, a normal map shared by several outfits may need a mesh condition to select the outfit, a shader condition to select the pass and a material binding to select the texture slot. Use only the conditions needed to distinguish the target.

Paths refer to the [fork checkout](https://github.com/myparsleycat/XXMI-Libs-Package-Forked) matching the target DLL. In the repository, the root is `../..` from this directory. If a linked skill is missing, look under `skills/` in that checkout. Use `docs/ini-language-extensions/README.md` to distinguish fork features from upstream D3D11 syntax at `eee4e2af`. Check defaults in `Dependencies/d3dx.ini` and resolve questions about parsing and execution in `DirectX11/IniHandler.cpp` and `DirectX11/CommandList.cpp`. Flag any capability that depends on an unverified build.

## Override scope and command execution

- **Identity.** A texture hash can recur across meshes. A VS/PS pair can recur across draws. Useful evidence includes the original shader stages or CS, VB/IB hashes and ranges, texture slots and view formats. A working mod for the same importer can illustrate the calling convention. Use observed target hashes and fingerprints in active rules. Keep unknown selectors in a disabled draft until the relevant original is available.
- **Command execution.** For overrides invoked through `checktextureoverride`, the resource bound when the check runs determines which override can match. Trace the call from the Core or provider through nested lists, including the branch, phase and number of calls per pass. A later callback cannot change a draw that has already run.
- **Replacement.** Place `handling = skip` in the branch where the replacement draw and resources are available. Wrap a replacement draw once. Restore bindings in the same scope so the original branch, adjacent passes and other characters retain their behavior.
- **Ordering.** Repeated `run`, `match` and `fingerprint` entries carry meaning. A dictionary round trip can collapse them or reorder pre and post commands. Preserve unrelated key bindings, defaults, provider dependencies and relative paths.

## INI state, bindings and callbacks

The following paths are relative to `docs/ini-language-extensions/`.

| Need | What to check |
| --- | --- |
| Toggle or frame state | See `variables/README.md`, `parameters/README.md` and `expressions/`. Use `global persist` for preferences that must survive reload. Check whether `persistent_variable_key` uses namespace or path. For exact integer flags in floats, see `examples/binary-flags.md`. |
| Per-object history | See `examples/per-object-state.md` and `examples/pool-based-tracker.md`. Use `@Resource` only for the lifetime of that resource. Persisting its ID cannot identify content across runs. |
| Slot search, restoration or callbacks | See `examples/slot-scan.md`, `examples/slot-range-capture.md` and `examples/command-list-callbacks.md`. Verify the proxy namespace and how recursion terminates. |
| Buffer regions or layout changes | See `examples/constant-buffer-region.md`, `resources/resource-regions.md`, `resources/stream-output.md` and `input-layouts/README.md`. Use `ref` to retain the same resource or `copy` to preserve its contents at a particular time. |
| Shader scope | See `command-lists/shader-draw-scope.md`. A PS callback runs too late to affect subdraws already submitted by a VS callback. Run the subdraw list inside `CustomShader`. `draw = from_caller` reuses only the parent arguments. |

For FIFO pools with expiration, the fork fills empty slots first and then replaces the least recently updated entry. Without expiration, allocation order controls replacement. For proximity queries, see spatial indexing in `pools/indexing.md` and `SpatialHash` in `resources/resource-metadata.md`.

## Importer configuration and compatibility

The active `d3dx.ini` determines the include tree through `include`, `include_recursive` and `exclude_recursive`. Mods may be a junction. Several active INIs can share one namespace, and commands can call across namespaces. Resolve variables, keys and resources against the loaded files, excluding disabled copies.

Core registration and DLL feature support are independent. For registration errors, trace the value passed to `RegisterMod` through variable assignments to the Core version check. For API or feature questions, compare the session or startup log with the deployed DLL and its timestamp. A manual DLL update can leave the package version unchanged.

An older parser can discard an entire line containing an unknown operand. Initialize a capability variable to zero in `[Constants]`, assign the operand on a separate line in `[Present]`, then branch on the variable. Unknown sections or commands may still fail to parse. When necessary, ship mutually exclusive base and fork configurations.

## Importer-wide resource settings

Check the scope and activation time of settings before changing them. Keep global changes separate from the mod and document how to restore them.

- Missing lower mips after a copy warrant checking `match_lower_mip_textures` and the required `track_texture_updates` settings. For implicit IB reuse on D3D11 check `track_implicit_index_buffers`. Diagnose region hashes, image filters and mesh LOD separately.
- For startup cost and duplicate files, inspect `share_duplicate_resources`, `resource_cache_mb`, `prefetch_resource_files`, `prefetch_resource_opens` and `cache_wic_textures`. Identical read-only files can share a GPU resource, so its address alone cannot distinguish outfits.
- For first-use or reload delays, check `shader_regex_background`, `shader_cache_policy`, `shader_precompile_limit` and backend caches. Measure hash availability under `dx12_defer_upload_hash` separately from reuse cost under `dx12_evict_idle`. Preserve caches that may contain learned observations.

## Evidence for different questions

| Question | Evidence |
| --- | --- |
| Can the configuration load? | File references, variable collisions and active includes. `xxmi-runtime` can confirm loaded mods and diagnostics. |
| Which branch and bindings reached the draw? | Draw bounds, both sides of the relevant condition and saved versus restored state. `xxmi-frame-analysis` and `xxmi-resource-analysis` expose draw and resource evidence. |
| Does the effect look right? | `xxmi-validation` supports matched camera and lighting comparisons. Useful controls include toggles, adjacent passes, LOD changes, initial and settled frames after reload, and restart. |
| Did performance change? | Measure comparable workloads separately with `xxmi-profiling` and capture disabled. |

For tests that must leave the installation untouched, place independent baseline and candidate copies outside all loader search paths. Copy the selected mods, Core and shared providers with their relative paths intact. Check links, absolute paths and writes to user settings or caches. Match initial settings and toggles across runs. Verify the original file list and contents after testing and remove the test directories.
