# Runtime dependencies

`d3d11.dll` loads some libraries from its own folder when a feature first needs them. `Dependencies/runtime-dependencies.json` lists them, and every release uploads it as the asset `runtime-dependencies.json` together with each library it names. A launcher that installs `d3d11.dll` from a release reads it to know what else to install, so a new library needs no change to the launcher.

```json
{
  "schema": 1,
  "files": [
    { "name": "SPIRV-Tools-shared.dll", "for": ["vulkan"], "purpose": "..." }
  ]
}
```

* `schema`: 1.
* `files`: the libraries, at most 16.
  * `name`: the file name, which is also the name of its release asset: letters, digits, `.`, `_` and `-`, ending in `.dll`, with no path. `d3d11.dll`, `3dmloader.dll` and `d3dcompiler_47.dll` cannot be listed.
  * `for`: the rendering APIs that use it, of `dx11`, `dx12` and `vulkan`. Only for people to read.
  * `purpose`: what it does. Only for people to read.

What the libraries do now:

| Library | Used for |
| --- | --- |
| `dxcompiler.dll`, `dxil.dll` | Shaders of mods on D3D12 games whose own shaders are DXIL |
| `SPIRV-Tools-shared.dll` | [SPIR-V ShaderRegex](ini-language-extensions/spirv-shader-regex/README.md) on Vulkan games |

Without one of them only its feature is missing, and the log says so.

## For a launcher

* Install every listed file next to `d3d11.dll` in every folder that `d3d11.dll` is installed in, whatever `for` says. The rendering API of a game is not known before it runs, and a library is only loaded when it is needed.
* Take each file only from the asset of that name in the same release, checked against the digest GitHub publishes for the asset, and at most 64 MiB. Leave out a release whose manifest names a file that it does not have as an asset.
* Refuse a manifest that breaks the rules above, or is over 64 KiB. Ignore fields it does not know.
* A release without `runtime-dependencies.json`, or with a `schema` above the one the launcher knows, is taken to need `dxcompiler.dll` and `dxil.dll`, as releases did before the manifest.
* A file a later release no longer lists is removed when that release is installed.

## Releasing

Releases are numbered on their own from 2.0.0 and tagged `vMAJOR.MINOR.PATCH`. Releases before 2.0.0 were tagged `vMAJOR.MINOR.PATCH-nhd.N` after the upstream release they built on, and took `3dmloader.dll` and `d3dcompiler_47.dll` from it. From 2.0.0 every release carries the whole runtime.

`tools/release-assets.ps1` checks the manifest against these rules and prints the paths of the assets to upload:

* `d3d11.dll` and `3dmloader.dll`, the injector library, from the build
* `d3dcompiler_47.dll`, `d3dx.ini`, `runtime-dependencies.json` and the listed libraries from `Dependencies`

Run the **Release** workflow from `master` with the inputs left empty. The workflow checks that the latest published release is in `master` history, then uses `semantic-release` to calculate the version and notes from Conventional Commits. If the commits warrant a release, the workflow creates the tag at the selected commit and starts a run on that tag. The tag run builds and attests the assets and creates a draft with the generated notes. Publish the draft after reviewing it.

```powershell
gh workflow run zip-release.yml --repo myparsleycat/XXMI-Libs-Package-Forked --ref master
```

If a release tag is missing its draft or required assets, re-run the failed jobs of its tag run from the link in the original `master` run summary. If dispatch fails before the tag run starts, re-run only the failed jobs of the original `master` run so it reuses the planned version and notes.

If `master` moves while a release is waiting to be planned or tagged, start a new **Release** run from `master`. A retry for a tag that was already created uses its original commit.

Each annotated release tag records the ZIP assets selected from the latest published release when the tag was created. Uploads and draft checks use that tag's list. If a source asset is deleted before it reaches the draft, a retry reports the failed download for the recorded asset.

The repository's **Release workflow dispatch only** Actions policy restricts `.github/workflows/zip-release.yml` to `workflow_dispatch`. This also blocks `push` runs when a new tag points to a commit that still has the old release trigger.

### Resetting an unfinished release

GitHub Actions allows reruns for [30 days after the initial run](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/re-run-workflows-and-jobs). Use this procedure when that window has closed or an unfinished tag has no recorded ZIP list.

1. In **Releases**, confirm the version has either a draft or no release, and in **Actions**, confirm there is no active run for that tag. If the release was published, keep its tag and use the next release for any changes.
2. Check for higher release version tags. If any exist, compare the later drafts or published releases and their release notes with the changes intended for the unfinished version. Resolve any omissions through a later draft or a follow-up release before deciding whether to remove the older tag. Continue with the reset below only when there are no later release tags.
3. Record the tag, its commit SHA and its annotation. Save any draft notes or assets you need. Delete the draft in **Releases** if it exists, then [delete only the unpublished tag](https://docs.github.com/en/get-started/using-git/pushing-commits-to-a-remote-repository#deleting-a-remote-branch-or-tag) from the fork. For example, if `origin` points to this fork and the unfinished tag is `v2.1.1`, run `git push origin --delete refs/tags/v2.1.1`.
4. Start **Release** from `master`. The workflow recalculates the version and notes from the current history and records the ZIP assets for the new tag. Check the new draft before publishing it.

A new library goes into `Dependencies` and into the manifest in the same commit as the code that loads it.
