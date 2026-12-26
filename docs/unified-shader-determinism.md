# Unified Shader determinism and failure recovery

The shared compiler, candidate ranking and native emitters remain in place. The original program, compiled result, links to the current configuration and native pipeline have distinct owners. Failures carry a cause and a recovery policy. See [Unified Shader](unified-shader.md) for user settings and [verification](#verification) for the harness results.

The initial experiments below used disposable builds based on `ff7f267a`. They identify reproducible failure modes. No live game session was available to attribute the player reports.

## Contract

For the same original program, ordered rules, evidence snapshot, material bindings and compiler environment, the selected edits and ordered matches must be identical across registration order, worker scheduling, F10 and cache hits. The same live pipeline and draw inputs must converge to the same applied result once resources become available. A frame recorded during a failure can still use the fallback. Recovery must work without a restart.

Record rule matches, validated native patches and the pipeline and bindings actually used by each draw independently. A successful earlier step cannot establish a later one.

## Baseline evidence and limits

| Experiment | Result | Consequence |
| --- | --- | --- |
| Five previously captured WWMI pixel shaders, RabbitFX 8.5 and KatFXMatcap 1.1 present from startup, early and late registration, cold and warm runs with reload | All 20 runs agreed per shader. Four outputs were byte-identical to the recorded game patches. One was consistently unmatched. | Keep the current 85/15 ranking, tie rejection and validation rules. The replay checked patch generation, without reproducing the full game draws. |
| WWMI core, captured PS `cc8736d5fa5f46f6`, both providers absent at late registration, then both added on reload | F10 missed RabbitFX. Restart succeeded. Early registration, keeping KatFX enabled, or retaining source and declarations in an experimental build also succeeded. The failure reproduced with hunting 0 and 2. | The final INI alone cannot repair omitted registration data. Hunting can retain bytes while declarations are still missing. |
| Two conflicting DX11 guard observations with both per-shader entries available and the rule summary missing | Reversing the warm replay order changed DX12 and Vulkan output. Cold replay detected the conflict. Merging both observations in the DX12 test restored agreement in both orders. | A cache hit must contribute the same evidence as fresh analysis. The inspected WWMI DX11 cache had no guard records. This is a distinct defect. |
| One injected DXIL patch failure, same settings reloaded | One compiler attempt, original output. Dropping the failed entry on reload allowed the second attempt to succeed. | A completed once flag cannot represent a temporary failure. |
| One simulated `E_OUTOFMEMORY` at the first variant creation, driver blob cache disabled | Preparation recovered on demand. A draw-time failure left the original image through frame 300, including a run with repeated unchanged reloads. The shader itself patched successfully. | Foreground and background creation must use the same failure transitions. |
| 137 synthetic PS variants and one VS, six alternating pairs of processes, hunting 2, translation disabled, zero patches | Median cumulative reflection time was 5.23 ms without PS access analysis and 47.79 ms when a disabled translation rule requested it. | Preserve inputs independently of demand. Defer expensive analysis. These are instrumented CPU totals, not game frame times. |

The one-pipeline experiment used the [DX12 harness](../tools/harness/dx12/harness.cpp) with `dxil late-pipelines pipelines=1 meshes=70 passes=1` and the [translated tint fixture](../tools/harness/shader-scope/check_material.py). The 300-frame patched and original controls differed at 19,586 pixels. The retry prototype recovered the exact patched image with descriptor and stream creation, prewarming, a warm shader cache and reload. A persistent error made 10 attempts in 300 frames. Retrying once per frame had made 39 attempts in 40 frames. The tests injected return values in a private build. They do not establish that a reporting player's driver returned that error.

To repeat the fault experiment, disable `dx12_cache_pipelines` and vary `shader_precompile_limit` between 0 and 32. For the preparation case pause before frame 0 for 300 ms and confirm from the trace that preparation ran first. Substitute the first native creation result inside `create_pipeline` in an isolated test build. Keep the original game PSO intact. Compare the final pixel buffer to controls from the same frame and count attempts for the same variant. Exercise the compiler independently by returning `FAILED` once at the `DxilPatchShader` call. The baseline compiler prototype required a reload. The implemented scheduler also retries without one.

The older WWMI trace with a matched RabbitFX rule and a missing active patch predates the equivalent-layout fix in `aaa8d66f`. It motivates draw diagnostics. It cannot identify the cause of new reports.

## Ownership and data flow

| Owner | Owns | Invalidation |
| --- | --- | --- |
| Original shader registry | Immutable input bytes, stage, format, public hash, internal content identity and reflection facts | Last live consumer releases the source. Re-registration can reacquire it. |
| Compiler | Immutable candidate selection and validated output, resource requirements, ordered match identities | A semantic input changes, validation fails, or the result is evicted. |
| Configuration | Resolved callbacks, filter indices, eligibility, recent variants, draw filters and pending links | Successful reload, revoked selection or replacement of a dependent result |
| Native device and source pipeline | Layout compatibility, PSOs, creation status and retry deadlines | Device or pipeline retirement, or a change to the effective descriptor |
| Draw scope | Actual bindings, command state, selected native pipeline and fallback reason | End of the recorded draw |

### 1. Retain recoverable inputs

[shader_info](../DirectX11/dx12/PipelineRegistry.cpp) retains immutable DXBC and DXIL inputs for the lifetime of live pipelines. Each replayable graphics pipeline pins **every present stage**, including unchanged stages that `revive_shader` must copy into a replacement PSO. A PS-only fix can otherwise lose its original VS, GS, HS or DS. Compute pipelines retain their source for hunting and fingerprint selectors that deferred includes can enable after registration.

Keep stable registry identities for the existing hash lookup and shader enumeration APIs. Verify content on reuse and preserve the existing ambiguity quarantine for public-hash selectors. The registry may keep a weak source reference. Pipelines, work items, active compilation, export and fingerprint readers acquire strong references before reading bytes. Retain existing hunting/export behavior through explicit ownership. Replace raw byte pointers that can outlive their owner before enabling reclamation. When an inactive identity becomes live again, requeue it for the current rules even if the append-only shader cursor has passed it.

Only retain mandatory source bytes for live consumers. Charge optional analysis and cache retention separately. The old WWMI inventory listed about 16.5 MiB of VS and PS code. A separate scan of 24,910 historical DX12 cache headers found 14,746 distinct PS source hash/stage/size tuples totaling 230.2 MiB of declared input. Neither number is peak live memory. Avoid process-lifetime ownership of every historical binary. Track live, pinned and peak bytes. On allocation failure preserve the game pipeline, record the missing input, and reattempt acquisition on a later registration. Never fabricate a match or retain a borrowed application pointer.

Keep cheap reflection at registration. When the current stage demands access analysis, build the DXIL access facts, sampler metadata, indexed texture ranges and declaration text once from the original bytes. Build in private storage and publish an immutable result. Do not mutate a binding table already visible to draw readers. Distinguish unrequested, pending, available, unsupported and operational failure. Unsupported analysis needs a reason. A missing compiler, failed allocation or queue rejection cannot become an empty declaration or a negative match.

### 2. Freeze inputs and publish links together

Use the existing configuration writer and read guards. Give each successful configuration a monotonic generation. A compiled result can survive an unchanged reload. Its references to commands and filters must be resolved against the current generation. Keep shader workers and driver workers separate. Queue limits control prewarming only. Queue saturation leaves a demand path.

Use one ordered candidate list for compilation, cache lookup, dependency collection and match decoding. Include the full source identity, stage, entry point where applicable, effective ordered rule identities and contents, fingerprint decisions, policy, frozen evidence, IniParams register, active material slots and ordered aliases, and compiler/validator and emitter compatibility in semantic equality. Exclude pointer addresses, unused array tails and padding. Use a hash for lookup and verify equality. Keep the public INI hash stable. Persist only validated outputs, command-only matches and proven non-matches under a versioned identity.

On F10, invalidate config-owned links, recent pointers, filter decisions and pending work from the previous generation. Preserve valid bytecode and compatible native objects. Schedule required analysis for already-live programs. A worker captures the configuration and device generations, source ownership and expected result revision. Validate them again when publishing. Superseded work releases its resources without touching current links or starting retries.

Use [link_shader_regex](../DirectX11/dx12/DrawPath.cpp) for initial discovery and add a deduplicated completion queue for previously seen shaders. A retry must reach the queue even when the draw filter currently skips that shader. Process due retries from frame maintenance. At the engine's serialized publication boundary, replace only the affected regex-owned links, recompute their filter contribution, update callback-free membership and invalidate dependent draw filters and memoized decisions. Preserve authored ShaderOverride and fingerprint links. Publish the patch and its required callback plan as one revision. A draw must never combine a new patch with old command pointers. Keep pre/post execution in draw scope and reread live resources after pre commands.

### 3. Make DX11 evidence an explicit input

Use one merge operation in [ShaderRegex.cpp](../DirectX11/ShaderRegex.cpp) for cold and cached observations. Store the typed observation with the successful per-shader entry so a hit can replay it without repeating the DXBC disassembly. Key it by the observation format, model, rule, relevant preceding edits and source context. Keep vertex alternatives separate by their existing vertex key.

For each evidence key, missing data contributes nothing, equal values coalesce, different values produce conflict and conflict is absorbing. This makes merging associative, commutative and idempotent. Accumulate in memory even if a disk entry disappears. Keep observations distinct from the evictable compiled shader cache. Merge and publish a versioned per-profile snapshot atomically, serializing concurrent writers. Read one complete revision during config load. A new observation can affect the next successful reload or launch. It cannot change a running configuration halfway through a frame.

Record the evidence revision in diagnostics and the relevant evidence digest in both native keys. Reject unverified legacy summaries and rebuild from compatible per-shader evidence or fresh DX11 analysis. Until sufficient evidence exists, use the existing conservative path. Preserve the existing semantics for a sample bonus, a required guard source and vertex lane selection. Different evidence snapshots are different inputs. A diagnostic replay must pin the same snapshot.

### 4. Separate compiler and device recovery

Replace the terminal failure hidden behind `CacheEntry::ready` in [DxilPatch.cpp](../DirectX11/dx12/DxilPatch.cpp) and the null PSO entry in [Dx12PipelineVariant](../DirectX11/dx12/PipelineRegistry.cpp) with typed outcomes. Share failure categories and scheduling policy. Keep backend-specific construction and destruction.

The existing [DX12 draw path](../DirectX11/dx12/DrawPath.cpp) advances its shader discovery cursor before resolving matches. The pipeline cache also survives an unchanged reload. Clearing a failed compiler entry alone cannot revisit that cursor. Rebuilding the callback map alone cannot replace a failed pipeline. Recovery must start at the failed operation and invalidate only downstream decisions.

```mermaid
flowchart LR
    A[Original program] --> B[Analysis]
    B --> C[Compiled patch and match IDs]
    C --> D[Current callback and filter plan]
    D --> E[Device pipeline]
    E --> F[Draw with live bindings]
    B -->|Transient failure| G[Due work at frame boundary]
    C -->|Transient failure| G
    G -->|Resume failed operation| B
    G -->|Reuse valid analysis| C
    E -->|Transient failure| H[Retry deadline for this variant]
    H -->|Next eligible request| E
```

| Outcome | Required behavior |
| --- | --- |
| Ready, command-only match or proven no match | Reuse for the exact semantic inputs. No retries. |
| Unsupported shader or incompatible layout | Cache the reason for the exact failing inputs. A pipeline rejection must not invalidate the shader for other layouts. |
| Invalid cache payload | Bypass the suspect entry and rebuild once. Discard only the rejected file revision. Retry a rejected driver blob without that blob first. |
| Transient resource or compiler failure | Keep the validated upstream artifacts. Schedule a bounded retry for the failed operation. |
| Missing tool or dependency | Report the missing dependency and re-probe on explicit reload or dependency change. Avoid a permanent negative capability flag. |
| Unknown driver failure | Allow one clean retry with diagnostics. If repeated, suspend that key until explicit reload, changed inputs or device recreation. |
| Device removed or lost | Stop creation on that device and retire its work through the backend's device lifecycle. |

Propagate the native result and operation to the classifier. Treat a confirmed invalid descriptor as structural only after eliminating a bad cached driver blob. A transient PSO failure must not enter `DxilRetryCachedShader` or delete a valid DXIL file. Preserve the existing validation and unsupported-resource checks. Keep mandatory layout expansion, a compatible original signature, an invalid layout and exhausted layout capacity distinct. Preserve equivalent-layout reuse. Report capacity pressure separately before changing limits.

Use a single in-flight owner per exact key. Claim under the existing lock, build outside it, then publish and wake waiters on every path. Use a monotonic 64-bit device frame number. After successive transient failures delay by 1, 2, 4, 8, 16, 32, then 60 presented frames, capped at 60. Success resets the sequence. Unchanged automatic reloads cannot bypass the deadline. Reconsider suspended failures on explicit reload.

Keep the existing ready-result fast path. Index only outstanding retries in a per-device min-heap ordered by due frame and insertion sequence. Store one queue handle per failing key. Cancellation and rescheduling cost O(log R) for R queued retries. Checking an empty queue or the nearest deadline costs O(1). Admit one due retry per presented frame initially, separate from first-use requests. Skip retired work and defer inactive PSO variants until demand returns. Measure backlog before increasing the limit. The [scheduler test](../tools/harness/shader-scope/recovery.cpp) checks the delay sequence and admission order.

For a PSO, allow the next eligible demand or preparation request to claim the retry. Preserve the current validated fallback for draws while unavailable. For compiler failures, drive retries independently of draw admission and relink on success. Do not retry on each mesh, hold registry locks during driver calls or release a native object still referenced by recorded GPU work.

On Vulkan, [module_layout](../DirectX11/vk/VkDrawPath.cpp) already retains the module code. Preserve stage and entry point, the generation checks, pipeline recipe ownership and deferred retirement. Carry the native failure cause through shader-module and pipeline creation. Replace terminal failed jobs and completed null variants with the same recovery decisions. Keep independent descriptor-set and module lifetimes. The baseline PSO experiment exercised D3D12. The verification below also covers Vulkan.

## Verification

The x64 Release build and the automated checks used isolated inputs. Fault injection used private builds. The production DLL has no test switches. Scene capture and live game timing are outside this verification.

| Check | Result |
| --- | --- |
| [Material fixtures](../tools/harness/shader-scope/check_material.py) | The original late-provider case failed before the retention change. The repaired descriptor and stream cases with hunting 0 and 2, including an unchanged GS, reproduced the enabled reference. Releasing and recreating the pipelines also preserved that image. |
| Registration and pressure | A separate run varied early or late registration, hunting 0 or 2 and zero, one or both fixture sections enabled before reload. All 12 final images matched the startup control. With 70 and 137 pipelines and a prewarm limit of one, the queue filled during recreation and the images still matched. |
| Retention and access analysis | The 137-pipeline fixture reported a 618,876-byte source peak, zero hunting pins and 137 access analyses with translation requested. With no providers the source peak was the same and there were zero access analyses. These are harness counters, not estimates of game memory or frame time. |
| Evidence | The warm guard replay failed in the baseline. Both orders, a duplicate and concurrent writers reconstructed the cold snapshot after removing it. The material tests also exercise missing observations, changed prior edits and incompatible vertex lanes. |
| D3D12 faults | One-shot analysis, compilation, root signature and PSO failures recovered the reference without reload. The tint callback linked once in the single-failure runs. Preparation and draw paths, normal and stream creation, warm and cold shader caches, unchanged reload and an unrelated healthy pipeline were exercised. Persistent PSO failure produced the original image and ten attempts in 300 frames. Repeated unknown errors stopped after two attempts. |
| D3D12 reload and preparation | Eight reloads while a second thread registered descriptor or stream PSOs matched the enabled and disabled reference images. Injecting `E_INVALIDARG` during preparation with a warm DXIL cache preserved the patched image on subsequent draws. |
| [D3D12 output targets](../tools/harness/dx12/check_outputs.py) | A custom PS using the game VS rendered to a separate texture with room for a descriptor table. With a full root signature the dependent draw matched the skipped control. |
| Vulkan faults | Shader job submission, compilation, validation, module and pipeline creation recovered after a one-shot failure. Tests included warm validation, delayed work across reload, teardown, multiple entry points and repeated unknown driver errors. The successful and original controls had distinct picture checksums. |
| [Cache](../tools/harness/dx12/check_dxil_cache.py) and [Vulkan tests](../TestShaders/vulkan/README.md) | The D3D12 suite includes incompatible linkage and equivalent layouts. The SPIR-V test holds a file open without delete sharing, rejects that revision and accepts a replacement at the same path. The baseline incorrectly rejected the replacement. |
| Dependency recovery | With the local DXC or SPIRV-Tools DLL absent, the fixture drew the original. Restoring the dependency before an explicit configuration reload recovered the enabled control without restarting the process. |
| Diagnostics | Isolated [ETW](../tools/harness/etw/README.md#xxmi-event-fields) captures on D3D12 and Vulkan correlated ordered matches, command links and PSO attempts with the original and recovered draw identities. |

The full material matrix covered D3D11, D3D12 with DXBC and DXIL, and Vulkan. After the final changes to tool error handling, access-stage selection and file rejection, the follow-up run included the D3D11 and DXBC suites, 17 targeted cases each for DXIL and Vulkan, the DXIL and SPIR-V cache checks, multi-entry Vulkan rendering, shader fingerprints, hunting, draw callbacks and resource lifetime checks.

The definitive check for a reported WWMI incident still requires the same scene, source program, configuration, evidence revision and draw before and after the symptom. Compare the rule, filter, native result, resource bindings and recorded pipeline, then compare the rendered images. None of the synthetic faults establishes which failure occurred for a player.
