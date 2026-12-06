# Resources

**XXMI DLL** extends 3DMigoto resource handling with additional metadata access and support for working with buffer regions.

## Topics

* [Resource Options](resource-options.md) — color space override
* [Resource Metadata](resource-metadata.md) — resource identity and attributes such as size, stride, offset, region and spatial hashes
* [Resource Regions](resource-regions.md) — existing buffer regions and explicit regions for `copy` and `ref` operations
* [Slot Indexing](slot-indexing.md) — dynamic slot indices and slot ranges
* [Sampler States](sampler-states.md) — sampler state resources bound to `ps-s0` and the other sampler slots
* [Stream Output](stream-output.md) — binding `so0`–`so3`, the bind flags they need, and what D3D11 does not report back
* [Video Textures](video-textures.md) — a video file played into a texture resource

## Direct3D 12 skinning

Hash-based `TextureOverride` sections can identify a mesh through `dx12_skin_group` and `dx12_skin_role`. Give the related sections the same group name within the same INI namespace. Group names are case-insensitive and cannot contain a backslash. Section names can be arbitrary, including numbers.

```ini
[TextureOverride042]
hash = 12345678
dx12_skin_group = Body
dx12_skin_role = position

[TextureOverride007]
hash = 23456789
dx12_skin_group = Body
dx12_skin_role = blend
```

Use `position` for the position override and `blend` for the game's bone weights. The optional `output` role identifies the skinned output. When `output` and either `index` or `texcoord` are present, the runtime can also identify the mesh by its index buffer or texture coordinates on a subsequent draw. Use one hash for each role in a group.

Sections without these settings can use the existing shared prefixes with the `Position`, `Blend`, `VertexLimitRaise`, `IB`, and `Texcoord` suffixes.

The runtime also recognizes four consecutive numbered sections in one file when they follow this layout:

1. The skinned output hash with `override_vertex_count` and `override_byte_stride`.
2. The position override with `handling = skip`, a `vb2` resource binding, and a draw with the same vertex count.
3. The bone-weight hash with no commands.
4. The texture-coordinate hash with a `vb1` resource binding.

The first section can use any number. A complete group supplies the same skinning metadata as the explicit settings.
