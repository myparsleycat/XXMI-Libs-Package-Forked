# Automatic LOD discovery and mapping

The D3D12 and Vulkan draw paths can learn which original indexed draws alternate as the camera moves and use an eligible active replacement on a later draw. The feature is experimental and off by default. It does not modify mod files. [LOD capture](lod-capture.md) is an independent diagnostic and requires no mapping setting.

## Try a transition

1. Set `lod_mode = 2` in the existing `[Hunting]` section of `d3dx.ini` and reload with F10. Enable info logging to inspect the results.
2. Start close enough for the mod to replace the mesh. Move away until the original mesh appears and return along the same path. Keep the subject visible. Check the log for the number of compatible overrides, `LOD verified` or `LOD held`.
3. Set `lod_mode = 1`, reload and repeat the movement. A saved relationship still needs a fresh source match. With an empty database, expect the original mesh on the first distant view. A completed round trip makes the replacement available to subsequent command recordings.
4. To stop automatic replacement, set `lod_mode = 0` and reload. This preserves the database. To remove learned relationships, use the clear binding while the feature is enabled.

| Mode | Discovery | Automatic replacement |
| --- | --- | --- |
| 0 | Off | Off |
| 1 | Adaptive | Eligible draws |
| 2 | Observe and save | Off |
| 3 | Precision | Eligible draws |

Optional settings in `[Hunting]` follow. Choose unused key combinations.

```ini
lod_precision = CTRL ALT P
lod_scan_disabled = CTRL ALT B
lod_scan_disabled_on_load = 0
lod_clear = CTRL ALT K
```

- `lod_precision` toggles the readback budget. Mode 2 stays observation-only.
- `lod_scan_disabled` starts a background scan of INIs under `Mods` with a path component starting with `DISABLED`. Press it again during a scan to cancel. Set `lod_scan_disabled_on_load = 1` for an automatic scan at configuration load. The scanner reads definitions without running commands and discards incomplete or changed inventories.
- `lod_clear` clears in-memory plans and removes the current executable's database. Reload to collect active hints again.

## Eligibility and precedence

The observer records original draws before fast rejection. It consumes submitted recordings once, including linked secondary command buffers or bundles. A reset or configuration change invalidates outstanding observations. A candidate starts with a direct replacement that skips the original draw and draws a mod mesh. It must return to the same source after one or more native levels. A compatible cached signature can shorten the next observation. Overlapping levels, conflicting ranges, duplicate parts, different queues and gaps in visibility can prevent confirmation.

The runtime groups draws by shaders, pipeline, instance parameters, vertex streams and available skin producer evidence. It requires a stable non-blend stream. Each source and target pair must have known, overlapping vertex ranges after applying the base vertices. If either range is unavailable, the original draw stays in place.

D3D12 can recover bounds from submitted index uploads. Vulkan also tracks index uploads whose counts have no active override. When the upload hash alone cannot establish the bounds, both modes can request a GPU copy where the backend permits one. The observer polls for completion without waiting for the GPU.

| Budget | Per request | Per frame | Pending requests |
| --- | ---: | ---: | ---: |
| Adaptive | 64 KiB | 128 KiB | 8 |
| Precision | 256 KiB | 1 MiB | 32 |

At configuration load, the analyzer follows static command lists and simple guarded replacements. It checks fixed file-backed index and vertex ranges, base vertices and instance arguments. Each eligible section needs `handling = skip`, an index buffer and one supported indexed draw. A guard must cover the entire replacement, including the skip and bindings across nested command lists. A caller-relative draw needs identical exact ranges and zero base vertices. Dynamic destinations, unproven resource writes, arbitrary dispatches and executable post actions prevent reuse.

At `CheckTextureOverride = ib`, existing executable commands take precedence. Filter-only matches can coexist. The runtime checks live resources and capacities before appending the current mod's sections to the normal command list. It preserves source order and evaluates guards in the current draw. It never creates a global hash alias.

Each source rule must be assigned exactly once. A split needs independently complete rules for every target. A merge needs distinct index buffers, matching vertex slot sets and unguarded commands. A many-to-many group must meet both conditions. The runtime cannot split a single replacement mesh at an unknown boundary or assume a later draw will complete a partial replacement.

