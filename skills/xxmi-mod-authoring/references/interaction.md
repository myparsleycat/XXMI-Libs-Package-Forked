# Mod controls, input and media

## WebView2 panels and variable bindings

Use `docs/webview2-mod-ui-authoring.md` and `testdata/webui/Wardrobe/` for the v1 contract. Check `[System] enable_web_ui` in the main d3dx.ini and the x64 WebView2 runtime. Only one panel can be open per process. If the mod already has a menu key or preference, use that state and avoid a second owner.

```ini
[Constants]
global $menu_open = 0
global persist $intensity = 0.75

[KeyPanel]
key = no_modifiers /
type = activate
run = CommandListTogglePanel

[CommandListTogglePanel]
$menu_open = 1 - $menu_open

[WebUIPanel]
version = 1
entry = ui/index.html
visible = $menu_open
anchor = top-right
offset = 24, 24
size = 320, 144
bind.intensity = $intensity
range.intensity = 0, 1, 0.05
```

Put these controls in the body of `ui/index.html`. The rendering commands must read `$intensity` for the slider to affect the scene.

```html
<label>Intensity <input type="range" data-xxmi-bind="intensity"></label>
<output data-xxmi-text="intensity"></output>
<button type="button" data-xxmi-close>Close</button>
<output role="status" data-xxmi-status></output>
```

- Bind local globals. Keep user preferences separate from values recomputed every frame. Use `choices.*` for a complete radio group, `read.*` for display, `on_commit.*` for dependent calculations and `action.*` for buttons that change several values. Arrange equivalent callbacks for changes made by hotkey.
- V1 buttons can update local scalars and invoke permitted static pre commands. To request GPU work, set a flag or counter and consume it at the original draw. Confirm both the acknowledgement and the visible effect.
- Keep the UTF-8 page, external CSS, local images and fonts in a dedicated directory. Exclude scripts, remote URLs, inline styles, event handlers and filesystem links. Include one close button and one visible status element. Transparent areas also intercept input. Test panel bounds, focus loss, reopening after reload and synchronization between keys and sliders.

## Mouse capture for in-game menus

Follow `docs/ini-language-extensions/commands/README.md`. In `[Present]` or a list it calls, register the regions each frame while the menu and cursor are visible. The caller supplies normalized x, y, width and height relative to the top-left corner.

```ini
capture_mouse = VK_LBUTTON, $x, $y, $width, $height
capture_mouse = MOVE, $x, $y, $width, $height
capture_mouse = WHEEL, $x, $y, $width, $height, $wheel, $panel_id
```

Button capture and motion capture are independent. The initial press determines who owns a drag. Give each wheel region a stable integer panel ID and consume the value immediately after the command. A skipped command leaves the previous value in place. Check actual game input because games can read the mouse through other paths.

## Video textures and playback clocks

See `docs/ini-language-extensions/resources/video-textures.md`. Set `type = Video` and a relative `filename` in `[ResourceScreen]` and bind it like a texture.

- Use `clock = time` for time since game startup or `clock = frame_number` for game frames since first use. Check `speed` and `loop`. After `pause_unused_frames` stops decoding, the resource resumes at the clock's current position. With `sync = 1` the draw waits for decoding. Test resumption and the last frame.
- Check `color_space`. With `alpha = stacked` the top half supplies color and the lower half supplies luminance for alpha. The output has half the input height.

## Sound triggers and loop lifetime

Use a relative WAV or MP3 path. See `docs/ini-language-extensions/sound-effects.md` for `[SoundClick]` and `[ResourceClick]` with `type = Sound`.

- **One shot.** `play_sound = SoundClick, 1, 1, 150` sets gain, rate and start offset in milliseconds. `stop_sound = SoundClick, 100` fades out over 100 ms. Check repeated calls within a draw frame and the global `[Audio]` limits.
- **Edge at a command location.** `trigger_sound = SoundClick, $active` remembers the last value seen at that location. Let it observe false between activations. Skipping the command preserves its state. Shared callers share this history.
- **Condition evaluated by the sound system.** In `[Sound...]` choose `rising`, `falling`, `change` or `while_true`. Use `play_on_load = 1` to count an initially true condition as a rising edge. For sustained playback combine `condition`, `trigger = while_true`, `loop = 1`, fades and smoothing. Looping precludes `retrigger = overlap`.
- **Loop driven by resource commands.** Positive gain starts a `type = Sound` loop. Subsequent calls update gain and rate, including zero gain. After more than 250 ms without a call the target gain falls to zero. Check the caller's update frequency.

For WAV loop regions, `wsmp` takes precedence over `smpl`. Inspect `SoundClick->Playing`, `->Position`, `->Length` and `->Status` to verify starts, stops and fades.
