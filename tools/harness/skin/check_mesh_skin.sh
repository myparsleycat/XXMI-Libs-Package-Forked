#!/bin/bash
set -eu
cd "$(dirname "$0")"
dir=$(mktemp -d "$PWD/mesh-skin.XXXXXXXX")
trap 'rm -rf "$dir"' EXIT
bash setup.sh "$dir" "${1:-}" Rendering.mesh_fingerprints=1 Rendering.extended_rendering=1 Rendering.auto_lod=0
python make_mod.py "$dir/Mods/skin" 106
# Only the Blend override should invoke the part list.
grep -vi 'checktextureoverride = ib' ../dx12/case/Mods/harness.ini > "$dir/Mods/harness.ini"
cd "$dir"
run() {
    local image=$1
    shift
    ./skin.exe uv frames=48 "dump=$image.bmp" "$@" > "$image.log" 2>&1 || { cat "$image.log"; exit 1; }
    if grep -qiE 'debug layer (error|corruption)|failed to close' "$image.log" dx12_report.txt; then
        echo "D3D12 failure in $image"
        exit 1
    fi
}
run exact
run original nodll
if cmp -s exact.bmp original.bmp; then
    echo 'The reference override did not change the frame'
    exit 1
fi
run learn reorder_weights change_tangent
cmp original.bmp learn.bmp
python ../../common/make_ini.py d3dx.ini Rendering.mesh_fingerprints=2 Rendering.extended_rendering=1 Rendering.auto_lod=0 System.check_foreground_window=0 Hunting.dx12_dump_hashes=1 Rendering.dx12_debug_layer=1 Logging.log_level=info Logging.unbuffered=1
run recovered reorder_weights change_tangent
cmp exact.bmp recovered.bmp
run compact compact_indices repeat_skin
cmp exact.bmp compact.bmp
run changed compact_indices reorder_weights change_tangent
cmp exact.bmp changed.bmp
cat > Mods/conflict.ini <<'EOF'
[TextureOverrideConflict]
hash = 52a140fd
x100 = 1
EOF
run conflict compact_indices reorder_weights change_tangent
cmp original.bmp conflict.bmp
rm Mods/conflict.ini
run placed reorder_weights change_tangent placed_position
cmp exact.bmp placed.bmp
run alias reorder_weights change_tangent alias_position
cmp original.bmp alias.bmp
run capable reorder_weights change_tangent uav_position
cmp exact.bmp capable.bmp
run published reorder_weights change_tangent publish_position
cmp original.bmp published.bmp
run unbounded reorder_weights change_tangent rootbones
cmp original.bmp unbounded.bmp
run split reorder_weights change_tangent splitskin
cmp exact.bmp split.bmp
run overwritten reorder_weights change_tangent splitskin overwrite_part
cmp original.bmp overwritten.bmp
run queued reorder_weights change_tangent skinqueue
cmp exact.bmp queued.bmp
run different reorder_weights unused_landmarks
run untouched reorder_weights unused_landmarks nodll
cmp untouched.bmp different.bmp
run repeated reorder_weights change_tangent repeat_skin rotate
cmp exact.bmp repeated.bmp
run previous previous_uv
run fallback previous_uv nodll
if cmp -s previous.bmp fallback.bmp; then
    echo 'The previous-pose override did not change the frame'
    exit 1
fi
run motion previous_uv change_tangent reorder_weights
cmp previous.bmp motion.bmp
python ../make_mod.py Mods/skin 107
run position
cmp exact.bmp position.bmp
run moved change_tangent
cmp position.bmp moved.bmp
echo 'Compute skin recovery matches the exact override'
python ../../common/make_ini.py d3dx.ini Rendering.mesh_fingerprints=0 Rendering.extended_rendering=1 \
    Rendering.auto_lod=0 Rendering.analyse_fingerprints=1 Hunting.hunting=1 Hunting.analyse_frame=NO_VK_F24 \
    "Hunting.analyse_options=dump_ib dump_vb buf" System.check_foreground_window=0 Hunting.dx12_dump_hashes=1
mv Mods/skin/skin.ini hash.ini
run capture
for mode in 106 107; do
    python ../make_mod.py Mods/skin "$mode" FrameAnalysis/*/log.txt
    python ../../common/make_ini.py d3dx.ini Rendering.mesh_fingerprints=0 Rendering.extended_rendering=1 \
        Rendering.auto_lod=0 System.check_foreground_window=0 Hunting.dx12_dump_hashes=1 Rendering.dx12_debug_layer=1
    run direct reorder_weights change_tangent compact_indices splitskin
    cmp exact.bmp direct.bmp
    run direct_overwritten reorder_weights change_tangent compact_indices splitskin overwrite_part
    cmp original.bmp direct_overwritten.bmp
    run direct_queued reorder_weights change_tangent compact_indices skinqueue
    cmp exact.bmp direct_queued.bmp
    python ../../common/make_ini.py d3dx.ini Rendering.dx12_ray_tracing=2 Rendering.auto_lod=0 \
        System.check_foreground_window=0 Hunting.dx12_dump_hashes=1 Rendering.dx12_debug_layer=1
    run reflected visibility_rays visibility_table split_visibility multiple_rows twopass
    cmp exact.bmp reflected.bmp
    grep -q '^visibility square/bar: 0 1 then 1 0' reflected.log
    # Automatic tracking starts on the present following the first BLAS build.
    uav=uav_position
    if [ "$mode" = 106 ]; then
        run published_blend rays delayed_presents=1 publish_blend
        cmp original.bmp published_blend.bmp
        run local_root rays delayed_presents=1 uav_blend local_uav
        cmp original.bmp local_root.bmp
        uav=uav_blend
    fi
    run after_rays "$uav" warmup_rays rays delayed_presents=1 visibility_rays visibility_table split_visibility twopass
    cmp exact.bmp after_rays.bmp
    grep -q '^visibility square/bar: 0 1 then 1 0' after_rays.log
done
echo 'Compute skin selectors match the exact override'
