#!/bin/bash
# profile.sh list
# profile.sh <importer>/<api> setup|check|bench
# profile.sh <importer>/<api> run cur|ref [harness arguments]
# profile.sh zzmi/dx12 build-scene <name> <capture> [--frame N] [--frames N] [--pipelines] [--shader-info FILE] [--buffer-capture DIR]...
# profile.sh zzmi/dx12 replay <name> [--installed] [--buffer-capture DIR]... [--frames N] [--warmup N] [--debug] [--image-limit N]
# profile.sh zzmi/dx12 check-scene <name> --reference <dll> [--installed] [--buffer-capture DIR]... [--debug] [--image-limit N]
# profile.sh zzmi/dx12 check-capture <capture> [--frame N] [--frames N] [--shader-info FILE] [--buffer-capture DIR]... [--debug] [--image-limit N] [--installed] [--pipelines] [--strict-mods|--strict-commands]
# profile.sh zzmi/dx12 compare <capture> <replay> [--frame N] [--frames N] [--shader-info FILE] [--replay-frame N] [--pipelines] [--strict-mods|--strict-commands]
# XH_REPLAY=<name> [XH_IMAGE_LIMIT=N] profile.sh zzmi/dx12 bench
here="$(cd "$(dirname "$0")" && pwd)" || exit 1
profiles=(gimi/dx11 srmi/dx11 zzmi/dx11 zzmi/dx12 wwmi/dx11 wwmi/dx12 efmi/dx11 efmi/vulkan)
if [ "$1" = list ] && [ $# = 1 ]; then
	printf '%s\n' "${profiles[@]}"
	exit 0
fi
for profile in "${profiles[@]}"; do
	[ "$1" = "$profile" ] && break
done
if [ "$1" != "$profile" ] || [ $# -lt 2 ]; then
	sed -n '2,10p' "$0" >&2
	exit 1
fi
action=$2
shift 2
importer=${profile%/*}
importer=${importer^^}
api=${profile#*/}
export XH_SCENES="$here/profiles/$profile/scenes"

if [[ $action == build-scene || $action == replay || $action == check-scene || $action == check-capture || $action == compare || -n $XH_REPLAY ]]; then
	if [ "$profile" != zzmi/dx12 ]; then
		echo "Capture replay is unavailable for $profile" >&2
		exit 1
	fi
	if [[ -n $XH_REPLAY && $action != run && $action != bench ]]; then
		echo "XH_REPLAY applies to run and bench" >&2
		exit 1
	fi
	case $action in
	build-scene|replay|check-scene)
		[[ $1 =~ ^[a-zA-Z0-9_-]+$ ]] || { echo "Expected a scene name" >&2; exit 1; }
		scene="$XH_SCENES/$1.json"
		shift
		if [ "$action" != build-scene ]; then
			exec python -B "$here/dx12/capture.py" "$action" "$scene" "$@"
		fi
		[ -n "$1" ] || { echo "Expected a capture folder" >&2; exit 1; }
		exec python -B "$here/dx12/capture.py" build "$1" "$scene" "${@:2}" ;;
	check-capture) exec python -B "$here/dx12/capture.py" check "$@" ;;
	compare) exec python -B "$here/dx12/capture.py" compare "$@" ;;
	esac
fi

case $action in
setup|check|bench) [ $# = 0 ] || { echo "$action takes one profile" >&2; exit 1; } ;;
run) [[ $1 == cur || $1 == ref ]] || { echo "Choose cur or ref for run" >&2; exit 1; } ;;
*) echo "Unknown profile action $action" >&2; exit 1 ;;
esac
if [[ $action == setup && $api != dx11 ]]; then
	mkdir -p "$XH_SCENES" || exit 1
	python "$here/cpu/scene.py" "$importer" --out "$XH_SCENES/$importer.scene" || exit 1
fi
case $api in
dx11) exec bash "$here/cpu/xh.sh" "$action" "$importer" "$@" ;;
dx12) exec bash "$here/cpu/dx12.sh" "$action" "$importer" "$@" ;;
vulkan) exec bash "$here/cpu/vk.sh" "$action" "$@" ;;
esac
