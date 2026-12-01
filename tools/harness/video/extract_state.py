import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text(encoding="utf-8")


def function(name):
    start = source.index(name + "(")
    start = source.rfind("\n", 0, start) + 1
    end = source.index("\n}", start)
    return source[start:end + 2]


legacy = "bool advance_target(" not in source
clock = ["target_position"] if legacy else ["time_position", "advance_target"]
functions = clock + ["wait_for_frame", "use"]
impl = "\n\n".join(function(name) for name in functions)
impl = f"#define LEGACY_WAIT {int(legacy)}\n" + impl
Path(sys.argv[2]).write_text(impl + "\n", encoding="utf-8")
