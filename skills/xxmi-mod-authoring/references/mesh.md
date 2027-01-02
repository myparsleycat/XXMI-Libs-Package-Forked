# Mesh buffers, fingerprints and LOD

## Vertex and index ranges

For each original draw, collect VB offsets, strides and formats by slot, the IB format, first index, count, base vertex and instance count. When `track_region_hashes` is enabled, distinguish the selected range of a shared buffer from the entire allocation. Verify that `checktextureoverride = ib` sees the original IB before replacement.

The files actually bound in each branch determine its valid draw range.

- **Index width.** Exclude file headers and starting offsets. Divide usable VB bytes by the corresponding stream stride. Decode the IB by its index format. `R16_UINT` uses 2 bytes and `R32_UINT` uses 4. An R16 IB with `stride = 6` and 21,720 usable bytes holds 10,860 indices, or 3,620 triangles in a triangle list.
- **Index bounds.** Check first index plus count against the available indices. Over that exact slice, add the base vertex to the minimum and maximum indices and check both bounds on every per-vertex stream. Handle strip restart indices and per-instance streams separately. Repeat for alternative VBs selected by toggles.
- **Shared draw lists.** When several LODs call one replacement list, verify each original `match_index_count` independently of the replacement `drawindexed` count. Replacement geometry can have a different extent.
- **Output capacity.** If the original output is too small, set capacity on the relevant `[TextureOverride...]` section. Consult `docs/ini-language-extensions/resources/buffer-resizing.md` for `[Rendering] allow_buffer_resize`, `override_vertex_count` and `override_byte_stride`. Use the output stride for capacity. Reloading the INI cannot enlarge an existing D3D11 allocation.

## Direct buffer fingerprints and local recovery

A direct `bf1:` selector travels with the mod. Learned observations belong to the local installation. See `docs/mesh-fingerprints.md` and `docs/mesh-resources.md`.

**Capture an original stream.** Check `[Rendering] extended_rendering = 1`. Disable the replacement and prepare capture before upload. Enable `[Rendering] analyse_fingerprints = 1` with `dump_vb dump_ib` or mark a VB/IB with `[Hunting] marking_actions = fingerprint`. Restart if the upload already occurred. Copy the full original `bf1:` token. An old hash or a replacement file cannot supply it. Recapture development tokens that include an API name.

**Add the selector.** Verify role (`position`, `blend`, `texcoord` or `ib`), slot, stride, offset, format and count. This static example assumes the same layout and count and an existing check on `vb0`. Supply the observed values.

```ini
[TextureOverridePosition]
hash = <original-hash>
fingerprint = <original-bf1-position-token>
vb0 = ResourcePosition
```

- Keep an applicable hash in the same section. A normal match that passes the draw filters takes precedence. Repeat `fingerprint` for alternatives. Keep fuzzy resource conditions separate. Conflicting unconditional static replacements for one token can disable that key without explicit priorities.
- With D3D11 or D3D12 region tracking, direct matching requires evidence of full use starting at offset zero. Preserve existing region hashes for partial ranges.
- For skinning, match the producer input and size the output independently. Keep size-only rules free of draw filters and iteration limits. See [D3D12 skinning](../../xxmi-dx12-modding/SKILL.md#skinning-inputs-outputs-and-mesh-identity) for split producer and consumer paths.

**Check portability.** Direct declarations work in all three `mesh_fingerprints` modes. Mode 0 disables learning, 1 learns and reports exact-version observations, and 2 also permits recovery from a uniquely verified candidate. Compare the first draw with draws after the worker finishes. Verify that a distributed mod works without relying on the author's learned cache.

## Automatic LOD recovery

Identify the path in `docs/common-lod.md` before adding declarations. `[Rendering] auto_lod = 1` enables recovery on reload. The default is off. Explicit overrides take precedence and an override can opt out with `auto_lod = 0`.

- **Same IB, different PS slots.** Trace how a `this` replacement of the original texture relates to a fixed-slot write using the same file.
- **Direct indexed draw with separate positions, UVs and weights.** Give the three command-free anchors and the static Blend replacement one `lod_group` within a namespace. Set `lod_role` to `position`, `texcoord`, `index` and `blend` respectively. For a single level, omit `lod_level` everywhere or keep it consistent. Use `lod_slot` for position and UV slots and verify the actual weight slot.
- **Different palettes or partitions.** `lod_reference` identifies the original Blend data. For this direct path, both Blend records contain four float32 weights and four uint32 bone indices. Use `lod_bone_map` or three synchronized poses per side in `lod_source_poses` and `lod_target_poses`. For `lod_source_parts` and `lod_target_parts` verify concatenation order and full index coverage.
- **Separate skinning passes, shared D3D12 commands or component streams.** Use the requirements for that path. The direct path's 32-byte assumption does not generalize. `dx12_skin_group` serves a separate purpose from the LOD group.

Observe at least two trips from the anchor through the target level and back. Check intermediate levels, passes using previous poses, outlines and toggles. If the mapping remains ambiguous, retain the original and consider an explicit override for that level.
