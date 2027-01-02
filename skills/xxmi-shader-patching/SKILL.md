---
name: xxmi-shader-patching
description: Use for XXMI shader selection and patching across DXBC, DXIL and SPIR-V. Covers shader hashes, fingerprint rules, pass isolation, ShaderRegex patterns, cross-API translation and whole-shader replacement.
---

# Shader selection and patching reference

Use the [fork checkout](https://github.com/myparsleycat/XXMI-Libs-Package-Forked) for the target DLL. In this repository, resolve paths from `../..`. If a linked skill is missing, look under `skills/` in that checkout. Start with `docs/ini-language-extensions/shader-fingerprints/README.md`. Check parsing in `DirectX11/IniHandler.cpp` and group execution in `DirectX11/ShaderRegex.cpp`. For `v1:` selectors, see [texture filters](../xxmi-mod-authoring/references/materials.md#image-filters). For `bf1:` selectors, see [buffer fingerprints](../xxmi-mod-authoring/references/mesh.md#direct-buffer-fingerprints-and-local-recovery).

## Rule types and scope

| Intent | Rule |
| --- | --- |
| Run commands for a known original | Use `[ShaderOverride...]` with `hash`, `hash_dx12` or `hash_vulkan`. Vulkan checks its dedicated value first, then the DX12 or base fallback. |
| Keep a callback across hash changes | Start with a Strict `[FingerprintOverride...]`. Verify what else matches before broadening it. |
| Require both structural similarity and a code pattern | Use `[FingerprintRegex...]` with a real pattern subsection. A group without a pattern is invalid. Older DLLs may ignore a fingerprint key added to an ordinary `ShaderRegex` group. |
| Change part of a shader or preserve a D3D11 effect | Check [translation and patch patterns](references/patterns.md) and the relevant [D3D12](../xxmi-dx12-modding/SKILL.md) or [Vulkan](../xxmi-vulkan-modding/SKILL.md) guidance. |
| Replace an entire binary | Use `[FingerprintFix...]` and supply the applicable `replace_dxbc`, `replace_dxil` or `replace_spirv` files. See [binary compatibility](references/patterns.md#whole-shader-compatibility-and-precedence). |

## Combining exact hashes and shader fingerprints

Here the pixel shader is the primary stage. The optional exact PS hash and the PS fingerprint both require the companion VS on the same draw. Supply observed tokens and retain any resource predicates, draw guards and pre/post phases.

```ini
[FingerprintOverrideCoat]
hash = <original-ps-hash>
match_fingerprint = <pixel-token>
match_vs_fingerprint = <vertex-token>
run = CommandListCoat
```

- Within a valid selector, the hash and fingerprint are alternatives. Additional constraints apply to both. A double match runs the section once. A separate old section can run the command twice. Check ordering dependencies because Strict callbacks follow existing callbacks and Family callbacks follow Strict.
- Use up to 64 individual same-stage references in `match_fingerprint` or one generated Family token with `match_mode = family`. Narrow the set with `match_outputs` masks, exact `match_resources` counts or byte constraints on one buffer via `match_cb_bytes` and `match_cb_used`.
- Only Override rules support companion stages. Use one token for each distinct partner via `match_vs_fingerprint`, `match_hs_fingerprint`, `match_ds_fingerprint`, `match_gs_fingerprint` or `match_ps_fingerprint`. All stages must use the same mode. Omit the primary stage from the partners. Compute shaders have no partners. Skipping an indirect D3D12 compute call can affect the entire batch.
- Paired selectors cannot set `filter_index`. If another list reads that filter, it still needs a provider. Separating the commands from the filter is safe only when their selection and ordering stay equivalent. Check the consumers after a hash change.
- For moving slots, see [resource mapping](references/patterns.md). Whole-shader fixes cannot use this mapping. Check the manual's coverage and reload section for stage, resource and early-depth restrictions.

## Pass and mesh specificity

Join `shader-draws.tsv` with `log.txt` by frame and draw within one capture. Compare IB, first index, count and bindings. A VS/PS pair can match several meshes. For a mesh-specific change, use the existing mesh branch. Equal `INDEX_COUNT` values alone cannot distinguish meshes. Calling `checktextureoverride = ib` again can duplicate subdraws.

Count executions on targets and exclusions. Without exclusions or a complete scan, report that uniqueness remains unverified. For code changes, compare output with the effect off and on, check other characters and repeat after reload and restart.

## Fingerprint reference data

A useful reference identifies the original API, format, entry point, stage, hash, companion stages on the same draw, bindings and intended effect. A reference set can include multiple target scenes, nearby passes to exclude at the same stage, and separate scenes for review. Other meshes sharing the same VS and PS are especially useful exclusions.

A `ShaderOverride` can select a known shader by hash alone. Fingerprint rules require original shader features. The following sources provide those features when they are missing.

### Connected session

1. Check `xxmi_get_access`, `xxmi_list_sessions` and `xxmi_get_session` for permissions and `shader_analysis` support. If collection is needed, begin `xxmi_shader_analysis`, keep its analysis ID and check status for scan completion and `source_unavailable`.
2. Request a fingerprint with `xxmi_inspect_shader`. Pass the returned `shader_id` to `xxmi_search_shaders` and `xxmi_compare_shaders`.
3. Give `xxmi_generate_shader_rule` the include, exclude and review sets. Validate its `rule_id` with `xxmi_validate_shader_rule`. Treat incomplete or inconclusive results as unresolved. When export is authorized, `xxmi_export_shader_rule` writes a disabled `.ini.disabled` draft.
4. End any collection you started when the analysis finishes or stops early.

### Local capture

Use `[Hunting] marking_actions = fingerprint` for an individual `sfp1-` token. For a scene, enable `capture_shader_fingerprints = 1` before shader creation. Keep `shader-draws.tsv` and `shader-*.sfc` together. Record IDs are process-local.

Run `ShaderFingerprintTool.exe replay .\capture` from the matching release. When Family matching is justified, generate a new output file with confirmed labels. For example, use `ShaderFingerprintTool.exe family .\Draft.ini --include .\day\shader-3.sfc .\night\shader-8.sfc --exclude .\other\shader-4.sfc --review .\holdout`.

Recapture missing originals, `insufficient` records and obsolete access layouts. A single stale member can invalidate the selector even when the prefix and SFC version look current. A hash alone cannot supply a fingerprint.
