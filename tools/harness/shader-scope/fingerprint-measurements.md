# Shader fingerprint selection

Run `check_features.bat` on the [reference cases](README.md#shader-fingerprint-reference-cases),
then run `python measure_features.py bin/features.exe <case-directory>` here.
The executable uses the DLL's static library. The Python script compares candidate
filters on identical feature vectors. It compares each reference against
each evaluation row of the same format. The four positives include one
metadata-only copy and three compilations of one source update. The 53
negatives include other stages. These counts describe this synthetic set only.

| Cumulative filter | True positives | False positives | False negatives |
| --- | ---: | ---: | ---: |
| Output shape, resource kinds and dimensions, sample and discard counts | 4 | 9 | 0 |
| Operation counts | 4 | 3 | 0 |
| Ordered triples | 4 | 1 | 0 |
| Active interface channels | 4 | 0 | 0 |

Using 128 or 256 SimHash bits in place of the triple multiset and accepting
up to one quarter of the bits differing gave 4 true and 2 false positives
each before channel checks. The direct comparison retains multiplicity.
The active mask distinguishes a declared but unused instance ID from one
read by the shader. More general data flow analysis was deferred. Equal
operation neighborhoods can hide different constants or operand choices.

| Format | Median analysis and summary per binary, microseconds | Token characters |
| --- | ---: | ---: |
| DXBC | 0.8 | 101–157 |
| DXIL | 24.8 | 229–541 |
| SPIR-V | 2.0 | 173–309 |

Local x64 Release, 100 warm in-memory iterations per binary, including
feature extraction and sorting. Times exclude I/O, compilation and graphics
device creation. These measurements do not predict load time in a game.

## Version 1 policy

- Accept VS and PS with known resources, typed interface masks and 5 to
  4096 normalized operations. Five covers the shortest reference and
  supplies three neighborhoods. The upper bound limits a reference to
  about 48 KiB of sorted counts and triple keys. The largest fixture has
  60 operations. Larger real programs still need evaluation.
- For same-format candidates require matching layout, semantics, active
  channels and buffer ranges, independent of binding numbers. Compare
  sorted multisets of operations and of FNV-1 keys for consecutive triples.
  Divide each intersection count by the larger multiset size. Strict
  requires identical operation counts and at least 90% triple overlap.
  Family requires at least 75% and 62.5% respectively. The training
  day/night pair retains at least 77.7% and 62.5% across formats.
  These are initial limits with little data near the boundaries.
- Use common evidence only without a native reference for that stage.
  Require a color-only PS with three or more full color outputs, or a
  full color output, a sampled texture, a constant buffer and a clamp
  operation. Match the shared interface, sampling and resource shape.
  Strict also requires equal clamp presence. Cross-format equivalence
  of precise transforms and shader replacement compatibility are unproven.
- An individual token starts with `sfp1-` and uses lowercase hex for
  little-endian 32-bit words. The first word contains the stage byte,
  format byte and portable and clamp bits at positions 16 and 17.
  The operation count, two 64-bit layout keys, operation words and low
  32 bits of the FNV-1 checksum follow. The maximum length is 32829
  characters. Parsing rejects truncation and unknown versions.
- Extraction and summary cost O(n log n) including sorting, with O(n)
  temporary storage. Comparing two summaries takes O(n + m) time and
  constant extra space. All limits and scores apply to original shaders.
