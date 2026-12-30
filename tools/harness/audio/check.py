"""Run with the probe build described in README.md. No output device is used."""

from collections import Counter
import os
from pathlib import Path
from queue import Empty
import shutil
import struct
import subprocess
import sys
import tempfile
from time import monotonic
from unittest.mock import patch
import wave

ROOT = Path(__file__).resolve().parents[3]
CPU = ROOT / "tools/harness/cpu/dx11"
sys.path.insert(0, str(CPU))
from check_toggle_lock import F1, F2, F3, F4, F5, F6, F7, RELOAD, process, send

CPU_ARGS = ("warp", "step-input", "virtual-worker-clock", "materials=0", "scenery=0")


def install(directory, harness):
    shutil.copy2(harness / "bin/harness.exe", directory)
    shutil.copy2(ROOT / "x64/Release/audio-probe/d3d11.dll", directory)
    for library in (ROOT / "Dependencies").glob("*.dll"):
        shutil.copy2(library, directory)


def check(directory, level):
    install(directory, CPU)
    (directory / "d3dx.ini").write_text(f"""[System]
config_initialization_delay = -1
skip_early_includes_load = 0
[Logging]
log_level = {level}
[Include]
include_recursive = Mods
user_config = user.ini
[Hunting]
reload_config = no_modifiers VK_F10
""")
    mod = directory / "Mods" / "Test"
    mod.mkdir(parents=True)
    config = ["""namespace = SoundFixture
[Constants]
global $active = 0
global $gain = 0.25
play_sound = SoundFalling, 0.125
play_sound = SoundDirect
[Present]
trigger_sound = SoundCommand, $active
[KeyOn]
key = F1
run = CommandListOn
[CommandListOn]
$active = 1
play_sound = SoundDirect, $gain
[KeyOff]
key = F2
$active = 0
[KeyManual]
key = F3
run = CommandListManual
[CommandListManual]
play_sound = SoundLoop, 0.5
[KeyStop]
key = F4
run = CommandListStop
[CommandListStop]
stop_sound = SoundLoop
stop_sound = SoundLimited
[KeyLimited]
key = F5
run = CommandListLimited
[CommandListLimited]
play_sound = SoundLimited
play_sound = SoundDirect
[SoundLimited]
filename = 0.wav
condition = $active
trigger = while_true
loop = 1
cooldown = 1000
volume = 0.0625
"""]
    expected_pcm = Counter()
    for i, (rate, channels) in enumerate(((44100, 1), (44100, 2), (48000, 1), (48000, 2))):
        with wave.open(str(mod / f"{i}.wav"), "wb") as output:
            output.setparams((channels, 2, rate, 0, "NONE", ""))
            output.writeframes(bytes([i + 1, 0]) * channels * 128)
        expected_pcm[f"pcm {rate} {channels} 16 {256 * channels} {i + 1}"] += 1

    for i, name in enumerate(("Direct", "Command", "Rising", "Falling", "Change", "Loop", "Initial", "Silent")):
        config.append(f"[Sound{name}]\nfilename = {i % 4}.wav\npreload = 1\nvolume = {(i + 1) / 8}\n")
        if i >= 2:
            config.append("condition = $active\n" if i < 6 else "condition = 1\n")
        if 2 <= i < 6:
            config.append("trigger = " + ("rising", "falling", "change", "while_true")[i - 2] + "\n")
        if name == "Loop":
            config.append("loop = 1\n")
        if name == "Initial":
            config.append("play_on_load = 1\n")
    (mod / "Sound.ini").write_text("".join(config))

    args = [directory / "harness.exe", *CPU_ARGS]
    with process(args, directory, stderr_only=True) as (proc, lines):
        observed = Counter()

        def press(key, milliseconds=16):
            send(proc, f"{key} {milliseconds}")
            send(proc, "0 16")

        def expect(*events, pcm=False):
            expected = Counter(events)
            starts = []
            if pcm:
                expected.update(expected_pcm)
            deadline = monotonic() + 15
            while expected and monotonic() < deadline:
                try:
                    line = lines.get(timeout=0.5)
                except Empty:
                    if proc.poll() is not None:
                        raise AssertionError(f"harness exited with 0x{proc.returncode:08X} while waiting for {expected}")
                    continue
                if line.startswith(("voice ", "stop ", "pcm ")):
                    if line.startswith("voice "):
                        starts.append(line)
                    observed[line] += 1
                    assert expected[line], (line, expected, observed)
                    expected[line] -= 1
                    if not expected[line]:
                        del expected[line]
            assert not expected, (expected, observed, proc.poll())
            if pcm:
                assert starts == list(events), starts

        on = ("voice 0.03125 0", "voice 0.25 0", "voice 0.375 0", "voice 0.625 0", "voice 0.75 1")
        off = ("voice 0.5 0", "voice 0.625 0", "stop 0.75")
        # Constants request two cold files in the opposite order to their preloads.
        startup = ("voice 0.0625 0", "voice 0.125 0", "voice 0.875 0")
        expect(*startup, pcm=True)
        for cycle in range(2):
            press(F3)
            expect("voice 0.375 1")
            press(F1)
            expect(*on, "voice 0.0625 1")
            press(F2)
            expect(*off, "stop 0.0625")
            press(F4)
            expect("stop 0.375")
            if cycle == 0:
                press(RELOAD)
                expect(*startup, pcm=True)

        press(F1)
        expect(*on)
        press(F2)
        expect(*off)

        # SoundDirect confirms the worker processed the ignored request before the stop.
        press(F5, 1000)
        expect("voice 0.0625 1", "voice 0.125 0")
        press(F5, 1000)
        expect("voice 0.125 0")
        press(F4)
        expect("stop 0.0625")
        press(F5)
        expect("voice 0.0625 1", "voice 0.125 0")
        send(proc, "quit")
        assert proc.wait(timeout=10) == 0
        print(level, observed)


