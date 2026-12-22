# Texture fingerprint evaluation

[The v1 contract and authoring guide](../../../docs/ini-language-extensions/filters/fingerprints.md) describe the runtime. This offline comparison reads DDS files without modifying them. It is independent of the synthetic regression tests.

## Reproduction

Use the Windows x64 development environment from the other harnesses, Python 3.12 or later and NumPy 2. From this directory run the following commands with two corpus roots in a fixed order.

```powershell
.\build.bat
python -B compare.py 'D:\corpora\WWMI' 'D:\corpora\EFMI'
python -B compare.py --hardware 'D:\corpora\WWMI' 'D:\corpora\EFMI'
```

The default device is D3D11 WARP. The worker compiles the repository dHash and v1 shaders, executes both on each mip and returns their outputs and independent sample grids. NumPy reduces the grids for the alternatives. Results depend on the files, device and filtering precision. The inputs in the tables were installed replacement textures including disabled mod folders. No original game captures were available.

- Count DDS headers separately from the comparison. Of 14,604 WWMI and 3,722 EFMI files, 13,541 and 3,155 respectively declared at most one level.
- For comparison, take square power-of-two BC5 UNORM, BC7 UNORM and BC7 sRGB 2D files with tightly packed mips covering 256 through 16. The 16 level is only for the collision study. Deduplicate by all compressed bytes of level 256 within each root and view format, keeping the first path in sorted traversal order. Compare 256 against every 128 or 64 candidate in the group. A tie means the true target shares first place.
- For the eight-slot trials, seed NumPy's default generator with `1337 + group_size`. Sort independent random keys for 64 permutations per reference, excluding itself. Compare the first eight distractors for absence and the first seven plus the target for presence. Use the same trials for all methods. A legacy tie involving another slot counts as a wrong replacement.
- Train separate format caps on the 128 trials in one root. Pick the distance immediately below the first value exceeding the 1% false acceptance budget after the strict two-to-one gap test. Evaluate on the other root, also at 64 without retraining. Both roots have BC7. BC5 has no training counterpart. The v1 runtime defaults use the same 0 or 64 rule everywhere, independent of this fit. The legacy default uses distance 16 without a gap test.

## Identification

Each WARP entry below lists sole first place, tied first place and a closer distractor. The v1 median is the distance to the same texture at each size.

| Root and format | Count | dHash 128 | v1 128 | dHash 64 | v1 64 | v1 median 128 / 64 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| WWMI BC7 | 307 | 233/55/19 | 288/12/7 | 195/49/63 | 284/14/9 | 34 / 69 |
| WWMI BC7 sRGB | 335 | 235/56/44 | 315/10/10 | 218/50/67 | 312/2/21 | 69 / 153 |
| EFMI BC5 | 21 | 18/2/1 | 20/0/1 | 14/1/6 | 20/1/0 | 56 / 78 |
| EFMI BC7 | 143 | 98/28/17 | 125/6/12 | 78/36/29 | 116/9/18 | 44 / 98 |
| EFMI BC7 sRGB | 242 | 93/80/69 | 193/17/32 | 88/50/104 | 180/10/52 | 37 / 85 |
| Total | 1048 | 677/221/150 | 941/45/62 | 593/186/269 | 912/36/100 | |

The 63 references with a per-channel range at most two produced 28 and 49 sole winners at 128 for dHash and v1, respectively. In the most crowded tenth of v1 references per group (including ties), 41 of 117 had a sole win at 128. These cases need additional material context. Reading the same BC7 bytes as linear and sRGB changed 562 of 1,027 WARP dHashes. Five groups of distinct 256 levels shared identical compressed 16 levels. A small mip alone cannot establish identity.

On a GeForce RTX 4070 SUPER, dHash produced 682/219/147 and 589/189/270. V1 produced 935/50/63 and 909/39/100. The v1 bytes agreed with the independent NumPy reduction of each device's own samples. This does not promise bit equality between devices.

## Alternatives

The last two columns use WWMI-trained caps and the same gap rule for every method on EFMI BC7 at 128. These differ from the shipped defaults. Samples are logical filter taps. Sizes exclude cache metadata. DCT64 thresholds low-frequency coefficients at the median after removing DC. MAD is per-channel mean absolute deviation. The spatial grids preserve both average color and local variation.

| Method | Samples | Bytes | Sole 128 % | Sole 64 % | Correct % | Absent accepted % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| DCT64 | 256 | 8 | 74.05 | 68.03 | 44.04 | 3.24 |
| Channel mean and MAD | 256 | 8 | 77.00 | 69.37 | 67.46 | 8.61 |
| 2 by 2 | 64 | 16 | 81.97 | 76.53 | 62.54 | 5.36 |
| 2 by 2 | 256 | 16 | 83.68 | 80.06 | 74.58 | 7.68 |
| 4 by 4 | 64 | 64 | 85.97 | 83.30 | 63.65 | 8.04 |
| 4 by 4 v1 | 256 | 64 | 89.79 | 87.02 | 71.14 | 7.57 |
| 4 by 4 | 1024 | 64 | 90.84 | 88.26 | 77.92 | 6.60 |
| 8 by 8 | 256 | 256 | 92.46 | 90.36 | 61.64 | 6.55 |
| 8 by 8 | 1024 | 256 | 94.08 | 91.41 | 71.03 | 6.54 |

