# Follow-up items

## WWMI DX12 skips Component3 draws for one frame after an INI reload

**Deferred · Low priority** — Verified on 2027-01-02 at `8e486705`

On both runs, failures occurred only on the third frame after the INI reload
completed. The capture from the second run showed that all Component3 draws
resumed on the next frame.

Reopen this issue if draws go missing during normal gameplay, visual artifacts
persist after a reload, or other mods show the same behavior.

### In-game findings

Both runs used the same character details screen in WWMI on D3D12, with
`mod.ini` and `RoverC3Transparency.ini` enabled for
`Rover-Bewitching Heart (All accessories) V1.3`.

| Run | Reload completed at frame | Failure frame | Preparation failures | Render target failures | Component3 draws recorded / requested |
|---|---:|---:|---:|---:|---|
| 1 | 17824 | 17827 | 5 | 58 | Failure frame not captured |
| 2 | 19952 | 19955 | 4 | 38 | 96/134 |

- Both runs first reported `prepare.pending_write_prior_frame`, followed by
  `render_target.color_transition` and `render_target.color_incomplete`.
  Why a write from the previous frame was still pending remains unknown.
- On the second run's failure frame, the three rendering paths recorded 56/79,
  18/33, and 22/22 draws. The four preparation failures overlapped with the
  38 missing draws. Each of the next five frames recorded 134/134 draws.
- Across 24 stable frames sampled before and after the reloads, all 3,216
  Component3 draws matched the requests. A separate 10-second diagnostic run
  after the reload recorded zero failures and zero lost events.

### How to investigate

1. In MCP, start recording failures and subscribe to `reloaded` events before
   calling `xxmi_reload_config`. Use the returned `reload_frame` to measure
   how many frames elapsed before the first failure.
2. Immediately after the reload, use [Frame Analysis](frame-analysis.md) to
   capture `commands` metadata in six-frame batches. A 12-frame capture hit
   the command trace limit. Map capture-relative frame numbers to the game
   frame numbers in diagnostics. For each rendering path, compare the arguments
   and order of Component3 requests in `commands.jsonl` with the draws in `log.txt`.
3. Inspect `target_conflict` and `Dx12GameListResources::Prepare` in
   [Bridge.cpp](../DirectX11/dx12/Bridge.cpp). Compare when the previous write
   was submitted and completed with when the resource was reused after reload.
   If the synchronization rules change, run the
   [split render target regression test](../tools/harness/profiles/zzmi/dx12/check.py)
   to verify that conflicting accesses involving different depth buffers
   are still blocked.
