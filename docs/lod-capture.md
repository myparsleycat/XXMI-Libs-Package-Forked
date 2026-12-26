# LOD capture on D3D12 and Vulkan

For automatic discovery and replacement, see [LOD mapping](lod-mapping.md).

Use this diagnostic to investigate a mod that stops replacing a mesh as the
camera moves away. It records the game's direct indexed draws before mod
filtering and the outcome of mod processing. It leaves matching rules and
rendering commands unchanged.

## Record a transition

Add the following binding to the existing `[Hunting]` section of `d3dx.ini`
and load the configuration. The binding is optional and independent of the
hunting switch.

```ini
lod_capture = CTRL ALT L
```

Keep the same character, outfit, scene, graphics settings and mod toggles.
Start with one visible instance. Record the game, importer, API, mod version,
visible result and any occlusion for each sample. Use a separate run for
each control such as a toggle change or a second character.

1. Press the binding while the replacement is visible at close range.
2. Press it again just before moving across the suspected boundary.
3. Hold the camera at the distance where the issue occurs and capture again.
4. Return to the first position and capture the result.

Each press requests eight presented frames. Counting starts at the first
presentation after a recorded batch is submitted. If no batch is submitted
within 120 presentations, the capture ends with an empty trace and a warning.
Wait for the JSONL file to finish before pressing again. Requests during
recording or saving are ignored. Look for `lod-<pid>-<ticks>-<capture>.jsonl`
in the 3DMigoto directory. The final
line contains the capture number, configuration identifier and event counts.
Reloading cancels an active recording and starts a new configuration.

For an unattended startup sample set `lod_capture_frames` in the same section
to a value from 1 to 120. This also runs on reload. Zero disables startup
capture. Remove the binding and reset the value to zero to disable both.

## Compare the files

Run from the repository root with the four paths in capture order.

```powershell
python tools/harness/lod/compare.py near.jsonl transition.jsonl far.jsonl return.jsonl
```

The comparison groups known index data hashes by index width, range, base
vertex and instance arguments. Within each range it separates index buffer
bindings and vertex streams by buffer serial, byte offset, slot and stride.
It tracks replacement and original draws per vertex/pixel shader pair
within each binding. A stable pair must occur in at least two distinct
frames. The transition includes frame numbers so that both ranges
can be checked for overlap. The tool rejects a missing footer, lost rows,
mixed sessions or configurations, and reordered captures.

| Observation | What to check |
| --- | --- |
| `replacement_range_absent` | A range with replacement draws at both close positions disappears in the far sample. Check visibility and culling. |
| `replacement_binding_absent` | The range still appears with other buffer bindings. Check for another object, a new allocation or rotating vertex buffers. |
| `replacement_pass_absent` | The replacement shader pairs disappear while previously seen passes remain. Check pass culling and shadows. |
| `far_only_original` | A separate range appears in the far sample with original draws. Check for other objects entering the view. |
| `far_only_replacement` | A separate range appears at distance with a recurring replacement. Check existing LOD overrides and which passes they cover. |
| `different_shaders` | A new original shader pair appears on the same bindings at distance while the recurring close replacement pairs are absent. Compare passes and shader conditions. |
| `skin_input_unobserved` | A D3D12 skin output correlated with the close draws could not be correlated at distance. Check dispatch order and buffers. |
| `replacement_unobserved` | A previously replaced shader pair now draws the original range. Other passes can still be replaced. Check toggles, conditions and resource availability. |

A close range can disappear even when a mod correctly replaces the far mesh.
Two ranges changing together cannot establish that they belong to the same
character or that their bone indices agree. No mapping is generated. Inspect
multiple visible instances, shadow passes and known author mappings separately.
A missing report entry can also mean insufficient evidence.

## Trace limits

- Only commands recorded and submitted during the window can contribute.
  Indirect draws, D3D11 and pre-recorded lists are outside this capture.
  The trace describes CPU submission, without GPU completion or visibility data.
- Rows are grouped by recording. `order` and `queue` identify the first observed
  submission of each batch. A reused recording increments `submissions`.
  Comparison excludes replayed rows. An unresolved draw of the same shape
  prevents an absence claim in the near, far or return sample.
- `processed` indicates completion of the mod draw path. `skipped` indicates
  suppression of the original draw. A replacement requires both `skipped`
  and `mod_draw`. Texture-only overrides and additional draws can change the
  image without satisfying this condition.
- `index_hash` covers the exact index range. Zero means unavailable. When a
  tracked upload starts at the binding and covers a larger range, the recorder
  can supply `index_upload` with its hash and byte length. The comparison then
  uses the upload together with the draw range. Changes elsewhere in the same
  upload can change that hash. The tool withholds absence claims if the same draw
  arguments mix exact and whole-upload evidence across the stable samples.
  These hashes can differ from INI hashes. Buffer serials are process-local.
- D3D12 skin correlations require an earlier recognized dispatch in the same
  recording with the same output serial and byte offset as a vertex stream.
- No GPU readback is requested. Vulkan hashes at most 1 MiB per mapped range
  and 8 MiB per frame. The recorder holds up to 65,536 events including child
  references and discarded recordings. Overflow ends recording at the next
  frame boundary. If the footer reports dropped events, repeat in a simpler
  scene. Capture adds CPU work and should be disabled
  during performance measurements.
