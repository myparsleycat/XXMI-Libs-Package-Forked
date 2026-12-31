# Mesh fingerprints

Static vertex and index buffer overrides can survive changes to the game hash. A mod can carry a fingerprint of the original buffer in its INI. For existing hash-only mods, the experimental matcher can also learn local references from a working game version. An old hash or replacement file alone cannot supply the original fingerprint.

## Direct INI declarations

Enable `extended_rendering = 1` in `[Rendering]`. Put the token in the mod's `[TextureOverride...]` section. The example uses the four-vertex test fixture. Replace the entire token and file details with those for your game. The active shader or importer must run `checktextureoverride = vb0` on the original binding.

```ini
[TextureOverridePosition]
fingerprint = bf1:position:0:16:0:0:4:2296f4b49d94fd88e1b8c2efb8f077946af8e557301ee7d5834bbff271407966
vb0 = ResourcePosition

[ResourcePosition]
type = Buffer
stride = 16
filename = position.buf
```

To obtain the value, enable one of these options **before the original buffer is uploaded**. Restart if the game has already loaded it. Capture the game binding with replacements disabled.

- In `[Hunting]`, set `marking_actions = fingerprint`, enable hunting and mark the selected VB or IB. Narrow the vertex slot if the selection is ambiguous. Marking copies the token without the key. Use `clipboard` to copy ordinary hashes.
- In `[Rendering]`, set `analyse_fingerprints = 1`. Run Frame Analysis with `dump_vb dump_ib` and look for `fingerprint=bf1:...` on the corresponding binding in `log.txt`. A missing or evicted original upload or unsupported layout yields no token. Disable capture when finished.