def check_voice_limit(directory):
    install(directory, CPU)
    for name in ("loop", "cue"):
        with wave.open(str(directory / f"{name}.wav"), "wb") as output:
            output.setparams((1, 1, 48000, 0, "NONE", ""))
            output.writeframes(bytes([128]) * 255)
    (directory / "d3dx.ini").write_text("""[System]
config_initialization_delay = -1
[Audio]
max_voices = 1
[Constants]
global $next = 0
[SoundFirst]
filename = loop.wav
condition = 1
trigger = while_true
loop = 1
[SoundNext]
filename = loop.wav
condition = $next
trigger = while_true
loop = 1
volume = 0.5
[SoundSignal]
filename = cue.wav
condition = $next
[KeyNext]
key = F1
$next = 1
[KeyStop]
key = F2
run = CommandListStop
[CommandListStop]
stop_sound = SoundSignal
stop_sound = SoundFirst
""")
    args = [directory / "harness.exe", *CPU_ARGS]
    with patch.dict(os.environ, XXMI_AUDIO_TEST_RECOVERY="1"), process(args, directory, stderr_only=True) as (proc, lines):
        def event():
            deadline = monotonic() + 10
            while monotonic() < deadline:
                try:
                    line = lines.get(timeout=0.25)
                except Empty:
                    # Advance the retry clock without changing the held condition.
                    send(proc, "0 250")
                    continue
                if line.startswith(("voice ", "stop ", "pcm ")):
                    return line
            raise AssertionError("timed out waiting for the next audio event")

        assert event() == "pcm 48000 1 8 255 128"
        assert event() == "voice 1 1"
        assert event() == "stop 1"
        assert event() == "voice 1 1"
        send(proc, f"{F1} 16")
        # Decoding the separate cue confirms the worker saw the new condition.
        assert event().startswith("pcm ")
        send(proc, f"{F2} 16")
        assert event() == "stop 1"
        assert event() == "voice 0.5 1"
        send(proc, "quit")
        assert proc.wait(timeout=10) == 0
        print("held loop resumed after voice release")


