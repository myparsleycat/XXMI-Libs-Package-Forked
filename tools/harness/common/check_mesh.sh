#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")" || exit 1
dll="$PWD/../../../x64/Release/d3d11.dll"
mode=${MESH_MODE:-0}
anchor=${MESH_ANCHOR:-ib}
root=$(mktemp -d "$PWD/mesh-XXXXXX")
trap 'rm -rf -- "$root"' EXIT
if [[ $# == 0 ]]; then set -- dx11 dx12 vk; fi
for api in "$@"; do
    for lod in 0 1; do
        dir="$root/$api-$lod"
        cache="$dir/ShaderCache/Shaders/v2/Observations/Mesh"
        settings=(Rendering.auto_lod="$lod" Rendering.mesh_fingerprints="$mode" Logging.log_level=info Logging.unbuffered=1)
        case $api in
            dx11)
                bash install_dll.sh "$dir" "$dll"
                cp ../cpu/dx11/bin/context_state.exe "$dir/"
                python make_ini.py "$dir/d3dx.ini" Loader.target=context_state.exe System.allow_platform_update=1 \
                    System.config_initialization_delay=-1 "${settings[@]}"
                ;;
            dx12)
                bash ../skin/setup.sh "$dir" "$dll" "${settings[@]}"
                if [[ $anchor == ib ]]; then
                    sample="$root/skin-$lod"
                    bash ../skin/setup.sh "$sample" "$dll" "${settings[@]}" Rendering.dx12_defer_upload_hash=$((2 * lod))
                    python ../skin/make_mod.py "$sample/Mods/skin" 0
                    (
                        cd "$sample"
                        references=ShaderCache/Shaders/v2/Observations/Mesh
                        ./skin.exe unuseduv frames=8 > /dev/null
                        [[ ! -d $references ]]
                        out=$(./skin.exe uv splitskin unhashed frames=16 dump=first.bmp)
                        [[ $(grep -Fc 'DRAWN (229,153,51)' <<< "$out") == 2 ]]
                        if [[ $mode == 0 ]]; then
                            [[ ! -d $references ]]
                        else
                            shards=("$references"/*.bin)
                            [[ ${#shards[@]} == 1 && -s ${shards[0]} ]]
                            cp "${shards[0]}" reference
                            ./skin.exe uv splitskin frames=16 dump=second.bmp > /dev/null
                            cmp first.bmp second.bmp
                            cmp "${shards[0]}" reference
                            grep -q 'Mesh references: 1 loaded, 0 incomplete buckets' d3d11_log.txt
                            [[ $(grep -c 'Mesh streams: decoded' d3d11_log.txt) == 1 ]]
                            out=$(./skin.exe uv splitskin reorder_weights frames=16)
                            grep -q '^  game square .*DRAWN' <<< "$out"
                            grep -q 'Mesh skin candidate: unique' d3d11_log.txt
                            cmp "${shards[0]}" reference
                        fi
                    )
                fi
                rm "$dir/Mods/harness.ini"
                ;;
            vk) bash ../vk/setup.sh "$dir" "$dll" "${settings[@]}" ;;
            *) exit 1 ;;
        esac
        if [[ $api == dx11 && $mode != 0 && $anchor == ib ]]; then
            sample="$root/independent-$lod"
            mkdir "$sample"
            cp "$dir"/*.dll "$dir/context_state.exe" "$dir/d3dx.ini" "$sample/"
            path=$(cygpath -aw "$sample")
            for variant in original updated rival; do
                python make_lod.py "$sample" dx11 mesh "$variant" independent
                args=(independent32)
                expected='independent: 0.125 0.375 0.250 2'
                if [[ $variant == original ]]; then
                    args=(independent --wait-for-reference)
                elif [[ $mode == 1 ]]; then
                    expected='independent: -0.500 0.000 0.750 0'
                elif [[ $variant == rival ]]; then
                    expected='independent: 0.125 0.375 0.750 2'
                fi
                out=$(cd "$sample" && ./context_state.exe "$path" "${args[@]}")
                if [[ ${MESH_BENCH:-0} == 1 ]]; then
                    echo "$api auto_lod=$lod mode=$mode $variant $(grep 'buffer benchmark' <<< "$out")"
                fi
                [[ $(grep 'independent:' <<< "$out" | tail -n 4 | grep -Fxc "$expected") == 4 ]]
            done
            for streams in bindings binding; do
                sample="$root/$streams-$lod"
                mkdir "$sample"
                cp "$dir"/*.dll "$dir/context_state.exe" "$dir/d3dx.ini" "$sample/"
                path=$(cygpath -aw "$sample")
                python make_lod.py "$sample" dx11 mesh original "$streams"
                out=$(cd "$sample" && ./context_state.exe "$path" mesh-bindings --wait-for-reference) || { echo "$out"; exit 1; }
                expected='mesh bindings: 0.250 0.125'
                if [[ $streams == binding ]]; then expected='mesh bindings: 0.250 -0.500'; fi
                [[ $(grep -Fc "$expected" <<< "$out") == 12 ]]
                for variant in updated unchecked short missing-binding rival; do
                    if [[ $streams == binding && $variant != updated ]]; then continue; fi
                    python make_lod.py "$sample" dx11 mesh "$variant" "$streams"
                    out=$(cd "$sample" && ./context_state.exe "$path" mesh-bindings32)
                    if [[ $mode == 2 && $variant == updated ]]; then
                        [[ $(grep 'mesh bindings:' <<< "$out" | tail -n 4 | grep -Fc "$expected") == 4 ]]
                    else
                        [[ $(grep -Fc 'mesh bindings: 0.750 -0.500' <<< "$out") == 12 ]]
                    fi
                    if [[ $variant == updated ]]; then
                        [[ $(grep -c 'Mesh decision: unique' "$sample/d3d11_log.txt") == 1 ]]
                    fi
                done
            done
        fi
        if [[ $api != dx11 && $mode == 2 && $anchor == ib ]]; then
            for variant in original updated rebound; do
                python make_lod.py "$dir" "$api" mesh "$variant" index
                arg=mesh32
                if [[ $variant == original ]]; then arg=mesh; fi
                if [[ $api == dx12 ]]; then
                    out=$(cd "$dir" && ./skin.exe "$arg" frames=12)
                    if [[ $variant == rebound ]]; then
                        grep -q '^  game square .*DRAWN (191,64,0)' <<< "$out"
                    else
                        grep -q '^  game square .*empty' <<< "$out"
                    fi
                else
                    out=$(cd "$dir" && ./harness.exe "--$arg" --frames 12)
                    if [[ $variant == rebound ]]; then
                        grep -q 'middle: 0 64 191 0' <<< "$out"
                    else
                        grep -q 'middle: 76 0 0 0' <<< "$out"
                    fi
                fi
            done
        fi
        if [[ $api == vk && $mode == 2 && $anchor == ib ]]; then
            sample="$root/bones-$lod"
            bash ../vk/setup.sh "$sample" "$dll" "${settings[@]}"
            python make_lod.py "$sample" vk mesh original ib
            (cd "$sample" && ./harness.exe --mesh --mesh-bones --frames 24 > /dev/null)
            python make_lod.py "$sample" vk mesh updated ib
            out=$(cd "$sample" && ./harness.exe --mesh32 --frames 16)
            [[ $out == *"middle: 0 64 191 0"* ]]
            out=$(cd "$sample" && ./harness.exe --mesh32 --mesh-bones --frames 16)
            [[ $out == *"middle: 0 191 64 0"* ]]
            out=$(cd "$sample" && ./harness.exe --mesh32 --mesh-bones --mesh-recycle --frames 16)
            [[ $out == *"middle: 0 64 191 0"* ]]
        fi
        if [[ $api == dx12 && $mode != 0 && $anchor == ib ]]; then
            sample="$root/position-$lod"
            bash ../skin/setup.sh "$sample" "$dll" "${settings[@]}"
            rm "$sample/Mods/harness.ini"
            for variant in original updated rival; do
                python make_lod.py "$sample" dx12 mesh "$variant" position
                arg=mesh32
                if [[ $variant == original ]]; then arg=mesh; fi
                out=$(cd "$sample" && ./skin.exe "$arg" frames=12)
                if [[ $variant == original || ($mode == 2 && $variant == updated) ]]; then
                    grep -q '^  game square .*empty' <<< "$out"
                    grep -q 'mod bar where its compute shader moves it .*DRAWN (191,64,0)' <<< "$out"
                    if [[ $variant == updated ]]; then
                        out=$(cd "$sample" && ./skin.exe mesh32 overwrite_part frames=12)
                        grep -q '^  game square .*DRAWN (191,64,0)' <<< "$out"
                        grep -q 'mod bar where its compute shader moves it .*empty' <<< "$out"
                    fi
                else
                    grep -q '^  game square .*DRAWN (191,64,0)' <<< "$out"
                    grep -q 'mod bar where its compute shader moves it .*empty' <<< "$out"
                fi
            done
        fi
        if [[ $mode != 0 ]]; then
            python make_lod.py "$dir" "$api" mesh original "$anchor"
            if [[ $api == dx11 ]]; then
                (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-discard)
                [[ ! -d "$cache" ]]
                (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-execute --wait-for-reference)
            elif [[ $api == vk ]]; then
                (cd "$dir" && ./harness.exe --mesh-mapped --frames 12 > /dev/null)
                [[ ! -d "$cache" ]]
            fi
        fi
        for variant in original updated rival retargeted; do
            python make_lod.py "$dir" "$api" mesh "$variant" "$anchor"
            arg=mesh32
            if [[ $variant == original ]]; then arg=mesh; fi
            recover=0
            if [[ $mode == 2 && $variant == updated && $anchor != vb2 ]]; then recover=1; fi
            if [[ $variant == original || $variant == retargeted || $recover == 1 ]]; then
                dx11='mesh weights: 0.25 0.75'
                dx12='DRAWN (64,191,0)'
                vk='middle: 0 191 64 0'
            else
                dx11='mesh weights: 0.75 0.25'
                dx12='DRAWN (191,64,0)'
                vk='middle: 0 64 191 0'
            fi
            case $api in
                dx11)
                    if [[ ${MESH_BENCH:-0} == 1 && $arg == mesh32 ]]; then
                        arg=mesh-bench
                    fi
                    out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" "$arg") || { echo "$out"; exit 1; }
                    if [[ $arg == mesh-bench ]]; then
                        echo "$api auto_lod=$lod mode=$mode $variant $(grep 'mesh benchmark' <<< "$out")"
                        [[ $(grep 'mesh weights:' <<< "$out" | tail -n 1) == "$dx11" ]]
                        out=$(grep 'mesh weights:' <<< "$out" | head -n 12)
                    fi
                    ;;
                dx12) out=$(cd "$dir" && ./skin.exe "$arg" frames=12) ;;
                vk) out=$(cd "$dir" && ./harness.exe "--$arg" --frames 12) ;;
            esac
            frames=12
            if [[ $api == dx11 && $recover == 1 ]]; then
                echo "$api auto_lod=$lod mode=$mode $variant first recovered frame (1-based): $(grep 'mesh weights:' <<< "$out" | grep -Fm1 -n "$dx11" | cut -d: -f1)"
                frames=4
                out=$(grep 'mesh weights:' <<< "$out" | tail -n "$frames")
            fi
            if [[ $out != *"${!api}"* ]] || [[ $api == dx12 && $(grep -Fc "${!api}" <<< "$out") != 3 ]] ||
                    [[ $api == dx11 && $(grep -Fc "${!api}" <<< "$out") != "$frames" ]]; then
                echo "$api auto_lod=$lod $variant expected ${!api}: $out"
                exit 1
            fi
            if [[ $mode == 0 ]]; then
                [[ ! -d "$cache" ]]
            elif [[ $variant == original ]]; then
                files=("$cache"/*.bin)
                [[ ${#files[@]} == 1 && -s ${files[0]} ]]
                cp "${files[0]}" "$dir/reference"
            elif [[ $variant != retargeted ]]; then
                cmp "${files[0]}" "$dir/reference"
                grep -q 'Mesh references: 1 loaded, 0 incomplete buckets' "$dir/d3d11_log.txt"
                decision=miss
                if [[ $variant == updated && $anchor != vb2 ]]; then decision=unique; fi
                [[ $(grep -c 'Mesh streams: decoded' "$dir/d3d11_log.txt") == 1 ]]
                [[ $(grep -c "Mesh decision: $decision" "$dir/d3d11_log.txt") == 1 ]]
            fi
            echo "$api auto_lod=$lod mode=$mode $variant: ${!api}"
            if [[ $recover == 1 && $api == dx12 ]]; then
                out=$(cd "$dir" && ./skin.exe mesh32 overwrite_part frames=12)
                [[ $(grep -Fc 'DRAWN (191,64,0)' <<< "$out") == 3 ]]
            elif [[ $recover == 1 && $api == vk ]]; then
                out=$(cd "$dir" && ./harness.exe --mesh32 --mesh-overwrite --frames 12)
                [[ $out == *"middle: 0 64 191 0"* ]]
            fi
        done
        if [[ $mode != 0 && $api == dx11 ]]; then
            if [[ $mode == 2 && $anchor == vb2 ]]; then
                python make_lod.py "$dir" dx11 mesh descriptor vb2
                out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-descriptor)
                [[ $(grep 'mesh weights:' <<< "$out" | tail -n 4 | grep -Fc 'mesh weights: 0.25 0.75') == 4 ]]
            fi
            if [[ $anchor == ib ]]; then
                if [[ $mode == 2 ]]; then
                    python make_lod.py "$dir" dx11 mesh updated
                    out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-passes) || { echo "$out"; exit 1; }
                    [[ $(grep 'mesh weights:' <<< "$out" | tail -n 4 | grep -Fc 'mesh weights: 0.25 0.75') == 4 ]]
                    for case_name in multiple filter partial short rebound; do
                        python make_lod.py "$dir" dx11 mesh "$case_name"
                        out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh32)
                        if [[ $case_name == multiple ]]; then
                            [[ $(grep 'mesh weights:' <<< "$out" | tail -n 4 | grep -Fc 'mesh weights: 0.25 0.75') == 4 ]]
                        else
                            [[ $(grep -Fc 'mesh weights: 0.75 0.25' <<< "$out") == 12 ]]
                        fi
                    done
                    python make_lod.py "$dir" dx11 mesh updated
                    out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-so32)
                    [[ $(grep -Fc 'mesh weights: 0.75 0.25' <<< "$out") == 12 ]]
                    grep -q 'Mesh decision: miss' "$dir/d3d11_log.txt"
                    python make_lod.py "$dir" dx11 mesh original
                    (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-so --wait-for-reference > /dev/null)
                    python make_lod.py "$dir" dx11 mesh updated
                    out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-so32)
                    [[ $(grep 'mesh weights:' <<< "$out" | tail -n 4 | grep -Fc 'mesh weights: 0.25 0.75') == 4 ]]
                    [[ $(grep -c 'Mesh streams: decoded' "$dir/d3d11_log.txt") == 1 ]]
                    [[ $(grep -c 'Mesh decision: unique' "$dir/d3d11_log.txt") == 1 ]]
                fi
                python make_lod.py "$dir" dx11 mesh updated
                (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-ranges)
                [[ $(grep -c 'Mesh streams: decoded' "$dir/d3d11_log.txt") == 1 ]]
                [[ $(grep -c 'Mesh decision:' "$dir/d3d11_log.txt") == 2 ]]
                grep -q 'Mesh decision: unique, .*range=0+6' "$dir/d3d11_log.txt"
                grep -q 'Mesh decision: miss, .*range=6+6' "$dir/d3d11_log.txt"
                (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh-pressure > /dev/null)
                grep -q 'Mesh streams: decoded 65536 vertices' "$dir/d3d11_log.txt"
                if grep -q 'Mesh decision: unique' "$dir/d3d11_log.txt"; then exit 1; fi
                python make_lod.py "$dir" dx11 mesh original vb0
                (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh --wait-for-reference > /dev/null)
                python make_lod.py "$dir" dx11 mesh competing vb0
                out=$(cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh32)
                [[ $(grep -Fc 'mesh weights: 0.75 0.25' <<< "$out") == 12 ]]
                grep -q 'Mesh decision: blocked' "$dir/d3d11_log.txt"
            fi
            python make_lod.py "$dir" dx11 mesh original "$anchor"
            file="${files[0]}"
            head -c 80 "$dir/reference" > "$file"
            (cd "$dir" && ./context_state.exe "$(cygpath -aw "$dir")" mesh > /dev/null)
            [[ $(wc -c < "$file") == 80 ]]
            grep -q 'Mesh references: 0 loaded, 1 incomplete buckets' "$dir/d3d11_log.txt"
        fi
    done
done