The syntax is `bf1:<role>:<slot>:<stride>:<offset>:<format>:<count>:<digest>`. Roles are `position`, `blend`, `texcoord` and `ib`. Slots are zero-based or `ib` for an index buffer. The decimal fields describe bytes per element, byte offset within the element, DXGI texture coordinate format code (zero for other roles) and element count. The final field contains 64 hexadecimal digits. See [Independent buffer matching](#independent-buffer-matching) for the data covered by each digest.

A token identifies the original binding across D3D11, D3D12 and Vulkan. The compiler indexes each declaration once. Vulkan vertex formats are translated to DXGI codes during pipeline creation. A different slot, byte layout or vertex count still requires another token. Index streams compare widened indices, so the original 16-bit and 32-bit formats can match. Resource tracking, submission checks and learned references remain backend-specific.

The development syntax containing an API name is no longer accepted. For D3D11 and D3D12 remove the API field. For Vulkan recapture the token so the format code is converted as well.

`checktextureoverride = vb[$slot]` uses the slot resolved for that check. Matching sections run through the ordinary TextureOverride command lists. Conditions, variables, nested vertex-to-index checks, `handling = skip`, `run` and explicit replacement draws keep their normal meaning. Check the index buffer before rebinding it. A paired post check can reuse a direct match after a nested command invalidates the slot cache if the same resource, offset and stride or index format are still bound. Draw filters still refer to the original call. For example, two sections can use the same token to suppress the game draw and draw a particular part.

```ini
[TextureOverrideMeshIB]
fingerprint = <original IB token>
handling = skip

[TextureOverrideMeshPart]
fingerprint = <same original IB token>
match_first_index = 0
handling = skip
ib = ResourceMeshIB
run = CommandListDrawPart
```

A single static file assignment must match the original slot, count and vertex stride. The same checks apply when a statically expanded `run` or `pre run` contains only that assignment. For `ib = ResourceIndices`, use `format = R16_UINT` or `R32_UINT`. The index width can change. A command list issuing replacement draws must supply compatible buffers and in-bounds ranges for its own draws.

D3D11 and D3D12 graphics input layouts require both weights (`BLENDWEIGHT` or `BLENDWEIGHTS`) and indices to identify Blend. Position can share its stream with normal and tangent attributes. Skinning reads the original position and weights. The stream-output binding itself does not identify either input. A separate texture coordinate stream can contain color and additional UV sets. All attributes must fit the stride. The token records the offset of TEXCOORD0 and covers the entire stride. When a D3D11 or D3D12 pass exposes only a separate float4 COLOR0 instead, its auxiliary stream uses the same `texcoord` role with DXGI format 2. Capture both tokens if passes use both layouts.

For D3D12 compute skinning, use the original Position or Blend token on the `skinning` line of the capture. These correspond to the virtual vertex slots exposed by the importer during the dispatch. A graphics pass can also check the original weights through the skinned output. The submission check follows the producing dispatch across command lists and ordered queues. An intervening overwrite cancels the replacement draw.

With `allow_buffer_resize = 1`, a size-only override can specify `override_byte_stride` and `override_vertex_count`. For a skinned mesh, repeat the producer's Position (vb0) or Blend (vb2) token in that section. Specify the **output** stride. The replacement `draw` sets the actual vertex count.

- D3D12 reserves space in the private skin output when the dispatch matches the input.
- D3D11 allocates the empty stream output before the first draw. At INI load, the compiler pairs the size rule with a producer that binds vb0 and issues a non-indexed draw. The original vertex count and output stride determine the expected allocation size. If multiple size rules cover that allocation, including a hash match, the largest capacity wins. Other empty default vertex buffers with the same stream-output descriptor and size can also receive extra capacity. Only a matching source fingerprint can select the producer commands.
- A D3D11 vertex buffer with initial data can also match a standalone size override at creation. Use a complete, unambiguous stream with its own stride. An enlarged immutable buffer retains its original content length for matching. Padding does not become part of the fingerprint.

Omit draw filters and iteration limits from size rules. Reloading the INI cannot resize a live D3D11 allocation.

- Keep an optional `hash =` in the same section for exact matches. Normal hash and fuzzy matches that pass the current draw filters take priority. A hash filtered out for this draw leaves other explicit selectors eligible. Fuzzy resource selectors cannot share a section with a buffer token.
- Repeat `fingerprint =` for alternatives in one section. A section appears once per matching token. Multiple sections sharing a token run in ascending priority and section name order. Two unconditional static replacements without explicit priorities disable that key. Their exact hashes remain eligible. A conflicting key cannot fall through to a learned match. A malformed declaration retains its optional hash and stays out of automatic buffer learning.
- When D3D11 or D3D12 region tracking is enabled, a direct declaration requires a draw covering the entire buffer from offset zero. An indexed draw with no explicit vertex count cannot prove full VB coverage. Use the existing region hashes for packed or partial ranges.
- Direct selectors run in all three learning modes, including the default `mesh_fingerprints = 0`. They require no saved cache. The compiler indexes tokens at load or F10. The worker computes the digest on first verified use of a buffer version and layout. Early draws may keep the game buffer until a later frame. Repeated draws reuse the decision and still check binding identity, draw filters and submission validity.

## Automatic learning and recovery

```ini
[Rendering]
extended_rendering = 1
mesh_fingerprints = 1
```

| Value | Effect |
| --- | --- |
| 0 | Disable learning and automatic recovery. This is the default. |
| 1 | Learn from exact matches and report decisions. |
| 2 | Also run the original override for a uniquely verified match after normal lookup misses. |

Use mode 1 while the original mod works. Visit each relevant part and pass. Check the info log for a saved reference before updating the game. Keep the same executable path, cache directory and graphics API. Try mode 1 again after updating, then select mode 2 to test recovery. F10 recompiles rules. Buffers uploaded while the feature was off may need to be recreated. Changing extended_rendering requires a restart.

Existing hash matches, fuzzy overrides, skinning and [automatic LOD](common-lod.md) retain priority. Recovery neither changes INI files nor installs a global hash alias. A recovered draw cannot teach the matcher a new reference.

## Eligibility

The loader examines optimized command lists, expands bounded static calls and checks file sizes and strides. It recognizes the following rules.

- **Independent buffers** use one direct file binding to a fixed vertex slot or the index buffer. The check must run on the original binding. An index replacement declares R16_UINT or R32_UINT. Each record carries its own layout, element count and content digest. No other stream needs to be present.

- **Indexed rules** select up to four ordered sections for a hash. Together they bind static vertex buffers, skip the original draw and end in one constant `drawindexed`. The range must match the original draw. The loader accepts paired buffer save and restore operations. Runtime filters must select every section.
- **Stream rules** bind a static file to one vertex slot and leave the draw to the game. A hash must select one section with one reference assignment and no post commands. The source and destination slots must coincide. D3D11 immediate contexts and D3D12 can learn a set of these rules from an actual indexed draw. A size match only selects which inputs to observe.

The stream matcher records which exact checks ran and verifies their resulting bindings together. If a later version misses all hashes in a learned set, all original checks must still run and the current filters must select every rule. All buffers are prepared before changing the first slot. Recovery is scoped to the game draw. A partial exact match, missing check, unexpected binding, incompatible file or competing set prevents automatic completion. Vulkan handles single file bindings separately.

Variable draws, branch-dependent commands, buffer size overrides and unverified shader effects remain outside this subset.

### Independent buffer matching

| Input | Compared data |
| --- | --- |
| Position | Three finite float32 coordinates per vertex, with signed zero normalized. Padding can change. |
| Blend | Four float32 weights and four uint32 bone IDs. The four pairs are sorted together per vertex. The same weight and bone limits apply as for [complete indexed input](#complete-indexed-input). |
| Texcoord | The complete stream, including all bytes in each stride, with the same declared format. |
| IB | All indices in order, widened to uint32. The input can switch between 16 and 32 bits. |

The worker indexes these records by backend, producer, role, slot, layout, count and digest. Index width is excluded after widening. A different vertex slot, stride, offset or format needs a new reference. D3D11 and D3D12 resolve automatically aligned offsets for the first attribute of a stream and for bone indices immediately following weights. A position sharing a slot with bone indices cannot be matched as an independent position. Distinct old hashes for the same key block recovery. The original check still applies current draw filters. A full indexed stream set keeps the joint checks described above. An independently recognized stream cannot bypass the checks on a complete set.

D3D11 checks independent bindings on the immediate context. It accepts immutable buffers and non-shared, non-tiled default buffers with an intact creation upload and tracked writes. An update, a copy to the buffer or binding it for GPU writes invalidates that upload. A deferred write takes effect on execution. An untracked command list invalidates outstanding default-buffer evidence. D3D12 requires a tracked static upload and checks its version again at execution. Vulkan requires fixed vertex input descriptions and a whole vertex buffer update or a complete matching index range in the command buffer. With region tracking off, draws can use a subset of a fully updated IB bound at offset zero. Each draw still has to satisfy its own filters. Packed updates and region tracking require an exact range. In recovery mode the Vulkan shim binds verified standalone replacements for the game draw and restores the original bindings immediately afterward. D3D12 and Vulkan keep an explicit mod binding that precedes the check. Dynamic layouts, arbitrary packed subranges and writable GPU outputs are outside this contract.

### Complete indexed input

The input contract is a single-instance triangle list with separate position, texcoord and blend streams, and a 16- or 32-bit index buffer. Base vertex and first instance must be zero. The input layout identifies the slots. Position uses three finite floats. The blend stream has four float weights followed by four unsigned 32-bit bone indices per vertex. Weights must be finite, within [0, 1] and sum to a value in [0.99, 1.01]. Bone indices must be in [0, 4095]. The sum tolerance accepts rounded input without normalizing it. All texcoord and blend bytes must agree. Each replacement stream must have the original stride and vertex count.

The worker compares SHA-256 digests of ordered XYZ, texcoord bytes, blend bytes, sorted influence pairs, widened indices and indexed corners. Signed position zero and unreferenced position padding can differ. Index width can change. The matcher rejects changes to winding, vertex order, active bones, inactive bone bytes, layout, slot assignments and index range. It cannot prove equivalence across bone renumbering, part splits, vertex reordering or new shader interpretations.

| Backend | Required evidence |
| --- | --- |
| D3D11 | Immutable original buffers. A deferred list contributes observations only when executed. Immediate stream output can supply position for a blend-only consumer when a fresh, full point-list producer and current source streams agree. |
| D3D12 | Tracked default-heap uploads with matching views, resource serials and queue visibility. Recheck at submission using the existing predication path. Separate compute skinning uses the additional checks below. |
| Vulkan | Matching vertex and index updates recorded in the command buffer. The layout uses float3 position, a four-byte unsigned attribute and float4 weights. A uint4 bone index attribute can follow the weights at byte 16 of the same 32-byte stream. Complete mesh references distinguish passes that declare this attribute from those that omit it. Host-mapped and compute-produced meshes lack sufficient evidence. Buffers with shader device address usage are excluded from fingerprint matching even if shaders only read them, because writes through device addresses are not tracked. |

### D3D12 compute skinning

When a mod replaces a virtual skinning draw through a matching Blend override, the dispatch supplies the game's original position and weight buffers. The indexed consumer supplies the UV and index views. The tracker joins them at queue submission only if the output address, resource serial, extent, stride, frame, configuration and execution order agree. An intervening overlapping write invalidates the producer. The four source uploads need visible, complete content versions. Unavailable snapshots or unverified views can prevent learning even if the mod is visible.

Compute references describe submitted uploads. The exact override may be keyed by the original Position or Blend hash. A virtual output hash based on the vertex count cannot identify a mesh. The loader reuses the skin command scan to link the override to its static position, blend and texcoord files, vertex count, highest required bone and indexed parts in the same INI namespace. The supported override binds both skin inputs for the producer and binds UV and weights before checking the index buffer for the consumer. The usual command interpreter retains draw filters, branches and material lists. A separate UV override can also initiate the part check. The worker also learns a complete IB digest for a submitted exact skinning reference when the IB has a compiled part rule. After an IB hash change the candidate must pass the current draw filters and match the skin rule's INI namespace. A simultaneous producer and IB change requires both decisions to remain valid at submission.

Vertex counts filter subsequent dispatches. First use submits the original input versions for analysis. Compute matching accepts reordered bone and weight pairs when all four pairs per vertex, XYZ, UV bytes, index order and range still agree. It requires the same compute shader and stream layout. A changed palette convention that leaves all these inputs identical cannot be detected. Direct draw recovery retains its byte comparison of the blend stream.

In mode 2 the worker publishes a unique rule per producer and a separate decision per indexed range. A conflicting rule revokes producer selection. A later dispatch checks the original inputs and palette capacity and runs the original override into a separate output. The game still skins its original vertices. Each indexed draw needs its own verified UV and index views, compatible part and bound mod buffers. For a previous pose, the extra vertex stream must match the same rule and producer in the preceding frame. Queue submission checks both dispatch identities, overlapping writes, resource serials and upload versions before enabling the mod draw. Repeated passes can share one upload proof. A failed proof selects the game draw.

Compute recovery requires default-heap inputs tracked from creation. Placed buffers must have exclusive storage throughout their lifetime. An overlapping buffer or an opaque placement on the same heap invalidates that evidence even after the alias is destroyed.

The UAV capability flag alone does not establish a write. A view in a CPU-only descriptor heap can remain unpublished. Copying it into a shader-visible heap, binding a root UAV or exposing the buffer as a UAV counter permanently disqualifies that resource. Indirect root UAVs and untracked writes prevent recovery from UAV-capable inputs on the device.

Direct and indirect ray dispatches preserve eligibility when the DLL can track every UAV through descriptor heaps and global root bindings. A local root UAV can take its GPU address directly from a shader record. Dispatching a pipeline with such a binding, unknown state metadata or embedded DXIL subobjects keeps the device-wide restriction. The check includes parent pipelines and imported collections. Ray scene recording, unbounded root palettes, unknown extra streams and missing input data can also prevent recovery.

## Lifetime and diagnostics

An independent D3D12 input may be a placed resource if tracking proves that its allocation has remained disjoint and read-only. Recording and submission both check the source. A heap alias, writable view or untracked write can prevent replacement.

The D3D12 recording thread remembers the original view by address, slot, byte size, layout and configuration generation. Frame Analysis can reuse the view even when no matching rules are active. Address reuse, overlapping writes, heap aliases and exposure to GPU writes invalidate the lookup. A permanent resource rejection or a completed selector miss can bypass another direct check. A pending result, a rejected draw filter or an unresolved learned alias cannot authorize that shortcut. The normal hash checks still run when required.

Queued independent buffer jobs retain the source bytes until analysis finishes. Token export, independent selectors and complete meshes share up to 8,192 in-memory results keyed by immutable upload identity and the input fields that affect the digest. Reloading the INI reruns selector matching against these features. A new upload version cannot reuse an old result. If both the original snapshot and the matching feature entry have expired, the buffer must be uploaded again.

Start the Desktop `lod` diagnostic session before reloading a direct declaration. For independent inputs, look for `mesh_buffer_*` events. The index hash identifies the original IB, and the output hash identifies a vertex input. Early failures without an available hash report zero. Events distinguish missing uploads and versions, incompatible ranges and layouts, expired snapshots, selector conflicts, digest mismatches and resource preparation failures. A selected rule can still fail draw filters or queue validation. Use a command trace and a rendered comparison to confirm the replacement.

For warm draws, start a separate detailed profile and filter metrics by `Buffer fingerprint`. Zero counts are omitted. Analysis requests count new independent observations. Snapshot lookups and digest work also include explicit token export, so keep Frame Analysis off while timing. Declared matches precede draw filters. On all three APIs, `decisions reused` counts declared matches served by the binding cache for the same intact upload, layout, slot and configuration generation. Each use still checks draw conditions and replacement availability.

`D3D12 upload lookups` counts attempts to resolve uncached upload metadata during recording for independent buffers and complete indexed inputs. Submission still checks resource identity, write exposure and queue visibility. D3D12 replacements count recorded bindings before queue validation. Source changes count observed replacements of a remembered upload at the same address. For a cold capture, start diagnostics before entering the scene and compare `mesh_buffer_digest`, `mesh_buffer_reused` and `mesh_buffer_selected` by hash.

For D3D12, a whole range copied from a static default-heap buffer can carry its snapshot version through an ordered copy chain. A pending hash follows the same chain when it finishes. A placed or GPU-writable source breaks this propagation. Hashing a full readback over several frames preserves the beginning of the allocation until hashing finishes. For partially hashed uploads up to 4 MiB, the same readback command also copies the already hashed prefix when an existing ring has room. This increases transfer bytes without hashing the prefix twice. A tail-only readback cannot supply a snapshot.

Use the desktop channel's `lod` diagnostics mode for a short capture. Events with stage `lod` and a `mesh_` reason identify the producer and submitted views by their available hashes. A `*_view_missing` or `*_version_missing` reason identifies the unavailable input. A `mesh_matched_views` event precedes final queue visibility checks. Worker events distinguish an evicted snapshot, an unsupported layout, an invalid range and a completed reference analysis. To catch first-use work on existing buffers, start recording before reloading the configuration. A completed analysis does not guarantee a disk write.

Loading and F10 create a configuration generation and a count filter. Uploads enter the [shared mesh resource store](mesh-resources.md) whenever a consumer needs them. The first submitted observation of a complete input schedules analysis. While a decision is pending the original path runs. Repeated draws check current arguments, bindings and the published decision. They do not scan vertices, compare candidate sets, read reference files or wait for the worker. A new index range can reuse decoded vertices.

The first eligible observation of a frame fixes which completed analyses are visible for that frame. A result that becomes ready between a depth pass and a color pass can first apply in a later frame. A new conflict can revoke a decision immediately. Recovery depends on the backend advancing the frame counter.

The shared store accepts uploads up to 4 MiB each, retains at most 32 MiB of snapshots and copies up to 8 MiB per frame. The store evicts unrelated uploads before uploads matching declared byte lengths. Within each group, the least recently used unpinned upload is evicted first. Size alone never selects an override. The analysis cache retains canonical rows for up to 384 streams within a 16 MiB limit, plus up to 256 indexed surfaces. A stream digest can outlive its rows. UV rows share the original bytes. A complete mesh can supply a digest to an independent selector and reuse a digest computed by that selector. A partial index range cannot supply a full-buffer digest.

The queue holds eight jobs and up to 64 additional waiting IDs. D3D11 deferred lists and Vulkan command buffers each collect up to 64 distinct observations per batch. When a batch or the queue fills, a later recording can retry the remaining observations. The compiler enables the mesh and independent buffer tables separately. They hold up to 4,096 and 8,192 entries respectively. Each lookup probes up to 16 entries. A full table can defer new inputs until reload. A D3D12 list holds up to 16 distinct submission proofs. Repeated draws with the same ticket, original views and prerequisites share a proof. A draw that requires another independent binding gets a separate predicate that depends on the preceding one.

Mesh and independent buffer references live under `Shaders/v2/Observations/Mesh` and `Shaders/v2/Observations/Buffers` in the shader cache. Existing compatible mesh records can supply vertex stream digests. An old range digest cannot establish the contents of the entire IB. Clearing the cache or evicting these entries removes learned references. Up to 256 buckets of 64 KiB each are keyed by executable and cache paths. Version 2 records include build identity, role, format, original hashes, participating slots, range and feature digests. The earlier experimental record format cannot supply a complete stream set and must be learned again. Incomplete or damaged buckets block affected ranges. The stored reference contains no mod commands or raw vertex buffers.

With info logging enabled, look for these messages.

- `Mesh fingerprints` counts indexed rules, stream rules and other hashes. A compiled rule alone establishes neither an observed mesh nor a successful replacement.
- `Buffer fingerprints`, `Buffer references` and `Buffer decision` report compiled rules, persistence and first-use lookups. A nonzero lookup still requires successful binding and submission.
- `Mesh references` reports loaded records, incomplete buckets and save results.
- `Mesh streams` reports the vertex count and the size of newly materialized rows. UV rows can share storage with their upload.
- `Mesh skinning` lists candidate hashes and compiled rules at load. With D3D12 hash dumping enabled the report also counts producer and consumer associations. A link only confirms the association. Check `Mesh references` for persistence and `Mesh skin candidate` for comparisons. Desktop LOD diagnostics report `mesh_skin_recovered` when a submission enables a replacement, `mesh_skin_unverified` for failed resource proofs and `mesh_skin_revoked` for a decision that could not be confirmed. Failed source checks identify the position, UV, blend or index stream and the rejected property (serial, version, heap, placement, write exposure or opaque writes).
- `Mesh decision` reports a unique candidate, a miss or a blocked result. A unique candidate still needs valid bindings, filters and successful submission.
- `Mesh budget` reports peak occupied job slots and waiting IDs, plus the number of submission attempts declined when both filled. The worker reports these values for the configuration generation when it drains the queue. Copy totals, peak bytes copied per frame, peak retained bytes and budget rejections cover the lifetime of the shared mesh resource store, which can span reloads.

## Reproduction

Build Release x64 and the D3D11 context, D3D12 skin and Vulkan harnesses. Run the following from the repository root in Git Bash.

```bash
for mode in 0 1 2; do
    for anchor in ib vb0 vb2; do
        MESH_MODE=$mode MESH_ANCHOR=$anchor bash tools/harness/common/check_mesh.sh || exit 1
    done
done
MESH_BENCH=1 MESH_MODE=2 bash tools/harness/common/check_mesh.sh dx11
bash tools/harness/skin/check_mesh_skin.sh
bash tools/harness/common/check_buffer_fingerprints.sh
```

The common harness covers both auto_lod settings. It isolates each D3D11 stream in its own draw and checks standalone D3D12 and Vulkan index replacement across width changes and explicit rebinding. The original fixture teaches the reference. Updated, rival and explicitly retargeted fixtures distinguish recovery, rejection and normal exact matching. The WARP benchmarks each measure 100 batches of 128 draws. The mesh case warms up for 12 frames. The independent case warms up for 16 frames and cycles through three vertex inputs and one index input, including the cost of rebinding them. The combined buffer case binds all four inputs for every indexed draw. This includes the cost of any extra binding reads caused by replacing one slot before checking the next. Draw time excludes Present. Frame time includes Present. Readback checks occur outside the timed batches. These synthetic cases cannot establish game update accuracy.

The D3D12 skin harness uses auto_lod off. It compares complete frames for changes to both producer inputs, an IB width change alone and together with both producer inputs, a Position-keyed override, repeated passes, a previous pose and separate command lists and queues. It checks rejection with an overwritten output, changed indices, an unbounded bone palette, an alias and a GPU-visible UAV. A CPU-only UAV and a non-overlapping placed buffer should still recover.

After direct and indirect ray dispatches, the harness checks that Blend and Position selectors with CPU-only UAVs still match. It expects the original frame when a shader-visible UAV exposes the Blend input or a shader record supplies a local root UAV.

The D3D11 fixture checks that repeated passes in the first frame keep the original output before a later frame recovers. An intermediate UV rebind must suppress recovery even after the matching mesh is known. When learning into an empty cache, the harness can use `--wait-for-reference` to allow up to five seconds for the expected cache files to appear before process exit. The wait runs only in the test executable after drawing.
