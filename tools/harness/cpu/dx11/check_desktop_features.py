"""Exercise desktop channel v1 active-mods, key-bindings/VarChanged, reload, and diagnostics on WARP."""

from contextlib import contextmanager
import json
from pathlib import Path
from queue import Empty, Queue
import shutil
import subprocess
import sys
import tempfile
from threading import Thread
from time import monotonic


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
F1 = 0x70
EVENT_RELOADED = 1
CAP_ACTIVE_MODS = 1 << 4
CAP_KEY_BINDINGS = 1 << 5
CAP_RELOAD = 1 << 6


@contextmanager
def process(args, directory):
    with subprocess.Popen(args, cwd=directory, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace") as proc:
        lines = Queue()

        def read_lines():
            for line in proc.stdout:
                lines.put(line.rstrip())

        Thread(target=read_lines, daemon=True).start()
        try:
            yield proc, lines
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()


def send(proc, command):
    proc.stdin.write(command + "\n")
    proc.stdin.flush()


def wait_for(lines, expected):
    deadline = monotonic() + 10
    seen = []
    while (remaining := deadline - monotonic()) > 0:
        try:
            line = lines.get(timeout=remaining)
        except Empty:
            break
        if line.startswith(expected):
            return line
        seen.append(line)
    raise AssertionError(f"no {expected!r}: {seen}")


def check(directory):
    mod_a = directory / "Mods/Character/OutfitA"
    mod_a.mkdir(parents=True)
    mod_a_ini = mod_a / "mod.ini"
    mod_contents = """namespace = outfita
[Constants]
global $visible = 1
global $outfit = 0
[KeyCycle]
key = F1
back = F2
type = cycle
smart = false
transition = 150
condition = $visible
$outfit = 1, 4, 2
"""
    mod_a_ini.write_text(
        mod_contents + "[UnknownBrokenSection]\nfoo = 1\n[TextureOverrideNoHash]\n$outfit = 1\n",
        encoding="utf-8",
    )

    texture_overrides = {
        "Exact": "hash = ad0b1e11",
        "Priority": "hash = ad0b1e11\nmatch_priority = 1",
        "Fuzzy": "match_type = Buffer\nmatch_byte_width = 32",
        "Zed": "hash = ad0b1e11",
    }
    for name, match in texture_overrides.items():
        ini = directory / "Mods" / name / "mod.ini"
        ini.parent.mkdir()
        ini.write_text(
            f"namespace = {name}\n[Constants]\nglobal $hit = 0\n"
            f"[TextureOverrideProbe]\n{match}\npost $hit = 1\n",
            encoding="utf-8",
        )
    with (directory / "Mods/Exact/mod.ini").open("a", encoding="utf-8") as ini:
        for i in range(15):
            ini.write(f"\n[TextureOverrideSameIni{i:02d}]\nhash = ad0b1e11\npost $hit = 1\n")

    root_ini = directory / "d3dx.ini"
    root_contents = """[Logging]
show_warnings = 0
[System]
skip_early_includes_load = 0
config_initialization_delay = -1
[Hunting]
reload_config = no_modifiers VK_F10
[Desktop]
channel = 1
[Include]
include_recursive = Mods
[Constants]
global $root_hit = 0
[TextureOverrideRoot]
hash = ad0b1e11
post $root_hit = 1
[Present]
checktextureoverride = vs-cb0
"""
    root_ini.write_text(root_contents + "[UnknownRootSection]\nfoo = 1\n", encoding="utf-8")

    with process([directory / "harness.exe", "warp", "step-input", "materials=0", "scenery=0"],
                 directory) as (game, frames):
        wait_for(frames, "Ready for input")
        with process([HERE / "bin/client.exe", str(game.pid), "--log", directory / "client.log"],
                     directory) as (client, responses):
            hello_line = wait_for(responses, '{"type":"HelloReply"')
            hello = json.loads(hello_line)["message"]
            caps = hello["capabilities"]
            assert caps & CAP_ACTIVE_MODS, hello
            assert caps & CAP_KEY_BINDINGS, hello
            assert caps & CAP_RELOAD, hello
            wait_for(responses, "  connected in")

            key = 0
            events = []
            var_changes = []

            def present(vk, ms=0):
                nonlocal key
                key = vk
                send(game, f"{vk} {ms}")
                wait_for(frames, "Presented input")

            def tap(vk):
                present(vk)
                present(0)

            def request(command, expected):
                send(client, command)
                deadline = monotonic() + 10
                while monotonic() < deadline:
                    present(key)
                    try:
                        line = responses.get(timeout=0.02)
                    except Empty:
                        continue
                    if line.startswith("{"):
                        reply = json.loads(line)
                        if reply["type"] == "Event":
                            events.append(reply["message"])
                            continue
                        if reply["type"] == "VarChanged":
                            var_changes.append(reply["message"])
                            continue
                        assert reply["type"] == expected, reply
                        return reply["message"]
                raise AssertionError(f"no reply to {command}")

            # 1. Diagnostics captured even with show_warnings = 0
            diag = request("diagnostics", "DiagnosticsReply")
            assert diag["loadedInis"] >= 2, diag
            for section, file, line in (
                ("UnknownBrokenSection", r"mods\character\outfita\mod.ini", len(mod_contents.splitlines()) + 1),
                ("UnknownRootSection", "d3dx.ini", len(root_contents.splitlines()) + 1),
            ):
                broken = [d for d in diag["diagnostics"] if d["section"] == section]
                assert len(broken) == 1, diag
                assert broken[0]["iniPath"].lower() == file and broken[0]["line"] == line, broken[0]
            missing_hash = next(d for d in diag["diagnostics"] if "Section missing Hash=" in d["message"])
            assert missing_hash["iniPath"].lower() == r"mods\character\outfita\mod.ini", missing_hash

            # 2. Key bindings metadata and toggle-lock reflection
            kb = request("keys 0 60", "KeyBindingsReply")
            matches = [b for b in kb["bindings"] if b["iniPath"].lower().endswith(r"mods\character\outfita\mod.ini")]
            assert len(matches) == 1, kb
            b = matches[0]
            assert b["kind"] == 4, b
            assert b["conditionMet"] is True, b
            assert b["toggleLocked"] is False, b
            assert b["keys"] == ["F1"] and b["backKeys"] == ["F2"], b
            assert len(b["vars"]) == 1 and b["vars"][0]["cycleValues"] == [1, 4, 2], b

            request(r'set-lock 1 "Mods\Character\OutfitA"', "ToggleLockApplied")
            kb2 = request("keys 0 60", "KeyBindingsReply")
            b2 = [x for x in kb2["bindings"] if x["iniPath"].lower().endswith(r"mods\character\outfita\mod.ini")][0]
            assert b2["toggleLocked"] is True, b2
            request(r'set-lock 0 "Mods\Character\OutfitA"', "ToggleLockApplied")

            # 3. WatchVars(key_bound) emits VarChanged on key press, but NOT on SetVars
            watch = request("watch 1", "WatchVarsReply")
            assert watch["mode"] == 1 and watch["watchedCount"] >= 1, watch
            var_changes.clear()
            tap(F1)
            for _ in range(5):
                present(0, 40)
            # Pump one more request to flush queued events
            request("ping", "Pong")
            assert any(
                c["name"].lower().endswith(r"\outfit") and c["oldValue"] == 0 and c["newValue"] == 1
                and c["keySection"].lower() == r"key\outfita\cycle" and c["cycleMax"] == 4 and msg["source"] == 1
                for msg in var_changes for c in msg["changes"]
            ), var_changes

            var_changes.clear()
            request(r"set $\outfita\outfit 3", "VarsApplied")
            request("ping", "Pong")
            assert not var_changes, f"SetVars must not echo VarChanged: {var_changes}"

            # 4. Post-only matches include the root INI and deduplicate repeated sections from one file.
            hits = request(r"get $root_hit $\Exact\hit", "VarsReply")
            assert len(hits["values"]) == 2 and all(v["exists"] and v["value"] == 1 for v in hits["values"]), hits
            active = request("active-mods 60", "ActiveModsReply")
            active_inis = {mod["iniPath"].lower() for mod in active["mods"]}
            assert active_inis == {"d3dx.ini", *(f"mods\\{name.lower()}\\mod.ini" for name in texture_overrides)}, active
            assert len(active["conflicts"]) == 1, active
            conflict = active["conflicts"][0]
            assert conflict["kind"] == 1 and conflict["hash"] == 0xad0b1e11, conflict
            assert [p.lower() for p in conflict["iniPaths"]] == [
                "d3dx.ini", r"mods\exact\mod.ini", r"mods\zed\mod.ini",
            ], conflict

            # 5. Native ReloadConfig fixes diagnostics and emits EVENT_RELOADED
            mod_a_ini.write_text(mod_contents, encoding="utf-8")
            root_ini.write_text(root_contents, encoding="utf-8")
            events.clear()
            queued = request("reload 0", "ReloadQueued")
            assert "frame" in queued, queued
            deadline = monotonic() + 10
            while monotonic() < deadline and not any(e["kind"] == EVENT_RELOADED for e in events):
                present(0)
                try:
                    line = responses.get(timeout=0.02)
                except Empty:
                    continue
                if line.startswith("{"):
                    reply = json.loads(line)
                    if reply["type"] == "Event":
                        events.append(reply["message"])
            assert any(e["kind"] == EVENT_RELOADED for e in events), events

            diag_after = request("diagnostics", "DiagnosticsReply")
            assert not any(
                "Unknown section type" in d["message"] or "Section missing Hash=" in d["message"]
                for d in diag_after["diagnostics"]
            ), diag_after


if __name__ == "__main__":
    dll = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "x64/Release/d3d11.dll"
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        shutil.copy2(HERE / "bin/harness.exe", directory)
        shutil.copy2(dll, directory / "d3d11.dll")
        for name in ("d3dcompiler_47.dll", "dxcompiler.dll", "dxil.dll", "SPIRV-Tools-shared.dll"):
            shutil.copy2(ROOT / "Dependencies" / name, directory)
        check(directory)
    print("Desktop features checks passed")
