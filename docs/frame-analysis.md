# Hunting and frame analysis on D3D12 and Vulkan

Use the existing `[Hunting]` bindings. Enable hunting before starting the game so resources created at startup can participate in capture. On Vulkan this also lets the wrapper request transfer source usage on eligible buffers and images.

```ini
[Hunting]
hunting = 1
analyse_frame = VK_F8
analyse_options = dump_ib dump_vb dump_cb dump_tex buf txt dds
marking_mode = pink
marking_actions = asm mono_snapshot
```

Add `dump_rt` for color targets and writable shader resources, or `dump_depth` for depth. These options can produce a large amount of data per draw. Use `hold` for successive frames while the key is down. For a particular override, `analyse_options = dump_ib buf` selects binary indices for the next call. `dump = buf vb0` requests the currently bound vertex buffer separately. Both commands require an active analysis.

The capture directory contains `log.txt` and the requested files. The numeric prefix follows command recording order. Multiple queues can execute commands in a different order. A recorded indirect call describes the command that the CPU submitted. GPU-generated arguments and the individual draws they produce are not expanded. Mod draws are logged separately with the calling pipeline's shader hashes. Resource files describe bindings that the backend can resolve on the game command list.

## Reading the results

* Index and vertex buffer names use the hashes available to hunting. Enable `track_region_hashes` under `[Rendering]` for meshes that share an allocation. A missing hash means the wrapper could not identify the data at that binding.
* Binary files contain the readable bound range. Indexed vertex text uses the largest referenced index to limit the number of vertices. Input elements are available when the pipeline layout was retained.
* The capture session reserves up to 512 MiB for readback pages and CPU snapshots per frame. GPU resources can outlive a frame until the corresponding command lists are reset or released. Reduce the selected bindings if the log reports that the budget was exceeded.
* D3D12 records copies on the game list when the resource state is known and the list permits copying. The log lists sampled textures copied at presentation separately. Those files can contain later writes to the texture. Output attachments require a valid state at the draw.
* Vulkan graphics copies require an inline render pass that can preserve and reload its attachments. Active queries, transient attachments, multiple subpasses, dynamic rendering and unsupported layouts can prevent a copy. Compute transfers run after dispatch. A transfer requires a readable resource and a known binding. The capture skips mutable descriptors and descriptor arrays when the element cannot be established safely.
* Image capture covers a single 2D subresource. Multisample resolve, complete mip chains, arrays, stencil data and arbitrary bindless indexing are outside this path. A depth file contains the depth plane.
* `mono_snapshot` saves the presented image as JPEG before the wrapper overlay when the back buffer is readable. Pink highlighting requires a compatible pixel shader variant. A pipeline whose creation data was retired can still be visited without rebuilding it.

## Verification

Build the x64 Release DLL, then build both GPU harnesses and run the following checks from the repository root.

```powershell
.\tools\harness\dx12\build.bat
.\tools\harness\vk\build.bat
python tools/harness/shader-scope/check_mark.py
python tools/harness/shader-scope/check_hunting.py
```
