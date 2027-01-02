# Shader resource mapping and code patches

Resolve the INI guides below under `docs/ini-language-extensions/`. Paths beginning with `docs/` start at the fork root.

## Resource mapping across shader versions

Read “Follow a resource” in `shader-fingerprints/README.md`. Suppose the first individual PS reference identifies the desired role at t5. Declare both resources and keep the save, replacement and restore in one callback.

```ini
[FingerprintOverrideTint]
match_fingerprint = <original-pixel-token>
map_resources = t5
pre ResourceSavedTint = ref ps-t5
pre ps-t5 = ref ResourceTint
post ps-t5 = ref ResourceSavedTint
```

List only the necessary primary-stage slots, separated by spaces. Supported ranges are t0–127 and cb0–13. A missing or ambiguous role disables the whole callback even on an exact hash hit. `map_resources` requires an individual first reference and is incompatible with a generated Family token or `filter_index`.

Use the same literal slots in nested command lists. A nested TextureOverride has its own slots and a physical `this` binding. Dynamic indices, samplers, UAVs and compiled binary bindings lie outside the mapping. D3D uses space 0. On Vulkan check declaration order, multiple entry points and reordered vertex storage buffers.

## D3D11 translation and shared projections

Read `docs/unified-shader.md` for supported operations. Preserve the existing INI, `Pattern.Replace` sections and dependencies such as RabbitFX or KatFX until you understand which provider supplies each operation. `[Rendering] unified_shader = 1` is the default. After switching it off and reloading, explicit patterns, projections and some existing translations can still run.

- **Candidate selection.** Compare the original fallback, sample order, coordinates, bias, swizzles, temporary registers, clipping and output targets. For multiple automatic candidates the default score threshold is 85 and the margin is 15. Ties fail. Narrow the pass and inputs before changing global thresholds.
- **Explicit projections.** Consult the backend examples for `dx12_projection`, `spirv_projection`, `projection_normal`, `projection_sample` and `projection_uv`. Match the projected DXBC operation to the native insertion point and data flow. Derive registers from the target game.
- **Provider dependencies.** Follow shared namespaces across files. A `FingerprintRegex` group can use `DxilPattern` to verify a declaration and `dx12_projection` to supply a `mov` consumed by a separate `ShaderRegex.Pattern`. Even without `.DxilPattern.Replace`, check the destination register, component mask, captures and instructions left by `.Pattern.Replace` for subsequent groups.

## Pattern syntax and replacement scope

Inspect the original disassembly for types, instructions, capture boundaries and downstream uses. First test the match without `.Replace`. For example, this DXBC group checks an output declaration before running an existing list.

```ini
[FingerprintRegexMap]
shader_model = ps_5_0
match_fingerprint = <pixel-token>
run = CommandListMap

[FingerprintRegexMap.Pattern]
dcl_output o1\.xyzw\n
```

- Use bounded PCRE2 captures and retain required declarations and operations. DXIL and SPIR-V subpatterns run in name order. Failure rolls back the group. Each replacement edits the first match.
- The INI parser trims each line and joins lines without a separator. Insert `\n` for required newlines. A leading `;` starts a comment and a leading `[` starts a section. Keep text after the first `=` on the same line to avoid losing the line.
- For DXIL graphics stages, follow the DXC examples in `dxil-shader-regex/README.md`. Use `.DxilPatternA` on DXIL disassembly. When the group also carries legacy `Pattern` sections, narrow the D3D12 declarations with `dx12_match_*`. Keep SPIR-V groups separate.
- For SPIR-V, start from the vertex or pixel example in `spirv-shader-regex/README.md` and the actual `.before.spvasm` file. Keep stage-specific `.SpirvPatternA` groups separate. Within these groups a legacy `Pattern` can inspect reflection declarations only. Omit `Pattern.Replace`.

## Whole-shader compatibility and precedence

```ini
[FingerprintFixSign]
match_fingerprint = <original-token>
replace_dxbc = Shaders\Sign.dxbc
replace_dxil = Shaders\Sign.dxil
replace_spirv = Shaders\Sign.spv
```

Keep only available binaries. Resolve paths relative to the included INI or runtime directory. Each file must be a multiple of four bytes and at most 16 MiB. Compare stage, entry point, typed inputs and outputs, binding numbers, sampler mode and execution metadata with the original. Embedded D3D root signatures are rejected. Vulkan requires a single matching entry and successful validation. Fix sections accept selectors and paths only.

Explicit DX11 ShaderFixes and patterns that modify code take precedence over a whole fingerprint replacement. Among whole fixes, priority runs from exact hash to Strict to Family. Conflicting winners at one priority or an incompatible or missing winner leave the original in place. Independent command-only rules can still execute.

## Evidence of patch execution

With `[Logging] shader_cache_stats = 1` and `log_level = info`, compare deltas in cumulative Shader selection counters. Verify each step separately, from configuration load and pattern match through patch generation, pipeline use and visible output. Confirm that disabling the effect restores the original behavior.

A shared `filter_index` or cleanup list cannot tell you which provider ran. Follow `docs/desktop-channel.md` to join `commands.jsonl` definition `id` values to event `definition` fields. Count each `execution` once even when a parent and several subdraws share it. Use `mod` to separate their links. Check `ShaderRegex` and `FingerprintRegex` independently, including pre/post phases, condition outcomes and assignments. Confirm the resulting GPU bindings separately.
