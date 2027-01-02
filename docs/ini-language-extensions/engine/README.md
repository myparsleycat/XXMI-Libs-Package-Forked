# XXMI Mod Engine

Use the same INI for D3D11, D3D12 and Vulkan. The engine compiles declarations at
configuration load and runs them in the calling draw. Existing 3DMigoto and
XXMI syntax is called **Legacy** here. Existing files keep their behavior.
A mod can adopt individual features alongside Legacy commands, resources and
shader overrides. Each example assumes the referenced resources and command
lists exist in the same namespace unless otherwise specified.

## API and capabilities

```ini
[CommandListLighting]
if available(game_depth_copy)
    run = CommandListCopyDepth
else if api == vulkan
    run = CommandListLightingWithoutDepth
else
    run = CommandListUseMask
endif
```

Compare `api` with `d3d11`, `d3d12` or `vulkan`. Legacy `DX12` remains true
for both D3D12 and Vulkan. Use `supports(name)` for backend support, including
in key conditions. Use `available(name)` inside a command list to check
the current context. An unknown name is a configuration error.

| Feature | D3D11 | D3D12 | Vulkan | What availability checks |
| --- | --- | --- | --- | --- |
| `game_color` | Yes | Yes | Limited | Color view at o0 |
| `game_depth` | Yes | Yes | Limited | Depth view at od |
| `game_color_copy` | Yes | Limited | No | Source at o0 |
| `game_depth_copy` | Yes | Limited | No | Source at od |
| `target_switch` | Yes | Limited | No | Can change graphics targets |
| `sampler_slots` | Yes | No | No | Full Legacy sampler replacement |

Vulkan exposes attachment metadata for supported single-subpass framebuffers.
The D3D12 copy checks require a tracked, live 2D source with one mip and
one slice, known plane states and a graphics list outside a render pass or
bundle. The query leaves the command list usable on failure. A successful
query cannot guarantee destination compatibility, queue ordering or resource
allocation. See [game render targets](../../unified-shader.md#game-render-targets).

## Resource properties

```ini
[CommandListFindLighting]
if ps-t1->format_class == depth && o3->is_srgb && o3->channels == 4
    run = CommandListCameraLighting
endif
```

Use these properties on a resource or a single slot, including indexed slots.
The query reads the binding at the time the command runs. No pixels are read
back. The Legacy `->format` keeps its numeric DXGI semantics.

| Property | Result |
| --- | --- |
| `->bound` | 1 when a resource resolves, including an untyped buffer |
| `->view_format` | DXGI format of a shader, output or UAV slot view, 0 without a typed slot view |
| `->resource_format` | Format of the backing texture, including typeless formats |
| `->format_class` | `depth`, `stencil`, `color`, `compressed`, `typeless` or 0 for unknown |
| `->is_depth`, `->is_srgb`, `->is_compressed` | Boolean checks on the effective format |
| `->component_type` | `component_float`, `component_unorm`, `component_snorm`, `component_uint`, `component_sint` or `component_typeless`. Negative for unknown or unbound |
| `->channels` | Number of logical channels for common texture formats, 0 for unsupported formats |
| `->samples` | Texture sample count, 0 for a buffer or empty slot |

Classification prefers the typed view, then the slot format, then the backing
texture. Both `R24_UNORM_X8_TYPELESS` and `R32_FLOAT_X8X24_TYPELESS` are depth
views. A stencil-only view remains stencil. `R32_FLOAT` and `R16_UNORM` require
a depth-stencil bind flag to count as depth. A block-compressed sRGB texture
can satisfy both `is_compressed` and `is_srgb`. An empty slot reports zero for
all properties in the table except `component_type`.
