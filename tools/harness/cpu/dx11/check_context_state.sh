#!/bin/bash
# Run after build.bat. Optional argument: the d3d11.dll to test.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
common="$here/../../common"
run=$(mktemp -d "$here/bin/context-state-XXXXXX")
"$common/install_dll.sh" "$run" "$@"
python "$common/make_ini.py" "$run/d3dx.ini" Loader.target=context_state.exe Logging.log_level=info \
	System.allow_platform_update=1 System.config_initialization_delay=-1
cp "$here/bin/context_state.exe" "$run/"
"$run/context_state.exe" "$(cygpath -aw "$run")"
