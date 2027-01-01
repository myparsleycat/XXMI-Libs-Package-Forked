# ZZMI on D3D12

This profile can run a sequence of game draws and dispatches recorded by
XXMI Desktop Frame Analysis. The D3D12 harness submits real D3D12 commands
through the DLL under test. Use original D3D12 pipeline state and shader
bytecode for shader matching, or generate shaders from a lighter capture.
Both modes accept original mesh inputs.
Use it to investigate matching, command execution, resource tracking and
CPU recording cost.

## Run a scene offline

Build the [DLL and D3D12 harness](../../../README.md#use). Run these commands
from the repository root in Git Bash. Convert a saved capture once, then
run the scene without the game, MCP or the original capture folder.

```bash
capture='/path/to/FrameAnalysis-...'
bash tools/harness/profile.sh zzmi/dx12 build-scene field "$capture" --frames 3
bash tools/harness/profile.sh zzmi/dx12 replay field
```

`build-scene` reads `log.txt` and `passes.jsonl` from the same D3D12
capture. Choose a name with letters, digits, hyphens or underscores. The
converter creates `scenes/field.json` and refuses to overwrite it.
`replay` loops over the scene in order. By default it runs 120 frames,
including 12 warmup frames, with hunting and the Desktop channel off.

To exercise the installed mods, set `XXMI_ROOT` to the folder containing
`ZZMI` and pass `--installed`. To test a DLL change, supply a working
reference DLL that supports Desktop Frame Analysis and command metadata.

```bash
bash tools/harness/profile.sh zzmi/dx12 replay field --installed --frames 300 --warmup 30
bash tools/harness/profile.sh zzmi/dx12 check-scene field --installed --reference /path/to/reference/d3d11.dll
```

`check-scene` runs the reference and current DLLs separately on the same
scene. It records a complete cycle after warmup in each process and fails
on differences in the replay checks below, including skips, fallbacks,
command outcomes and replacement draws. A run with no matching mods can
still pass. Check the reported mod call counts for the workload you intend
to exercise.

If a whole cycle exceeds the Desktop command trace limit, `check-scene`
checks the game inputs across the entire cycle, then repeats each DLL
run for each frame's command trace. Each retry executes the same warmup
and all preceding scene frames before starting analysis. The check fails
if a single frame exceeds the limit. Time-dependent variables and external
input can vary between runs.

These commands and `check-capture` each use a temporary run folder.
The default configuration loads no installed mods. With `--installed`,
the CPU harness setup copies the importer settings and links its Core,
Mods and ShaderFixes directories. It disables shader caching in the
run configuration and removes the links before cleanup. These commands
need no persistent profile setup. `XXMI_DX12_HARNESS` can name a different
executable and `XXMI_HARNESS_RELEASE` a directory containing the current
DLL and the shared dependencies.

## Replay original shaders and pipeline state

Check that the connected ZZMI D3D12 session advertises `pipelines` in
`xxmi_get_analysis`. Reserve hunting and capture one normal frame with
`xxmi_start_analysis`, requesting `metadata=["pipelines","commands"]`.
Leave shader and draw filters unset for a full frame. Wait for the terminal
state and restore hunting. Keep `pipelines.json` and `pipelines.bin` with
the log and pass file. An incomplete selected frame fails conversion.

```bash
capture='/path/to/FrameAnalysis-...'
bash tools/harness/profile.sh zzmi/dx12 build-scene original "$capture" --pipelines
bash tools/harness/profile.sh zzmi/dx12 replay original --installed --frames 12 --warmup 4
bash tools/harness/profile.sh zzmi/dx12 check-capture "$capture" --pipelines --installed --strict-mods --debug
```

The version 2 scene stores the original shader containers and serialized
root signatures in `original.json.pso`. It also records the fixed-function
state, input layouts, topology, index formats, stream strides and available
root constants. The harness verifies the binary ranges and FNV IDs, then
creates the root signatures and PSOs through the D3D12 device under test.
The DLL sees the game shaders before it evaluates replacements. A failed
PSO creation or missing binary stops the run. Use locally captured files
from a trusted installation since these shaders execute on the GPU.

The pipeline records include their shader declarations. No separate
`--shader-info` file is needed. Add `--buffer-capture DIR` to `build-scene`
to keep matching stable mesh inputs in `original.json.buf`. For constant
buffers, request `cb`, binary `buf` output and `bindings` metadata in the
**same** capture as the pipelines. The converter saves the observed,
fully declared buffers by call and register. Identical payloads share one
allocation. The capture resource limit still applies. Check the terminal
detail and `captured_cbvs` count before interpreting a partial capture.
Unobserved constant buffers read zero. Never substitute constant data
from a different frame based only on a matching shader hash.

Keep the scene JSON and its sidecars together under the ignored `scenes/`
folder. These local files contain game data. Existing version 1 scenes
continue to use generated shaders. Both modes rerun the installed INIs.
Neither mode feeds recorded mod decisions into the DLL.

## Check a capture

```bash
bash tools/harness/profile.sh zzmi/dx12 check-capture "$capture" --debug
bash tools/harness/profile.sh zzmi/dx12 check-capture "$capture" --frame 2 --frames 3
```

The first command replays the first recorded frame with the D3D12 debug
layer. The second replays frames 2 through 4 in order. `--frame` follows
the frame numbers in the log. A single frame with no frame prefix has
number 0. `--frames` defaults to 1 and accepts up to 60 consecutive frames.
A truncated pass log can still supply a complete prefix. The converter
reports the first missing frame and draw if the selection is incomplete.

For a new capture through XXMI MCP, check the connected game, hunting
state and analysis readiness first. A log-only capture is sufficient.
Request `commands` metadata to compare mod executions. The converter also
reads stride and index format from `bindings.jsonl` when present. No buffer
or texture dumps are required. Wait for the capture to finish and restore
the initial hunting state. The Desktop pass summary and draw search can
help select a range. The harness reads the saved files offline.

The two checks enable hunting, shader records and the Desktop channel
in the harness process. They disable deferred upload hashing and wait
for shader regex evaluation. `check-capture` compares the harness output
with the original game log. Add `--installed --strict-mods` to check the
mod outcomes too.

### Test mods that select buffers by content

For a mod with a `bf1` selector, a matching resource hash alone can leave
the original draw in place. Capture the index and vertex buffers with
`bindings` metadata and binary `buf` output. For compute skinning, include
the source and weight buffers in a separate capture of the skin dispatch.
One dump per stable buffer is enough. The dumps can come from other
frames where those buffers are visible.

```bash
buffers=(--buffer-capture "$mesh_capture" --buffer-capture "$skin_capture")
bash tools/harness/profile.sh zzmi/dx12 replay field --installed "${buffers[@]}"
bash tools/harness/profile.sh zzmi/dx12 check-capture "$capture" --installed --strict-mods \
    --shader-info shaders.jsonl "${buffers[@]}"
```

Repeat `--buffer-capture DIR` for each dump folder on `build-scene`,
`replay`, `check-capture` or `check-scene`. The converter matches full, stable,
nonzero-hash buffers by slot and recorded hash. It uses the virtual
position and blend hashes for skin inputs. The harness checks the bytes
against the expected resource hash before uploading them. Conflicting
captures or a set with no matching buffers fail the run. Unmatched
resources retain their synthetic contents. Generated vertex declarations
cover position, floating-point texture coordinates and the COLOR0 fallback
used by some depth passes.

The harness uploads captured data first because the DLL limits the mesh
data it retains per frame. Prefer small, shader-filtered dumps. A large
set can still exceed the snapshot budget. Keep the original dump folders
local. A saved scene includes the buffers supplied at build time.
Additional inputs passed at replay time apply to that run only.

### Include shader declarations

The converter reads `shader-*.sfc` files in the capture directory when
available. For captures without them, use `xxmi_inspect_shader` on each
distinct stage and hash from the game log with `include=["resources"]`.
Save the result objects as JSON Lines, one per shader, retaining `stage`,
`hash`, `format`, `resources_known` and `resources`. Pass the file with
`--shader-info` to `build-scene`, `check-capture` or `compare`. Check
`shader_layouts` against `shaders` in the converter output for coverage.
The saved scene includes these declarations and needs no metadata file
at playback time.

```bash
bash tools/harness/profile.sh zzmi/dx12 build-scene town "$capture" --frames 3 --shader-info shaders.jsonl
bash tools/harness/profile.sh zzmi/dx12 check-capture "$capture" --frames 3 --shader-info shaders.jsonl
```

## Benchmark with persistent run folders

Follow [the profile setup instructions](../../../README.md#game-and-api-profiles)
to prepare the installed configuration and reference DLL.

```bash
bash tools/harness/profile.sh zzmi/dx12 setup
XH_REPLAY=field bash tools/harness/profile.sh zzmi/dx12 run cur frames=120 warmup=30
XH_REPLAY=field bash tools/harness/profile.sh zzmi/dx12 bench
XH_REPLAY=field XH_IMAGE_LIMIT=256 bash tools/harness/profile.sh zzmi/dx12 bench
```

`run` accepts `cur` or `ref`. Each process repeats the selected frames in
order. `bench` uses the existing lockstep comparison with no DLL, the
reference DLL and the current DLL. All three processes hold their own
resources at the same time. Set `XH_IMAGE_LIMIT` with `XH_REPLAY` to reduce
image size in every process. This can change size-based matching. Without
`XH_REPLAY`, `run` and `bench` use the installed-mod scene index.
The ordinary `check` compares pictures
of that synthetic scene. Use capture comparison to check a replay.

To collect a persistent replay log with mods, enable `hunting = 1` under
`[Hunting]` and `channel = 1` under `[Desktop]` in the **harness run
folder's** `d3dx.ini`. For immediate hash comparisons set
`dx12_defer_upload_hash = 0` under `[Rendering]`. Then run

```bash
XH_REPLAY=field bash tools/harness/profile.sh zzmi/dx12 run cur warmup=30 replay-analysis
replay='/path/to/the/run/folder/FrameAnalysis-...'
bash tools/harness/profile.sh zzmi/dx12 compare "$capture" "$replay" --frames 3 --strict-mods
```

The executable also accepts `replay=<path-to-scene.json>` directly.
With `replay-analysis`, add `capture-pipelines` for a new pair of
pipeline files. Use `compare ... --pipelines` on the two captures.
The Python checks request pipeline output automatically for version 2
scenes. Both DLLs in a version 2 `check-scene` must support that option.
`replay-analysis` records one whole cycle and prints the output directory.
`replay-analysis=N` records only the Nth frame of that cycle, starting at
1. The executable exits with status 2 if the command trace limit is reached.
Use `--replay-frame` to start comparison at a different frame in a saved
replay. Use `bash tools/harness/dx12/check.sh replay` for the self-contained
regression case after running `dx12/setup.sh`.

## Read the comparison

- The input sequence contains only game calls. A game draw skipped by a
  mod is submitted to the DLL again. The DLL decides whether to skip it,
  fall back or issue replacements. Replaying the original mod calls too
  would double the work.
- The comparison checks game calls per frame, direct arguments, shader
  stages, changes and reuse, command list boundaries and reuse, blending,
  bound slots, buffer ranges, image formats, stable resource hashes and
  skin inputs. Resource identity is compared for each recorded subresource
  across the entire selection. Raw pointers and synthetic shader hashes
  can differ between processes. Frame-boundary buffer copies reproduce
  changes in the availability of vertex, position and blend hashes.
  The check also verifies when an index or vertex buffer has no hash.
- `--pipelines` checks the state and shader hashes for every original
  call and compares the actual bytes of each referenced shader and root
  signature once. PSO IDs may differ between the two captures.
- With `--pipelines --strict-mods`, ShaderRegex command sequences must
  also match. `--strict-commands` includes the strict mod checks and
  requires every recorded command path, including conditions, slots,
  results, nesting and pre/post order. The separate `command path and
  values` metric includes assignments such as frame counters and
  process-specific resource IDs. These values are informational.
- Where shader records exist, the comparison checks bytecode format,
  constant buffer slots and sizes, sampler slots and modes, buffer slots
  and strides, and image slots and dimensions. An unobserved declared
  view receives a null descriptor. The comparison counts shader uses per draw.
- `mod call at game position` checks the operation and arguments at each
  recorded position between game calls, including consecutive mod draws.
  Both missing and extra calls count as differences. `skipped game calls`
  uses only calls skipped on at least one side. The comparison reports
  mod target slots, formats, blend state and target dimensions, mip and
  array layer separately. A capture without command metadata can still
  support these checks.
- The default comparison reports differences in skips, fallbacks and mod
  execution separately. `--strict-mods` also checks outcomes, replacement
  draw sequences and the recorded resource binding commands for each
  original game call. It compares the command text, slot, pre/post phase
  and result. It requires complete `commands.jsonl` traces on both sides.
  It does not compare every INI expression or variable.
- `native image size` reports how many image views retain their original
  dimensions. The default limit is 4096 pixels on the longest side. Pass
  `--image-limit 256` to `replay`, `check-scene` or `check-capture`, or
  `image-limit=256` to `run` to reduce memory use. Use a multiple of four from
  4 through 4096. Block compression and small hash fixtures may require
  padding. The harness caps image allocations at 2 GiB and buffer data at
  768 MiB per process. The reported sizes exclude other allocations such as
  upload buffers and mod resources. Size, first mip, mip count and native mod target layout
  differences are informational when comparing a replay to the game.
  In `check-scene` both DLLs see the same scaled inputs, so any such
  difference fails the check. Depth views retain the selected array layer.
  Rebuild older scenes to include depth layers.

## Limits of the recording

The capture describes recording order. `partial` counts game calls with
incomplete pass metadata. `log_only_images` counts texture slots rebuilt
from the log without a recorded view identity.

The harness uses a single direct queue, synthetic barriers, reconstructed
descriptor tables and a small viewport. It uses the original serialized
root signature for version 2, including static samplers. Dynamic sampler
filtering, indirect argument data, texture contents and uncaptured buffer
data remain approximations. Array sizes and volume depths can be missing.
The harness may allocate separate resources for recorded subresources.
The description hash can distinguish typed and typeless render targets.

The original pipeline path supports VS, HS, DS, GS, PS and CS. Direct
heap indexing, unbounded ranges, stream output and view instancing are
unsupported. Keep each capture within 4,096 pipelines and 50,000 game
calls. The bytecode and root signature budget shares the capture
readback limit of at most 512 MiB.

Generated shaders cannot reproduce instruction-based ShaderRegex rules.
Use original pipelines for that check. Matching traces do not establish
pixel equality, GPU scheduling or in-game frame rate.
