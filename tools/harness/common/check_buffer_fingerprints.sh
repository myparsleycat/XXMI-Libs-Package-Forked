#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
dll=${BUFFER_DLL:-"$PWD/../../../x64/Release/d3d11.dll"}
root=$(mktemp -d "$PWD/buffer-XXXXXX")
trap 'rm -rf -- "$root"' EXIT
if [[ $# == 0 ]]; then set -- dx11 dx12 vk; fi
for api in "$@"; do
    dir="$root/$api"
    settings=(System.check_foreground_window=0 Rendering.auto_lod=0 Rendering.mesh_fingerprints=0
              Logging.log_level=info Logging.unbuffered=1)
    anchor=index
    cases=(direct dual)
    case "$api" in
        dx11)
            bash install_dll.sh "$dir" "$dll"
            cp ../cpu/dx11/bin/context_state.exe "$dir/"
            settings+=(Loader.target=context_state.exe System.allow_platform_update=1 System.config_initialization_delay=-1)
            before=(./context_state.exe "$(cygpath -aw "$dir")" independent)
            after=("${before[@]:0:2}" independent32)
            anchor=independent
            cases+=(skin-resize skin-shared dynamic resize priority filtered-hash group conflict filtered malformed rival regions skin run short-run short-pre-run)
            ;;
        dx12)
            bash ../skin/setup.sh "$dir" "$dll"
            rm "$dir/Mods/harness.ini"
            settings+=(Hunting.dx12_dump_hashes=1)
            before=(./skin.exe mesh placed_index frames=24)
            after=(./skin.exe mesh32 frames=16)
            cases+=(skip parts post post-rebound dual-post filter-index)
            ;;
        vk)
            bash ../vk/setup.sh "$dir" "$dll"
            settings+=(Loader.target=harness.exe Loader.require_admin=false Rendering.track_region_hashes=1 Hunting.vk_dump_hashes=1)
            before=(./harness.exe --mesh --mesh-bones --frames 24)
            after=(./harness.exe --mesh32 --frames 16)
            cases+=(exact-first exact-last invalid-exact range)
            ;;
        *) exit 1 ;;
    esac
    python make_ini.py "$dir/d3dx.ini" "${settings[@]}" Rendering.analyse_fingerprints=1 Hunting.hunting=1 \
        Hunting.analyse_frame=NO_VK_F24 "Hunting.analyse_options=dump_vb dump_ib buf"
    python make_lod.py "$dir" "$api" mesh original "$anchor"
    : > "$dir/Mods/test.ini"
    (cd "$dir" && "${before[@]}" > /dev/null)
    if [[ $api == vk ]]; then
        grep -q 'fingerprint=bf1:blend:2:32:0:0:4:' "$dir"/FrameAnalysis/FrameAnalysis-*/log.txt
    fi
    for selector in "${cases[@]}"; do
        variant=updated
        extra=()
        draw=("${after[@]}")
        if [[ $selector == range ]]; then
            extra+=(Rendering.track_region_hashes=0)
            draw+=(--mesh-range)
        fi
        if [[ $selector == rival ]]; then variant=rival; fi
        if [[ $selector == regions ]]; then extra+=(Rendering.track_region_hashes=1); fi
        if [[ $selector == skin ]]; then
            extra+=(Rendering.auto_lod=1)
            mkdir "$dir/Mods/skin"
            python make_lod.py "$dir/Mods/skin" dx11 skin
        fi
        python make_ini.py "$dir/d3dx.ini" "${settings[@]}" "${extra[@]}"
        python make_lod.py "$dir" "$api" mesh "$variant" "$anchor" "$selector"
        if [[ $selector == skin-* ]]; then draw=("${before[@]:0:2}" capacity); fi
        out=$(cd "$dir" && "${draw[@]}") || { echo "$out"; exit 1; }
        if [[ $selector == skin ]]; then mv "$dir/Mods/skin" "$root/skin"; fi
        case "$api/$selector" in
            dx11/skin-*) ;;
            dx11/*)
                case "$selector" in
                    resize)
                        grep -qx 'position bytes: 128' <<< "$out"
                        expected='0.125 0.000 0.750 0' ;;
                    priority|group) expected='0.125 0.375 0.250 1' ;;
                    conflict) expected='0.125 0.375 0.250 0' ;;
                    run) expected='0.125 0.000 0.750 0' ;;
                    regions) expected='-0.500 0.000 0.750 2' ;;
                    malformed|filtered|short-run|short-pre-run) expected='-0.500 0.000 0.750 0' ;;
                    rival) expected='0.125 0.375 0.750 2' ;;
                    *) expected='0.125 0.375 0.250 2' ;;
                esac
                [[ $(grep 'independent:' <<< "$out" | tail -n 4 | grep -Fxc "independent: $expected") == 4 ]]
                if [[ $selector != resize ]]; then grep -qx 'position bytes: 64' <<< "$out"; fi
                if [[ $selector == direct ]]; then
                    if [[ ${MESH_BENCH:-0} == 1 ]]; then grep 'buffer benchmark' <<< "$out"; fi
                    (cd "$dir" && "${after[@]:0:2}" updates32) > "$dir/updates.log" || { cat "$dir/updates.log"; exit 1; }
                    out=$(cd "$dir" && MESH_EVICT=1 "${after[@]}")
                    [[ $(grep 'independent:' <<< "$out" | tail -n 4 | grep -Fxc "independent: $expected") == 4 ]]
                fi
                ;;
            dx12/*)
                if [[ $selector == post-rebound ]]; then
                    grep -q '^  game square .*DRAWN (191,64,0)' <<< "$out"
                elif [[ $selector == parts ]]; then
                    [[ $(grep -Fc 'DRAWN (64,191,0)' <<< "$out") == 3 ]]
                else
                    grep -q '^  game square .*empty' <<< "$out"
                fi
                if [[ $selector == direct ]]; then
                    out=$(cd "$dir" && "${after[@]}" alias_index)
                    grep -q '^  game square .*DRAWN (191,64,0)' <<< "$out"
                    out=$(cd "$dir" && "${after[@]}" placed_index)
                    grep -q '^  game square .*empty' <<< "$out"
                    python make_ini.py "$dir/d3dx.ini" "${settings[@]}" Hunting.hunting=1 \
                        Hunting.analyse_frame=NO_VK_F24 "Hunting.analyse_options=hold dump_ib buf"
                    out=$(cd "$dir" && "${after[@]}" placed_index)
                    grep -q '^  game square .*empty' <<< "$out"
                fi
                ;;
            vk/*) grep -q 'middle: 76 0 0 0' <<< "$out" ;;
        esac
        for kind in Mesh Buffers; do
            [[ ! -d "$dir/ShaderCache/Shaders/v2/Observations/$kind" ]]
        done
        echo "$api $selector OK"
    done
    if [[ $api == dx11 ]]; then
        python make_ini.py "$dir/d3dx.ini" "${settings[@]}" Rendering.mesh_fingerprints=2
        python make_lod.py "$dir" dx11 mesh original independent empty-dual
        out=$(cd "$dir" && "${before[@]}")
        [[ $(grep 'independent:' <<< "$out" | tail -n 4 | grep -Fxc 'independent: 0.125 0.375 0.250 2') == 4 ]]
        [[ ! -d "$dir/ShaderCache/Shaders/v2/Observations/Buffers" ]]
        python make_lod.py "$dir" dx11 mesh original independent
        (cd "$dir" && "${before[@]}" --wait-for-reference > /dev/null)
        for selector in invalid-dual empty-dual; do
            python make_lod.py "$dir" dx11 mesh updated independent "$selector"
            out=$(cd "$dir" && "${after[@]}")
            [[ $(grep 'independent:' <<< "$out" | tail -n 4 | grep -Fxc 'independent: -0.500 0.000 0.750 0') == 4 ]]
            echo "dx11 $selector with learned references OK"
        done
    fi
done