V1 uses 16 four-channel averages with a simple absolute difference reduction. A denser grid costs four times the samples for about one additional percentage point at the same storage size. The larger descriptor quadruples readback and comparison bytes. DCT and contrast summaries lose absolute or spatial channel information. No extra index is needed for at most 128 candidate slots. The existing data hashes do not certify complete, identical, view-specific mip bytes across APIs. An exact shortcut would need independently verified dimensions, slice, block layout, row padding, format, channel mapping and content generation, along with collision handling. The implementation reuses tracked mip coverage and skips repeated GPU work on cache hits.

## Replacement decisions

Percentages refer to separate target-present and target-absent trials. Each row uses 24,640 trials per condition on EFMI or 41,088 on WWMI. A rejected positive preserves the original. The two reference guards use the nearest distance to 16 or all remaining same-format 256 references outside the eight distractors. They additionally require twice the winning distance to be strictly below that distance. These guards are offline experiments.

| Evaluation | Size | Policy | Correct % | Wrong % | Rejected % | Absent accepted % |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| EFMI | 128 | dHash default | 77.760 | 4.367 | 17.873 | 19.545 |
| EFMI | 128 | v1 default | 65.775 | 0 | 34.225 | 4.306 |
| EFMI | 128 | v1 caps 59 / 94 | 71.136 | 0 | 28.864 | 7.565 |
| EFMI | 128 | same caps and 16 references | 62.991 | 0 | 37.009 | 2.569 |
| EFMI | 128 | same caps and all held out | 45.710 | 0 | 54.290 | 0.312 |
| EFMI | 64 | dHash default | 69.598 | 4.176 | 26.226 | 15.187 |
| EFMI | 64 | v1 default | 35.800 | 0.012 | 64.188 | 1.818 |
| WWMI | 128 | dHash default | 94.772 | 1.081 | 4.147 | 24.039 |
| WWMI | 128 | v1 default | 61.488 | 0.007 | 38.505 | 0.570 |
| WWMI | 128 | v1 caps 41 / 29 | 37.746 | 0.007 | 62.247 | 0.353 |
| WWMI | 64 | dHash default | 89.571 | 2.093 | 8.336 | 22.883 |
| WWMI | 64 | v1 default | 29.984 | 0.015 | 70.001 | 0.477 |

## Runtime measurements

Release x64, GeForce RTX 4070 SUPER. A temporary D3D11 sampler workload cycled through 12 sets of 64 distinct 64 by 64 single-mip RGBA8 textures. One pixel shader declared all 64 slots. Each mode ran in three fresh processes with 12 cold, 120 warm and 60 full-update frames per process. Legacy refresh was enabled. One exact-only filter per active metric compared every slot without selecting a replacement. The baseline was the unmodified library at `4c1a97e7`. The measured development build used temporary counters and timestamp queries. The final build omits instrumentation.

Values are mean / p95 microseconds. Present time includes the harness and driver. Cold excludes the first frame of each process. CPU matching includes the synchronous readback. GPU intervals cover one batch from before state setup through the output copy and may include queue gaps. Only ready, non-disjoint timestamps were counted (210, 214 and 409 batches respectively). Process private memory and local video memory are median samples at frame 100 in MiB and include the harness and driver.

| Mode | Cold Present | Warm Present | Update Present | Warm CPU matching | GPU per batch | Private / local MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| No filter | 327 / 437 | 268 / 333 | 338 / 439 | — | — | 159.80 / 19.97 |
| Baseline dHash | 1904 / 2852 | 310 / 429 | 1889 / 2316 | — | — | 160.21 / 20.03 |
| Batched dHash | 634 / 776 | 295 / 362 | 661 / 833 | 7.59 / 13.40 | 117 / 120 | 159.12 / 20.04 |
| v1 | 569 / 705 | 283 / 363 | 653 / 808 | 9.13 / 12.31 | 113 / 115 | 159.09 / 19.98 |
| Both | 862 / 1155 | 322 / 470 | 840 / 1026 | 18.30 / 32.22 | 114 / 120 | 160.19 / 20.04 |

Each metric had 64 requests per frame, 64 dispatches and one blocking Map on a cold or rewritten set, and 100% hits with zero dispatches and Maps on warm sets. D3D11 can consume the result on the first draw. There is no explicit queue submission in that path. The two reusable buffers have 8 KiB of logical capacity each. At 64 slots the implementation creates 64 output views on demand, one sampler and one shader per metric. Reusing the original base-level SRV removes 64 temporary view creations per full miss batch in this workload. These are code-path counts, not driver allocation measurements. Memory sampling noise exceeds the size of individual descriptors.

In ten short runs per backend using both distance expressions, the first nonnegative result arrived one frame after the first request for both algorithms on D3D12 and Vulkan. Vulkan used immediate presentation in the isolated test executable. Two Vulkan desktop reloads took 17 ms each from queued acknowledgement to completion event, including IPC. These are synthetic workload observations. Game frame times, driver-internal submissions and heap allocation counts were not measured.