def check_live(directory):
    install(directory, CPU)
    fmt = struct.pack("<HHIIHH", 3, 1, 48000, 192000, 4, 32)
    body = b"WAVEJUNK" + struct.pack("<I", 1) + b"x\0fmt " + struct.pack("<I", len(fmt)) + fmt
    body += b"data" + struct.pack("<I", 256) + bytes(256)
    (directory / "motor.wav").write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)
    (directory / "d3dx.ini").write_text("""[System]
config_initialization_delay = -1
[Constants]
global $power = 0.25
global $running = 1
global $held = 0
global $target = 0
global $fade = 0
[SoundFixed]
filename = motor.wav
condition = $held
trigger = while_true
loop = 1
fade_out_ms = 100
[SoundFade]
filename = motor.wav
condition = $fade
trigger = while_true
loop = 1
volume = $target
rate = $target
fade_in_ms = 100
fade_out_ms = 100
[KeyHold]
key = F5
$held = 1
[KeyRelease]
key = F6
$held = 0
$fade = 0
[KeyTarget]
key = F7
run = CommandListTarget
[CommandListTarget]
stop_sound = SoundFixed, 0
$target = $target * 3 + 1
$fade = 1
[SoundInvalidCondition]
filename = motor.wav
condition = $power / ($power - $power)
play_on_load = 1
[SoundEngine]
filename = motor.wav
condition = $running
trigger = while_true
volume = $power * 2
rate = 0.5 + $power * 2
loop = 1
[ResourceMotor]
type = Sound
filename = motor.wav
loop = 1
fade_ms = 60
[ResourceHit]
type = Sound
filename = motor.wav
[KeyLouder]
key = F1
$power = 0.75
[KeyStop]
key = F2
run = CommandListStop
[CommandListStop]
stop_sound = SoundEngine, 0
[KeyMotor]
key = F3
run = CommandListMotor
[CommandListMotor]
play_sound = ResourceMotor, 1, $power + 0.75, 1
[KeyHit]
key = F4
run = CommandListHit
[CommandListHit]
play_sound = ResourceHit, 4, 10
play_sound = ResourceHit, 2, 0.01
""")
    args = [directory / "harness.exe", *CPU_ARGS]
    with process(args, directory, stderr_only=True) as (proc, lines):
        def expect(*events):
            for expected in events:
                while True:
                    line = lines.get(timeout=10)
                    if line.startswith(("pcm ", "voice ", "gain ", "rate ", "stop ", "buf ")):
                        assert line == expected, (line, expected)
                        break

        expect("pcm 48000 1 32 256 0", "voice 0.5 1")
        send(proc, f"{F1} 16")
        expect("gain 1.5", "rate 2")
        send(proc, f"{F2} 16")
        expect("stop 1.5")
        send(proc, f"{F3} 16")
        expect("rate 1.5", "buf 48 0 0", "voice 0 1")
        send(proc, "0 30")
        expect("gain 0.5")
        send(proc, "0 220")
        expect("gain 1")
        send(proc, "0 30")
        expect("gain 0.5")
        send(proc, f"{F3} 0")
        send(proc, "0 30")
        expect("gain 1")
        send(proc, "0 250")
        expect("gain 0.5")
        send(proc, "0 30")
        expect("stop 0.5")
        send(proc, f"{F5} 16")
        expect("voice 1 1")
        send(proc, f"{F6} 0")
        # The hit in the next frame lets the worker observe the exit at the same virtual time.
        send(proc, f"{F4} 0")
        expect("rate 8", "voice 4 0", "rate 0.05", "voice 2 0")
        send(proc, "0 50")
        expect("gain 0.5")
        send(proc, f"{F5} 0")
        expect("gain 1")
        send(proc, f"{F7} 0")
        expect("stop 1", "voice 0 1")
        send(proc, "0 100")
        expect("gain 1")
        send(proc, f"{F6} 0")
        send(proc, f"{F4} 0")
        expect("rate 8", "voice 4 0", "rate 0.05", "voice 2 0")
        send(proc, "0 50")
        expect("gain 0.5")
        send(proc, f"{F7} 0")
        expect("rate 4")
        send(proc, "0 50")
        expect("gain 2.25")
        send(proc, "0 50")
        expect("gain 4")
        send(proc, "quit")
        assert proc.wait(timeout=10) == 0
        print("shared PCM, live loop modulation, timeout reversal and overlapping hits")