## Optional mapping evidence

On load, matching section names with suffixes such as `LOD1`, `_LOD1` or `.LOD1` contribute hints. To restrict exploration to a specific source and destination, use a single JSON value in `[Hunting]`. The source is the active override hash. The destination identifies the original index range by its raw index-byte CRC32C when available, first index and index count. Use the observed range hash, which can differ from the resource hash in an override.

```ini
lod_select = {"source":"52a140fd","hash":"53dfc077","first":0,"count":6}
```

A mod author can constrain a source `[TextureOverride...]` section to one target. For a split, specify the appropriate target on each independent section. These examples use synthetic harness values. Neither selection bypasses runtime validation.

```ini
lod_mapping = {"hash":"ad2ae6dc","first":0,"count":3}
```

When the original Vulkan vertex attributes expose four byte indices and normalized byte or 16-bit weights, the observer can compare shared vertices across levels. Each required bone needs at least two consistent vertex observations with an unambiguous nonzero weight. The replacement needs an identifiable packed blend stream. Contradictory observations, equal-weight ambiguity without other evidence or missing required rows prevent reconstruction. If the observer identifies a blend slot but cannot sample one or both meshes, replacement requires an explicit palette mapping for that slot.

For known palettes the same key accepts a `blend` object. Each array maps its local bone indices to identities in a common original palette. The remapper resolves source indices to target indices for weighted vertices referenced by this draw. Multiple source indices may resolve to the same target. Optional `source_poses` and `target_poses` are paired arrays of per-row integer fingerprints sampled at the same times. They can disambiguate candidates sharing an identity.

```ini
lod_mapping = {"hash":"ad2ae6dc","first":0,"count":3,"blend":{"slot":1,"format":"u8x4","source_rows":[25,23],"target_rows":[23,25]}}
```

Supported packed formats are `u8x4`, `u8x4_unorm16`, `u8x8`, `u16x4` and `u16x8`. Indices precede weights. The generated buffer is scoped to the replacement. The source file remains unchanged.

## Storage and diagnostics

The file `<executable>.lod.json` lives in the loader directory. Its first line contains the format version, payload length and CRC32C. The second line stores the executable build identity, candidate and verified relationships, and separate active and disabled definition hints. The background writer replaces the file atomically. Missing, incompatible and damaged data require fresh observations. Mod commands and GPU addresses stay out of the database.

A verified entry describes an original transition. The active mod still has to pass dependency checks. A held partition indicates missing or conflicting assignments or an incompatible command or blend dependency. A conflicting group indicates inconsistent draw evidence. If no compatible overrides appear, check the IB command path and the source section before increasing the readback budget.

## Reproduce the offline checks

Build Release x64 and the skin and Vulkan harnesses from the repository root. The rendering checks require a compatible graphics device and the harness build prerequisites.

```bat
tools\harness\lod\check.bat
tools\harness\skin\build.bat
tools\harness\vk\build.bat
python -B tools/harness/lod/render.py
python -B tools/harness/lod/groups.py
python -B tools/harness/lod/render.py --profile
```

The comparison starts with the distant override hidden, checks submitted draw outcomes and compares the final image with an explicit replacement. It also exercises observe-only mode, restart, corrupt cache recovery, forced readback, missing palette rows and reconstructed weights. The group cases compare splits, merges and many-to-many replacements on both Vulkan paths. Profiling prints CPU and GPU milliseconds at p50, p95 and p99 after 60 warm-up frames. Compare repeated disabled runs with observation, precision, adaptive application and an explicit replacement on the same device. The small synthetic scene cannot predict game frame times.

| Importer | Live checks still needed |
| --- | --- |
| EFMI | Per-instance palette offsets, merged bones, different vertex streams and custom skinning callbacks |
| ZZMI | Skin output capacity, late bone producers and levels with different source streams |
| WWMI | Component ranges, group offsets, palette direction, conditional draws and shape keys |

The harness covers D3D12, native Vulkan and Vulkan with the D3D12 backend. It does not establish compatibility with every mod in these games. GPU-only palettes with no observable correspondence and arbitrary custom skinning programs require additional evidence. Direct D3D11 rendering has no automatic LOD substitution.
