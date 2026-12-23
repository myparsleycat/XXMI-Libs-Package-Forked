#!/bin/bash
# Run after building both harnesses. Pass a DLL to test a different build.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
dll=$(realpath "${1:-$here/../../../x64/Release/d3d11.dll}")
for backend in dx12 d3d12 native; do
	if [ "$backend" = dx12 ]; then
		cd "$here/../dx12"
		dir=run/wheel
		bash setup.sh "$dir" "$dll" System.config_initialization_delay=-1
		cp -r bin/fake_nvapi "$dir/"
	else
		cd "$here/../vk"
		dir="run/wheel-$backend"
		bash setup.sh "$dir" "$dll" Rendering.vk_backend="$backend" System.config_initialization_delay=-1
	fi
	cp "$here/wheel.ini" "$dir/Mods/wheel.ini"
	cd "$dir"
	for count in 0 1 5; do
		if [ "$backend" = dx12 ]; then
			args=(wheel=1 frames=110 warmup=80 meshes=2 passes=1 generated="$count")
			[ "$count" != 5 ] || args+=(markers=1)
		else
			args=(--wheel --pool --frames 20 --min-seconds 0 --generated "$count")
			[ "$count" != 5 ] || args+=(--markers)
		fi
		echo "$backend, $count generated presents"
		timeout 60 ./harness.exe "${args[@]}" > wheel.out 2>&1 || { tail -12 wheel.out; exit 1; }
		grep '^wheel: ' wheel.out
	done
done