def check_frames(directory, backend):
    dx12 = backend == "dx12"
    harness = ROOT / "tools/harness" / ("dx12" if dx12 else "vk")
    install(directory, harness)
    if dx12:
        shutil.copytree(harness / "bin/fake_nvapi", directory / "fake_nvapi")
    else:
        for shader in (harness / "bin").glob("*.spv"):
            shutil.copy2(shader, directory)
    settings = ["System.config_initialization_delay=-1", "System.check_foreground_window=0"]
    if not dx12:
        settings.append(f"Rendering.vk_backend={backend}")
    subprocess.run([sys.executable, harness.parent / "common/make_ini.py", directory / "d3dx.ini", *settings], check=True)
    mod = directory / "Mods"
    mod.mkdir()
    with wave.open(str(mod / "test.wav"), "wb") as output:
        output.setparams((1, 2, 48000, 0, "NONE", ""))
        output.writeframes(bytes(256))
    config = ["""[Constants]
global $step = 0
global $active = 0
global $sample = 0
global $ready = 0
global $gain = 0
global $rate = 1
[ResourceState]
type = Buffer
format = R32_FLOAT
bind_flags = shader_resource
data = 0.75
[ResourceHit]
type = Sound
filename = test.wav
[Present]
store_async = $sample, ResourceState, 0
$step = $step + 1
$active = ($step >= 15 && $step < 25) || $step >= 35
if $step == 15
    play_sound = SoundDirect
    play_sound = ResourceHit, $sample, 1.5
    $ready = rt_width != 0
    $gain = $ready * 0.625
    if rt_height != 0
        $rate = 2
    endif
    play_sound = ResourceHit, $gain
    play_sound = ResourceHit, 0.875, $rate
endif
[SoundDirect]
filename = test.wav
preload = 1
retrigger = overlap
"""]
    for i, trigger in enumerate(("rising", "falling", "change", "while_true")):
        config.append(f"""[Sound{i}]
filename = test.wav
condition = $active
trigger = {trigger}
volume = {(i + 1) / 8}
loop = {int(trigger == 'while_true')}
""")
    (mod / "audio.ini").write_text("".join(config))
    for generated, markers in ((0, False), (3, False), (3, True)):
        if dx12:
            args = ["frames=100", "warmup=60", "meshes=2", "passes=1", f"generated={generated}"]
            if markers:
                args.append("markers=1")
        else:
            args = ["--pool", "--frames", "55", "--min-seconds", "1", "--generated", str(generated)]
            if markers:
                args.append("--markers")
        run = subprocess.run([directory / "harness.exe", *args], cwd=directory, check=True,
                             capture_output=True, timeout=60, text=True, errors="replace")
        events = Counter(line for line in run.stderr.splitlines() if line.startswith(("voice ", "stop ", "rate ")))
        print(backend, generated, markers, events)
        assert events == {"voice 0.75 0": 1, "voice 1 0": 1, "voice 0.125 0": 2, "voice 0.25 0": 1, "voice 0.375 0": 3,
                          "voice 0.5 1": 2, "stop 0.5": 1, "voice 0.625 0": 1, "voice 0.875 0": 1,
                          "rate 1.5": 1, "rate 2": 1}


def make_loop_wav(path, samples=48000, rate=48000, smpl=None, wsmp=None):
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate * 2, 2, 16)
    body = b"WAVEfmt " + struct.pack("<I", len(fmt)) + fmt
    if smpl is not None:
        start, end = smpl
        smpl_chunk = struct.pack("<9I6I", 0, 0, 0, 60, 0, 0, 0, 1, 0, 0, 0, start, end, 0, 0)
        body += b"smpl" + struct.pack("<I", len(smpl_chunk)) + smpl_chunk
    if wsmp is not None:
        start, length = wsmp
        wsmp_chunk = struct.pack("<IHhIII4I", 20, 60, 0, 0, 0, 1, 16, 0, start, length)
        body += b"wsmp" + struct.pack("<I", len(wsmp_chunk)) + wsmp_chunk
    pcm = bytes(samples * 2)
    body += b"data" + struct.pack("<I", len(pcm)) + pcm
    path.write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)


