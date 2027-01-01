#!/bin/bash
# run.sh [<d3d11.dll>] [frames] [opening|reload-opening|bframes|retry|speed]: a fresh run folder with the DLL (by
# default x64/Release/d3d11.dll) and case/, then the harness, which exits with
# 2 on a failed check. The modes run individual video checks.
here="$(cd "$(dirname "$0")" && pwd)"
cd "$here" || exit 1
[ -x bin/harness.exe ] || { echo "no bin/harness.exe: run build.bat first"; exit 1; }
dll=${1:-../../../x64/Release/d3d11.dll}
[ -f "$dll" ] || { echo "no DLL at $dll"; exit 1; }
dir=run
argument=${2:-60}
if [ "$3" = opening ] || [ "$3" = reload-opening ]; then
	dir=bin/run-opening
	argument=$3
elif [ "$3" = bframes ] || [ "$3" = retry ] || [ "$3" = speed ]; then
	dir=bin/run-$3
	argument=$3
elif [ -n "$3" ]; then
	echo "Unknown video check: $3" >&2
	exit 1
fi
rm -rf "$dir"
mkdir -p "$dir"
cp case/* "$dir/" || exit 1
cp "$dll" "$dir/d3d11.dll" || exit 1
if [ "$argument" = opening ] || [ "$argument" = reload-opening ]; then
	cp case/opening.ini "$dir/d3dx.ini" || exit 1
	if [ "$argument" = reload-opening ]; then
		sed -i 's/^config_initialization_delay = -1/config_initialization_delay = 6/' "$dir/d3dx.ini" || exit 1
	fi
elif [ "$argument" = bframes ] || [ "$argument" = retry ] || [ "$argument" = speed ]; then
	cp "case/$argument.ini" "$dir/d3dx.ini" || exit 1
else
	python - "$dir" <<'PY' || exit 1
from pathlib import Path
import struct
import sys

folder = Path(sys.argv[1]) / "VideoMod" / "res"
folder.mkdir(parents=True)
frames = Path("case/frames.mp4").read_bytes()
(folder / "frames.mp4").write_bytes(frames)
with (folder / "large.mp4").open("wb") as video:
    video.write(frames)
    # An MP4 free space box keeps the same frames in a large file.
    padding = 32 << 20
    video.write(struct.pack(">I4s", padding, b"free"))
    video.truncate(len(frames) + padding)
PY
fi
timeout 115 ./bin/harness.exe "$(cygpath -aw "$dir")" "$argument"
