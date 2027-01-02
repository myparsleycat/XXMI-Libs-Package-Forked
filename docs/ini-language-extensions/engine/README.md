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