def check_clock_offset_loops(directory):
    install(directory, CPU)
    make_loop_wav(directory / "smpl_loop.wav", samples=48000, rate=48000, smpl=(12000, 35999))
    (directory / "smpl_once.wav").hardlink_to(directory / "smpl_loop.wav")
    make_loop_wav(directory / "both_loop.wav", samples=48000, rate=48000,
                  smpl=(12000, 35999), wsmp=(4800, 19200))
    (directory / "bad.wav").write_bytes(b"NOT_A_WAV!")
    with wave.open(str(directory / "probe.wav"), "wb") as output:
        output.setparams((1, 2, 48000, 0, "NONE", ""))
        output.writeframes(bytes(256))
    (directory / "d3dx.ini").write_text("""[System]
config_initialization_delay = -1
[Constants]
global $stage = 0
[SoundSmplLoop]
filename = smpl_loop.wav
loop = 1
preload = 1
retrigger = restart
[SoundSmplOnce]
filename = smpl_once.wav
loop = 0
retrigger = restart
[SoundWsmpLoop]
filename = both_loop.wav
loop = 1
preload = 1
retrigger = restart
[SoundOverlap]
filename = smpl_loop.wav
retrigger = overlap
[SoundBad]
filename = bad.wav
preload = 1
[SoundProbe]
filename = probe.wav
preload = 1
retrigger = overlap
max_instances = 16
once_per_frame = 0
[Present]
if $stage == 0 && SoundSmplLoop->Length >= 999 && SoundSmplLoop->Length <= 1001 && SoundSmplOnce->Length >= 999 && SoundSmplLoop->Status == 0 && SoundSmplLoop->Playing == 0 && SoundBad->Status == 4 && SoundBad->Playing == 0
    $stage = 1
    play_sound = SoundProbe, 0.125
endif
if $stage == 1 && SoundWsmpLoop->Status == 2 && SoundWsmpLoop->Playing == 1 && SoundWsmpLoop->Position >= 330 && SoundWsmpLoop->Position <= 370
    $stage = 2
    play_sound = SoundProbe, 0.25
endif
if $stage == 2 && SoundSmplLoop->Status == 2 && SoundSmplLoop->Position >= 1250 && SoundSmplLoop->Rate == 2
    $stage = 3
    play_sound = SoundProbe, 0.375
endif
if $stage == 4 && SoundSmplOnce->Status == 2 && SoundSmplOnce->Playing == 1 && SoundSmplOnce->Position >= 880 && SoundSmplOnce->Position <= 920
    $stage = 5
    play_sound = SoundProbe, 0.625
endif
if $stage == 5 && SoundSmplOnce->Status == 3 && SoundSmplOnce->Playing == 0 && SoundSmplOnce->Position == SoundSmplOnce->Length
    $stage = 6
    play_sound = SoundProbe, 0.75
endif
if $stage == 7 && SoundSmplOnce->Status == 0 && SoundSmplOnce->Position == 0
    $stage = 8
    play_sound = SoundProbe, 0.875
endif
if $stage == 8 && SoundOverlap->Playing == 1 && SoundOverlap->Position >= 490 && SoundOverlap->Position <= 560
    $stage = 9
    play_sound = SoundProbe, 1
endif
[KeyWsmpStart]
key = F1
run = CommandListWsmpStart
[CommandListWsmpStart]
play_sound = SoundWsmpLoop, 1, 1, 200
[KeyWsmpPastLoop]
key = F2
run = CommandListWsmpPastLoop
[CommandListWsmpPastLoop]
play_sound = SoundWsmpLoop, 1, 1, 600
[KeySmplFast]
key = F3
run = CommandListSmplFast
[CommandListSmplFast]
stop_sound = SoundWsmpLoop, 0
play_sound = SoundSmplLoop, 1, 2, 100
[KeyHardStop]
key = F4
run = CommandListHardStop
[CommandListHardStop]
stop_sound = SoundSmplLoop, 0
if $stage == 3 && SoundSmplLoop->Playing == 0 && SoundSmplLoop->Status == 0 && SoundSmplLoop->Position == 0
    $stage = 4
    play_sound = SoundProbe, 0.5
endif
[KeyOnce]
key = F5
run = CommandListOnce
[CommandListOnce]
play_sound = SoundSmplOnce, 1, 1, 800
[KeyClearFinished]
key = F6
run = CommandListClearFinished
[CommandListClearFinished]
stop_sound = SoundSmplOnce, 0
$stage = 7
[KeyOverlap]
key = F7
run = CommandListOverlap
[CommandListOverlap]
play_sound = SoundOverlap, 1, 1, 2000
play_sound = SoundOverlap, 0.5, 1, 500
""")
    args = [directory / "harness.exe", *CPU_ARGS]
    with process(args, directory, stderr_only=True) as (proc, lines):
        def wait_event(expected):
            deadline = monotonic() + 10
            seen = []
            while monotonic() < deadline:
                try:
                    line = lines.get(timeout=0.025)
                except Empty:
                    send(proc, "0 0")
                    continue
                if line.startswith(("voice ", "stop ", "buf ", "rate ")):
                    seen.append(line)
                    if line == expected:
                        return seen
            raise AssertionError(f"timed out waiting for {expected!r}; seen={seen}")

        # Stage 0 -> 1: preload lengths (including shared clip) and failed clip status
        wait_event("voice 0.125 0")

        # F1: wsmp priority over smpl + 200ms offset inside loop
        send(proc, f"{F1} 16")
        wait_event("buf 9600 4800 19200")
        wait_event("voice 1 1")
        send(proc, "0 150")
        wait_event("voice 0.25 0")

        # F2: offset past wsmp loop end falls back to full-sound loop (LoopBegin=0, LoopLength=0)
        send(proc, f"{F2} 16")
        wait_event("buf 28800 0 0")
        wait_event("voice 1 1")

        # F3: smpl loop with rate=2 and 100ms offset; advances past Length
        send(proc, f"{F3} 16")
        wait_event("buf 4800 12000 24000")
        wait_event("voice 1 1")
        send(proc, "0 600")
        wait_event("voice 0.375 0")

        # F4: same-frame instant hard-stop coherence
        send(proc, f"{F4} 16")
        wait_event("voice 0.5 0")

        # F5: non-looping playback of smpl WAV clears loop region, progresses to Playing then Finished
        send(proc, f"{F5} 16")
        wait_event("buf 38400 0 0")
        wait_event("voice 1 0")
        send(proc, "0 100")
        wait_event("voice 0.625 0")
        send(proc, "0 150")
        wait_event("voice 0.75 0")

        # F6: stop_sound clears Finished back to Stopped and Position=0
        send(proc, f"{F6} 16")
        wait_event("voice 0.875 0")

        # F7: out-of-range offset falls back to 0; overlap offset works and tracks newest voice
        send(proc, f"{F7} 16")
        wait_event("buf 24000 0 0")
        wait_event("voice 1 0")

        send(proc, "quit")
        assert proc.wait(timeout=10) == 0
        print("clock, status, start offset, and wsmp/smpl loop regions")


for level in ("info", "debug"):
    with tempfile.TemporaryDirectory() as temp:
        check(Path(temp), level)

with tempfile.TemporaryDirectory() as temp:
    check_voice_limit(Path(temp))

with tempfile.TemporaryDirectory() as temp:
    check_live(Path(temp))

with tempfile.TemporaryDirectory() as temp:
    check_clock_offset_loops(Path(temp))

if "--frames" in sys.argv:
    for backend in ("dx12", "native", "d3d12"):
        with tempfile.TemporaryDirectory() as temp:
            check_frames(Path(temp), backend)
