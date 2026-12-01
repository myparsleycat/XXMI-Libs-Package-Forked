#!/bin/bash
# run.sh [<d3d11.dll>] [frames] [hook|opening|reload-opening|bframes|retry|speed]: a fresh run folder with the DLL (by
# default x64/Release/d3d11.dll) and case/, then the harness, which exits with
# 2 on a failed check. hook has the DLL hook the immediate context instead
# of wrapping it. The other modes run individual video checks.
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
fi
if [ "$argument" = bframes ] || [ "$argument" = retry ] || [ "$argument" = speed ]; then
	cp "case/$argument.ini" "$dir/d3dx.ini" || exit 1
fi
if [ "$3" = hook ]; then
	sed -i 's/^\[System\]\r\?$/&\nhook = immediate_context/' "$dir/d3dx.ini" || exit 1
fi
timeout 115 ./bin/harness.exe "$(cygpath -aw "$dir")" "$argument"
