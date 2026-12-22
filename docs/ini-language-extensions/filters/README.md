# Filters

The **XXMI DLL** provides the `Filter` section for defining reusable criteria that identify existing resources.

A filter selects textures from the current pixel shader's resource slots. Use a [v1 RGBA fingerprint](fingerprints.md) to compare absolute channel values and spatial layout, or a [dHash](texture-filtering-advanced.md) for existing difference-hash references. A [Resource section](../resources/README.md) supplies the replacement.

## Topics

- [RGBA fingerprints](fingerprints.md) — capture, matching rules and the v1 binary format.
- [Declaration](filter-declaration.md) — how to define a Filter and specify its matching criteria.
- [Metadata](filter-metadata.md) — metadata exposed by Filter sections.
- [Operations](filter-operations.md) — operations for applying and working with Filter matches.
- [Texture Filtering](texture-filtering.md) — practical guide to replacing textures using Filters.
- [Texture Filtering — Advanced](texture-filtering-advanced.md) — dHash similarity, Hamming distance, and confidence tuning.
