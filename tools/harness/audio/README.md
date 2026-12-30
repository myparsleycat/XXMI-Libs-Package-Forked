# Sound command checks

Use an isolated checkout in a Visual Studio 2026 x64 developer shell. The probe replaces the output device with a test sink for ModAudio.cpp only. It still runs the importer, INI parser, Media Foundation, audio worker and WARP frame loop.

```powershell
./tools/harness/cpu/dx11/build.bat
msbuild StereovisionHacks.sln -target:DirectX11 -p:Configuration=Release -p:Platform=x64 "-p:ForceImportBeforeCppTargets=$PWD\tools\harness\audio\Probe.targets"
python -B tools/harness/audio/check.py
```

The probe uses `DirectX11/x64/Release/audio-probe` for intermediate files and `x64/Release/audio-probe/d3d11.dll` for the test DLL. Never install or distribute the probe DLL.

If the harness exits with `0xC0000005` in `optimise_command_lists` before the first playback event, check for objects built against different revisions of `Globals`. A layout mismatch can make the optimizer read `mTextureOverrideMap` at the wrong offset. Build the entire DirectX11 target in a clean checkout with the command above. Keep the probe and normal build outputs separate.

The live loop case reads a float WAV with an odd-sized metadata chunk. It checks shared samples, non-finite conditions, the initial resource offset, gain and rate updates, and both timeout and condition fades. Re-entry with a new target gain must continue from the current level. The checks cover relative paths with an explicit namespace, mono and stereo PCM, shared files, command gain, held conditions, loop ownership, initial playback and F10. The startup and reload checks request two unloaded sounds in reverse preload order and verify their playback order. The single-voice case uses odd-length mono 8-bit WAV files and checks that a held loop starts when another loop releases the only voice. The info and debug runs exercise compiled commands and the interpreter. The probe writes playback events and decoded buffer details to stderr, separate from the harness output on stdout. It does not play sound.

The CPU harness uses `virtual-worker-clock` to advance the audio worker and Present expressions on the same clock. The checks cover cooldown, start offsets, embedded WAV loop regions, overlapping voices, and the final position after XAudio2 resets its sample counter. Polling with `0 0` runs another Present without advancing playback.

For frame generation coverage, build the DX12 and Vulkan harnesses with their respective `build.bat` files and run `python -B tools/harness/audio/check.py --frames`. This also checks that direct playback, a sound resource driven by `store_async` and all four automatic triggers produce the same events with zero or three generated pictures, including runs with frame markers.
