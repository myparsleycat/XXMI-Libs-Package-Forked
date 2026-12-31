# Mesh resources and analysis

[Mesh fingerprints](mesh-fingerprints.md) and [Auto LOD](common-lod.md) share immutable input data. Hash overrides, learned aliases and LOD decisions still have separate execution rules. The [follow-up plan](#follow-up-plan-for-primary-mesh-identity) describes a future change in decision order.

The shared unit is a verified upload plus its interpretation. This lets a buffer selector, a complete mesh and a skin producer reuse the same bytes and digests. Eligibility depends on the current program and submission. Keeping it in the consumer lets a reload discard every decision while retaining reusable analysis. It also keeps the optional LOD candidate index, worker and history out of fingerprint-only configurations.

## Ownership

| Layer | Owns | Lifetime |
| --- | --- | --- |
| [INI loader](../DirectX11/IniHandler.cpp), [command compiler](../DirectX11/CommandList.cpp) and [rule compiler](../DirectX11/mesh/Program.cpp) | Static command expansion, eligible file bindings, selector actions, index counts, input slots and sizes, LOD declarations and layout filters | One configuration |
| Backend | Resource identity, writes, binding offsets and strides, available CPU bytes, submission and execution evidence | Resource, recording or draw |
| [`Mesh::Resources`](../DirectX11/mesh/Resources.cpp) | Snapshot admission, priority, immutable upload IDs, retained bytes, conflicts and shared analysis storage | Continuous period with a consumer |
| [`Mesh::Analysis`](../DirectX11/mesh/Analysis.cpp) and [feature extraction](../DirectX11/mesh/Features.cpp) | Normalized streams, individual digests and indexed surfaces | Verified capture, bounded independently of the program |
| [`Mesh::Runtime`](../DirectX11/mesh/Runtime.cpp) | References, observation tickets, exact learning, ambiguity, matching and revocation | One compiled program |
| [`LodProgram`](../DirectX11/lod/Runtime.cpp) | Landmarks, source ownership, weighted votes, component matching, history, triangle checks, pose and bone remapping | One compiled program and its submissions |

The compiler enables the complete mesh table only for indexed rules, vertex stream rules or skin inputs. Independent selectors, learned buffers and skinned parts use their own observation table. Exact observations supply references to the store. Only candidates that may have to be reconsidered when a new reference arrives retain the extra digests for matching.

A backend handle or a GPU address can be reused. A descriptor hash can identify a rule without uniquely identifying bytes. An upload ID contains a process-wide version, data hash and byte count. A view adds the hash used for normal override lookup. Verified consumers receive versions above one. Version one records an unverified capture and zero carries no proof. For a repeated hash and size the store compares the incoming bytes against the retained block, including in LOD-only mode. Equal bytes can reuse the retained version. This comparison trades upload time for protection against ambiguous unversioned lookups. A conflicting upload with the same hash and size cannot borrow the original version. Once detected, the conflict also prevents unversioned lookups for that data hash in the store.

The material used for a possible replacement has a separate lifetime. A surface match is insufficient to change a draw. The configured sections, binding sizes, target slots, filters, current override precedence and backend proof must also permit it.

## Compile and capture

1. Parsing enables capture for consumers that can need early uploads, including pending includes. The existing command compiler finishes resolving command lists before linking the feature programs.
2. The compiler gathers one capture requirement from the linked LOD geometry limit, fingerprint rules, explicitly declared buffer sizes and manual capture settings. It publishes the shared store before starting the fingerprint runtime. No feature needs a dummy program for the other one.
3. A backend supplies bytes at a known upload or readback point. The store reserves space under its mutex, copies outside the lock and publishes an immutable upload. The backend selects the copy operation for write-combined memory. A concurrent incomplete reservation supplies no usable bytes.
4. The store admits up to 2,048 snapshots and 32 MiB of payload, with an 8 MiB copy budget per frame. It evicts unpinned ordinary entries before preferred sizes. The LOD limit and declared sizes protect relevant data from unrelated large uploads. The verified capture limit is 4 MiB per buffer. A rejected or evicted upload cannot prove a new match.
5. Reload retires the old program. Immutable data can survive when its consumer remains enabled. Selector resolution, reference eligibility, links and LOD history belong to the new generation. Removing the final consumer detaches the store. Active jobs retain their own ownership until completion.

## What can be shared

| Input | Reusable computation | Kept outside the shared key |
| --- | --- | --- |
| Position upload, stride and offset | Finite XYZ, signed-zero normalization and position digest | Unused attributes and binding slot |
| UV upload and stride | Original bytes and digest | The selected channel and format are checked when matching |
| Four float weights and four unsigned bone indices | Weight validation, sorted bone and weight pairs, normalized digest | Only a full mesh needs the original weight digest. Only a qualifying LOD candidate needs its active bone set |
| Index upload and element width | Unsigned 32-bit index order | A partial range cannot supply a whole-buffer selector |
| Four upload IDs, XYZ and UV layout, width, first index, count and signed base | Surface order and indexed corner digest | Backend, shader, slot assignment and replacement rules remain part of the caller's decision |

A single analysis lock serializes cache fills on the worker and explicit capture paths. Rechecking the surface key after resolving the inputs lets concurrent requests share the index walk. Resource capture has a separate lock, and the store never calls the analysis code while holding it.

The analysis cache retains up to 8,192 stream records. Up to 384 of them can retain canonical row data, with a combined limit of 16 MiB. This allows three distinct vertex streams per mesh at the previous capacity of 128 complete meshes. Row eviction moves the record to a second LRU list. A later buffer lookup can still use its digest, and a mesh can rebuild just the rows it needs when the bytes are available. UV rows share the immutable allocation. Normalized rows do not pin the snapshot table. A bounded map holds the last 256 inserted surface keys. It can serve different interpretations of one upload without another index walk when the same inputs recur. Exact key comparisons protect against table collisions. Missing uploads can be retried. Invalid content is tied to its immutable identity.

The independent buffer path and the complete mesh worker use the same results. Manual token export may request analysis explicitly. The regular draw path does not enter the analysis cache to use a completed match. Auto LOD uses raw position and weight landmarks, component-specific packed formats and triangle evidence. Fingerprint normalization would erase distinctions required for those tests. LOD-only operation does not need to compute fingerprint digests.

## Backend obligations

| API | Input evidence | Work that remains on use |
| --- | --- | --- |
| [D3D11](../DirectX11/HackerContext.cpp) | Creation data, immutable IA buffers, tracked default-buffer writes, stream-output generation and pose | Read the current IA state for each eligible draw. Batch contiguous streams, share matching slots with LOD and hand the retained bindings to restoration. A rebind, unknown command, unwrapped context or stream-output pose requires the appropriate live checks |
| [D3D12](../DirectX11/dx12/DrawPath.cpp) | Resource serial, complete view, upload version, address and write stamps, queue ordering and alias tracking | Share proven views across observers only for matching slots. Revalidate each submission, including deferred compute and index proofs. An overlapping write or recycled address invalidates the proof |
| [Vulkan](../DirectX11/vk/VkDrawPath.cpp) | Command-buffer update records, generation, handle lifetime and valid ranges, mapped or packed component data | Reuse the current write for repeated slot queries within the recording. Invalidate affected entries on writes or reuse. Submit evidence from executed command buffers only |

The exact override lookup remains authoritative. The compiler keeps the resolved sections and checks dynamic draw predicates when applying them. An observation ticket refers to an immutable input in one generation. The render thread observes the completed prefix for a frame and still checks the live decision link for revocation. Recording a draw alone cannot authorize learning. Repeated draws can reuse completed hits and definitive misses without submitting new analysis. Learned buffer hits keep the compiled rule and still check the publication frame and live link. A pending result or missing upload is different from a proven mismatch.

An indexed LOD match includes position and blend data hashes, vertex count, position stride, UV stride and mesh layout. Index validation remains range-specific. Consecutive identical indexed observations can reuse the combined match and range check if the generation is still live and the uploads have no known conflict. Component matches also depend on the backend source revision. A recording coalesces adjacent equal LOD observations. A different level between two observations is significant, even when both ends are equal. Device, queue and frame history still participate in live decisions.

## Follow-up plan for primary mesh identity

The implementation above preserves the current decision order. The following policy migration is a separate project. The target has three distinct records.

- **Identity** uses a versioned digest of primitive kind, interpreted attribute layout, corner count and the ordered canonical corners of the selected range. Each corner carries finite XYZ, UV data and canonical influences. Index widening, an equivalent vertex permutation and a shift compensated by the base vertex can describe the same part. A changed UV seam, winding or influence changes the key. Unreferenced vertices stay outside this part key.
- **Replacement evidence** binds an identity to a compiled rule and a valid submission. It includes the stream sizes, layout, range, slots, command filters, producer identity and any required whole-buffer digests. A raw vertex blend binding can require the original weight order even when a compute producer accepts reordered influence pairs. A part identity alone cannot authorize a whole-buffer replacement. Explicit single-buffer selectors retain their own keys.
- **Optional LOD relation** records a directed mapping from an observed target identity to a source identity, the remap where needed and the revisions of the supporting evidence. It can be learned from submitted observations even when an exact override wins the current draw. It is never a permanent alias between resource hashes. Disabling Auto LOD omits the relation index, history, work queue and extra observations.

The planned execution order is shown below. A failed binding or submission proof preserves the game's draw. Only a confirmed absence of a primary replacement permits the optional relation lookup.

```mermaid
flowchart TD
    A{Existing override claims the draw?} -->|Yes| B[Run the existing commands]
    A -->|No| C{Primary identity result}
    C -->|One rule| D{Replacement evidence valid?}
    C -->|Pending or ambiguous| E[Keep the original draw]
    C -->|Known identity without a rule| F{Auto LOD enabled?}
    F -->|No| E
    F -->|Yes| G{One verified relation?}
    G -->|No| E
    G -->|Yes| D
    D -->|No| E
    D -->|Yes| H[Run the compiled replacement and restore bindings]
```

Each phase should end with code review, correction of findings, a clean build and a comparison against the preceding phase.

1. **Separate identity from replacement eligibility.** Implement the part key above and preserve the full upload and range evidence separately. Keep exact resource hashes as the first lookup. Define the proof required for direct, skinned and independent replacements separately. A matching mesh with incompatible bindings must be observable without authorizing a replacement. Test UV seams, winding, index widening, changed influences and the distinction between raw blend order and compute influence order.
2. **Compile a single observation plan.** Take the union of declared inputs, learning requirements and optional relation inputs per backend and pipeline. Emit count, slot, stride and range filters and a list of required analyses. Keep explicit buffer selectors usable without whole-mesh learning. With both consumers off, require the existing exact-only path. With LOD off, require zero relation jobs, candidate scans and relationship storage.
3. **Introduce a generation-scoped identity index.** Resolve immutable geometry to candidate IDs once per input. Maintain ambiguity, negative evidence and reverse dependencies. Publish results only after successful submission and reject stale generations or missing write proofs. Version the persistence schema and segregate previous records. First run the index in comparison mode, retaining existing decisions. Compare exact, recovery, ambiguous, missing and revoked outcomes on all backends.
4. **Make LOD a consumer of identities.** Build optional relationship candidates from stable source IDs and backend evidence. Retain distinct tests for shared geometry, compact remaps, packed components and skinned producers. Key cached edges by both endpoint identities, the evidence revision and the relevant policy. Index affected edges for invalidation. Require round trips and independent geometry checks where applicable. Never merge two IDs solely because an edge was accepted.
5. **Switch the execution policy.** Resolve exact matches first, then eligible primary identity matches, then verified LOD relationships only when explicitly enabled. Preserve explicit targets, filter and command order, pre/post restoration and the original draw on missing or contested evidence. Exercise simultaneous exact and inferred matches, changed sources, partial draws, reload while busy and queue reuse. Compare captured outputs before switching the default.
6. **Retire duplicated program state.** Remove redundant observation and candidate indexes once the comparison results agree. Repeat the per-API validation matrix, warm and cold benchmarks, memory-pressure tests and real-game capture comparisons. Measure frame-time tails and worker backlog separately. Keep a reversible policy switch until parity is established.

## Validation

The comparison used the source at `740eba061d7d18e948ebcd1d6835227f33b3a133` and the working tree from this change. Both were built as Release x64 with MSVC 14.52. The machine had a Ryzen 7 9700X. The checks below used isolated fixtures. No game or launcher files were changed.

### Correctness

- The full Release x64 rebuild and 20 local CI checks passed. These include D3D11 reload and context handling, D3D12 upload hashes and object lifetime, Vulkan binding lifetime, shader cache and SPIR-V checks.
- The [mesh harness](mesh-fingerprints.md#reproduction) covers the three rendering APIs. The modes are off, learn and recover. The anchors are IB, VB0 and VB2, each with Auto LOD off and on. The tests compare actual stream output or rendered colors. They exercise exact, changed, incompatible, explicitly retargeted and conflicting inputs. All 54 combinations passed. The D3D12 skin suite passed, including command lists, queues, aliasing, deferred uploads and split LOD streams. With region tracking enabled, D3D12 retained the original rendering for a descriptor-based index hash and applied the override for the exact region hash in both versions.
- Vulkan produced matching colors and picture checksums on all 20 `test_*` and `bench_*` fixtures in `tools/harness/vk/check.sh tests`. The upload, submit, queue and LOD checks passed, including packed component revocation and multi-level transitions.
- A temporary differential harness compared 720 generated inputs. It varied XYZ offsets, five position strides, six UV strides, bone order, tied weights, signed zero, 16-bit and 32-bit indices, subranges and base vertices. The four independent feature results and five surface queries per input matched across builds, including rejected data. Of 3,600 queries, 255 had invalid streams and 1,420 had invalid ranges or indices.
- A separate concurrency test used eight readers, 40,000 requests across 384 ranges, 8,000 identical uploads and 1,000 changes to snapshot priorities. The duplicate uploads preserved the version and copy total. After detaching the store, readers could finish using their old snapshots. Recreating the same keys with changed bytes assigned new versions. The new store rejected old views.
- A separate MSVC checked-iterator run cycled through 24,000 stream keys and 6,000 complete inputs. It verified component digests, index order and 12 restorations of the same pinned mesh after cache turnover.
- A D3D11 fixture switched between recovery, learning, an incompatible draw filter, and a disabled configuration using the harness's F10 simulation. Both builds showed the original output until recovery was visible in a later frame. Disabling the last consumer prevented recovery on the old bindings after re-enabling. Recreating the inputs restored the match. The same checks passed across a reload between executions of three deferred command lists containing 240 draws. The test exercised generation changes without assuming any worker completion order.
- D3D11 rebind check. Both builds kept the original weights on all 12 frames when the UV binding changed before the index check. An experimental build that trusted the previous binding unconditionally replaced 11 of those frames. The LOD case also retained the original weights after a rebind.
- D3D11 revocation check. After an independent position alias recovered, a second exact upload supplied the same XYZ with different padding in the same configuration. When the worker published the ambiguity the original position returned. The UV, blend and index replacements continued to apply in both builds.

### Repeated draw work

Separate instrumented builds counted calls in `HackerContext.cpp`, `CommandList.cpp`, the resource registry and the mesh and LOD implementations. Each case used 38,400 warm draws. The table reports calls per draw, including ordinary command execution. IA counts combine `IAGetIndexBuffer` and `IAGetVertexBuffers`. A single getter can read several slots. Handle queries include fast cache hits in `GetResourceHandleInfo`.

| D3D11 case | IA calls before | IA calls after | Handle queries before | Handle queries after |
| --- | ---: | ---: | ---: | ---: |
| Disabled, ordinary miss | 1 | 1 | 0 | 0 |
| Exact hash, fingerprints enabled | 7 | 5 | 6 | 6 |
| Mesh recovery | 10 | 4 | 8 | 4 |
| Mesh recovery with a separate LOD source | 20 | 12 | 12 | 4 |
| Rotating independent bindings | 2 | 2 | 1 | 1 |
| Rebinding all four buffers | 5 | 3 | 5 | 5 |
| Indexed LOD replacement | 10 | 6 | 4 | 4 |

Neither build requested a new snapshot, copied upload data, decoded vertex streams, ran a surface analysis, compared mesh candidates or collected LOD votes in the measured warm batches. Both builds continued to observe eligible draws. For the LOD replacement, the earlier code entered both the cached mesh lookup and the cached range check once per draw. The combined result avoided all 38,400 calls to each. The rotating and combined independent cases also avoided 38,400 calls each to the runtime observation table. A published alias still needs its live link.

### Storage

With MSVC x64 the mesh observation entry decreased from 472 to 224 bytes. The independent entry is 112 bytes in both builds. The previous fixed arrays held 4,096 mesh and 8,192 independent entries for a total of 2,850,816 bytes. The corresponding storage is 1,835,008 bytes with both active, 917,504 with just one and zero without either. These numbers exclude container bookkeeping, snapshots and worker state. An observed candidate awaiting further references carries a 216-byte value in the dependency map, plus its key and allocation overhead. The old map held a pointer and the result was embedded in every observation. The new surface cache allocates entries on demand. Each canonical vertex charges 44 bytes plus the UV stride. The UV data shares an allocation with its upload.


### CPU analysis

The first test requested four independent digests, then analyzed the complete mesh with the same inputs. Each trial used fresh upload identities. It excluded capture time and included resolution in the new code. XYZ had a 16-byte stride, UV a four-byte stride and weights a 32-byte stride. The index buffer had three 32-bit indices per vertex. The table reports medians of 135 samples per size and build from nine alternating pairs of launches. Each process discarded two warmups. All paired checksums agreed.

| Vertices | Four buffers, µs before / after | Additional mesh, µs before / after | Total, µs before / after | Total reduction |
| ---: | ---: | ---: | ---: | ---: |
| 1,024 | 45.2 / 45.7 | 117.4 / 74.0 | 162.4 / 121.7 | 25.1% |
| 32,768 | 1,445.7 / 1,261.5 | 3,945.1 / 2,358.6 | 5,388.4 / 3,625.3 | 32.7% |
| 131,072 | 5,771.9 / 5,039.5 | 15,945.8 / 9,499.8 | 21,740.4 / 14,520.2 | 33.2% |

Totals are medians of complete trials. The component medians need not sum to the total. Regular draw matching submits this analysis to the worker.

The repository's `check_mesh_features.bat` uses simpler vertex data. Thirteen alternating launch pairs each timed 11 fresh decodes and index walks per size. The old fixture called the decoder directly and discarded its rows after each walk. The current fixture resolves snapshots and retains rows for reuse. The small case was slower with that extra work.

| Vertices | Decode, µs before / after | Range, µs before / after | Logical row bytes in both |
| ---: | ---: | ---: | ---: |
| 1,024 | 46.7 / 53.0 | 68.2 / 68.6 | 49,152 |
| 32,768 | 1,645.5 / 1,458.2 | 2,193.3 / 2,120.5 | 1,572,864 |
| 131,072 | 6,470.9 / 6,002.0 | 8,889.1 / 8,526.0 | 6,291,456 |

A second isolated test included snapshot lookup and retention on both sides. It compiled the earlier snapshot and decoded-list routines with a local frame counter, a normal memory copy and no logging. The new side used `Resources` and `Analysis`. It measured the time to obtain normalized streams after capture, excluding the first decode in each launch. The first workload changed all three upload identities. The second changed the position upload's padding and reused UV and weights. Each row shows medians across 11 alternating launch pairs. Peak snapshot payload and stream checksums agreed between builds.

| Vertices | Versions | All new, µs before / after | Position only, µs before / after | All new, private MiB before / after | Position only, private MiB before / after |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1,024 | 800 | 56.2 / 48.6 | 55.1 / 7.7 | 43.03 / 44.48 | 21.57 / 18.88 |
| 32,768 | 25 | 1,678.8 / 1,452.1 | 1,674.9 / 233.6 | 50.73 / 51.22 | 31.30 / 26.57 |
| 131,072 | 11 | 6,705.2 / 5,869.0 | 6,706.0 / 942.3 | 49.84 / 52.86 | 45.83 / 48.35 |

For 11 versions of the small mesh with both caches enabled, the decoder took 56.2 / 50.7 µs. Process memory can increase under sustained churn. Per-stream retention can use more of the 16 MiB budget than whole-mesh eviction, and the cache keeps small digests after discarding rows. The 384-stream limit reduced private memory in the 800-mesh, all-new case from 51.83 MiB in an intermediate build to 44.48 MiB.

### Upload cost

An isolated test timed admission, copying and reuse with a synthetic data hash and ordinary CPU memory. The baseline used the same stand-ins for the frame counter and copying as in the retention test. Nine pairs alternated launch order on a fixed logical processor. For each size the test measured 32 to 4,096 fresh uploads per launch, each followed by 8 to 128 captures of identical data. It checked that each new payload was copied once, that duplicates kept the same return value and that the disabled path admitted nothing. The table reports medians of per-process medians in nanoseconds. It excludes backend hashing and does not model reading from write-combined memory.

| Size | Capture mode | Fresh ns before / after | Identical ns before / after |
| --- | --- | ---: | ---: |
| 256 B | LOD only | 300 / 300 | 25.8 / 35.2 |
| 256 B | Verified | 300 / 300 | 34.4 / 35.2 |
| 64 KiB | LOD only | 3,100 / 2,700 | 25.8 / 971.9 |
| 64 KiB | Verified | 3,000 / 3,000 | 982 / 973.4 |
| 1 MiB | LOD only | 164,000 / 149,200 | 25 / 17,262.5 |
| 1 MiB | Verified | 160,200 / 148,800 | 16,887.5 / 16,587.5 |
| 4 MiB | LOD only | 661,700 / 494,900 | 37.5 / 76,325 |
| 4 MiB | Verified | 697,800 / 493,900 | 74,975 / 77,062.5 |

Fresh 4 MiB uploads in verified mode took 698 / 494 µs. The earlier implementation zero-initialized its vector before overwriting it. The shared upload allocates uninitialized bytes for the copy. The disabled calls were too short to resolve reliably. The clock advanced in 100 ns increments and the sub-100 ns values are batch averages.

The LOD-only path previously accepted a repeated hash and size without reading the input. It now verifies equal bytes to reject collisions while the original is retained. A repeated 4 MiB upload took 76.3 µs, close to the existing verified path. This work occurs on a new capture, including a repeated write. Reusing an unchanged binding does not trigger the comparison. A workload that continually re-uploads the same large buffers can therefore cost more even when its draws are cheaper.

### Repeated D3D11 time and memory

An isolated build of the D3D11 context harness used the regular Release DLLs without the work counters. It alternated the launch order across 20 pairs per case. The draw thread used a fixed logical processor during measurement. After warmup it issued 300 batches of 128 draws per launch on WARP. The table reports the median across launches of each batch percentile divided by 128. The timed interval excludes Present. CPU cycles per draw use the aggregate draw-thread cycle count over those batches. The memory columns report process private bytes and the working set after each case, in MiB. Allocator state, WARP and harness memory are included. The two independent binding cases run in the same process, in the order shown.

Pairs in the first five numeric columns are before / after. The last two columns separate the median percentage change within each measured pair from ordinary variation. A/A is the median absolute p50 difference for four interleaved pairs that used the baseline DLL on both sides. Four control pairs give only a rough indication of variability.

| Case | p50 ns | p95 ns | Cycles | Private MiB | Working set MiB | Paired p50 | A/A p50 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Disabled, ordinary miss | 2848.5 / 2867 | 3692.5 / 3825 | 10837 / 10852 | 109.98 / 112.46 | 36.40 / 36.55 | +0.4% | 1.6% |
| Exact, both disabled | 4333 / 4301 | 5103.5 / 5036 | 16493 / 16355.5 | 103.55 / 103.13 | 34.12 / 34.01 | -0.9% | 1.1% |
| Exact, fingerprints on | 4493.5 / 4504 | 5218 / 5224.5 | 17086 / 17085 | 105.65 / 102.75 | 36.65 / 34.96 | +1.2% | 2.3% |
| Exact, both enabled | 5246 / 5208.5 | 5980.5 / 5815.5 | 19708 / 19459 | 107.02 / 105.49 | 36.96 / 36.06 | -1.1% | 0.6% |
| Mesh recovery | 4458.5 / 4392 | 5348.5 / 5209 | 17037.5 / 16705 | 107.49 / 105.96 | 36.82 / 35.29 | -1.4% | 0.7% |
| Recovery, LOD on without a source | 4492 / 4406 | 5305 / 5236.5 | 17133 / 16750.5 | 106.95 / 107.53 | 37.38 / 35.93 | -2.2% | 2.8% |
| Recovery with separate LOD source | 5448 / 5277 | 6036.5 / 5840.5 | 20428 / 19845 | 105.04 / 104.97 | 36.70 / 35.83 | -3.1% | 0.4% |
| Rotating independent inputs | 3834 / 3858.5 | 4659 / 4604.5 | 14726.5 / 14686.5 | 107.55 / 109.00 | 37.80 / 37.67 | -0.5% | 2.8% |
| Rebinding all four buffers | 4147 / 4146.5 | 4802.5 / 4874.5 | 15672 / 15704 | 114.57 / 116.22 | 39.50 / 39.06 | +0.1% | 1.4% |
| LOD replacement | 4950 / 4745 | 5670 / 5360.5 | 18616 / 18017.5 | 104.88 / 103.94 | 34.13 / 34.24 | -3.4% | 1.9% |
| LOD replacement, fingerprints on | 4886.5 / 4772 | 5611 / 5453.5 | 18453.5 / 18115 | 105.87 / 105.24 | 36.97 / 36.00 | -2.5% | 0.9% |

The biggest measured reductions in D3D11 median time were in the LOD replacement and joint recovery workloads. The disabled and rotating cases took about 0.6% longer by the ratio of medians. The disabled p95 increased 3.6% and the four-binding p95 increased 1.5%. Changes of this size were also seen in repeated launches of the same DLL. The work counters provide stronger evidence for the eliminated operations.

The independent case verifies the learned bindings before and after timing. In an earlier development run one frame at the end of warmup still used the original bindings. The cause was not isolated. The measurement harness allows up to 64 additional frames for asynchronous publication and fails if the expected result does not arrive. No final run needed the additional wait. The unmodified timing of the standard regression checks also passed. The exact case with both features enabled uses a single index check. A separate test configuration ran two matching index checks that both wrote to the same `ResourceSaved` slot before restoration. This overwrote the original binding with its replacement in both builds. The comparison uses one check to avoid that configuration error.

### Repeated D3D12 and Vulkan recording

For D3D12 and Vulkan, separate copies of `skin.cpp` and `harness.cpp` timed the indexed draw loop in the application. Each case used 12 alternating pairs and four baseline control pairs. Each process recorded 128 indexed draws per frame, discarding 32 frames and measuring 128. The recording thread ran on a fixed logical processor during each batch. Uploads, initial bindings, submission, waits and presentation were outside the interval. Each launch had to produce the expected final test color. The D3D12 compact case changed levels every two frames. The Vulkan LOD case used the 40-vertex automatic fixture. D3D12 used the regular descriptor hash, and Vulkan used region tracking. The test disabled debug-layer and hash-dump overhead. The native Vulkan fixture reported a GeForce RTX 4070 SUPER.

The columns have the same meaning as in the D3D11 table. Memory was sampled just after the last recorded draw batch. Process figures include the test scene, graphics driver and other allocations. These are CPU recording measurements. They exclude the cost of executing the recorded commands on the GPU.

| Case | p50 ns | p95 ns | Cycles | Private MiB | Working set MiB | Paired p50 | A/A p50 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| D3D12 · Disabled, ordinary miss | 64.1 / 65.2 | 107.8 / 109.8 | 291 / 284.9 | 208.71 / 208.61 | 108.53 / 108.55 | +1.2% | 11.6% |
| D3D12 · Exact, both disabled | 1208.3 / 1210 | 2059.8 / 2080.9 | 5212.9 / 5319.8 | 218.46 / 217.53 | 116.79 / 116.80 | +4.3% | 5.7% |
| D3D12 · Exact, fingerprints on | 1253.1 / 1320.3 | 2086.7 / 1988.3 | 5302.8 / 5803.1 | 221.25 / 218.20 | 119.69 / 118.01 | +5.9% | 9.2% |
| D3D12 · Mesh recovery | 1667.5 / 1530.1 | 2435.6 / 2365.6 | 6748.1 / 6336.6 | 222.33 / 219.40 | 120.46 / 118.46 | -9.4% | 3.7% |
| D3D12 · Recovery with separate LOD source | 2039.4 / 1780.8 | 4066.8 / 2962.5 | 8702.8 / 7649.1 | 222.12 / 222.40 | 120.74 / 120.04 | -15.6% | 2.2% |
| D3D12 · Compact LOD transitions | 1311.7 / 1376.5 | 2225.4 / 2148.8 | 5365.3 / 5727.1 | 219.89 / 219.00 | 117.49 / 117.10 | -6.0% | 11.7% |
| Vulkan · Disabled, ordinary miss | 458.8 / 465.3 | 791.8 / 753.5 | 1961.4 / 2012.1 | 208.04 / 207.51 | 162.09 / 162.04 | -1.0% | 6.4% |
| Vulkan · Exact, both disabled | 1099.4 / 1052.3 | 1887.9 / 1856.7 | 4623 / 4672 | 277.29 / 276.94 | 166.23 / 166.25 | -4.3% | 5.4% |
| Vulkan · Exact, fingerprints on | 1158.4 / 1070.5 | 1869.2 / 1888.7 | 4831.7 / 4741.5 | 279.79 / 277.94 | 169.07 / 167.26 | -3.8% | 2.2% |
| Vulkan · Mesh recovery | 1095.3 / 1059.8 | 1888.3 / 1763.7 | 4933.3 / 4587.4 | 280.38 / 277.80 | 169.09 / 167.25 | -4.3% | 13.7% |
| Vulkan · Recovery with separate LOD source | 1613.8 / 1546.8 | 2661.4 / 2506.3 | 6829 / 6431.3 | 281.40 / 280.24 | 169.45 / 168.54 | -7.0% | 10.6% |
| Vulkan · LOD replacement | 1393.3 / 1355.1 | 2285.9 / 2346.4 | 6147.7 / 6107 | 270.73 / 270.32 | 158.54 / 158.48 | -1.1% | 2.5% |

All 384 launches produced the expected test color. D3D12 recovery with a separate LOD source had the clearest reduction. Its paired median decreased 15.6% and paired thread cycles decreased 18.6%. By comparison, the Vulkan paired median decreased 7.0% with 10.6% variation in the baseline controls. The Vulkan result alone does not establish a general speedup. The D3D12 compact test had a lower paired median but a higher ratio of medians. The exact and disabled results also varied across launches. Neither the recording harnesses nor the WARP fixture measures in-game frame rates.

The first D3D12 exact-hash run with fingerprints enabled showed a paired increase of 5.9% against a 9.2% baseline variation. A separate repeat with 24 measured pairs and eight baseline pairs gave 1,241.2 / 1,199.4 ns, a paired change of -5.8% with 4.3% baseline variation. All 64 additional launches produced the expected color. The two measurements disagree on the direction of the change, so no consistent timing change is established for exact matches.
