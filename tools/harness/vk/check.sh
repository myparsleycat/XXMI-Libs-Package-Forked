#!/bin/bash
# check.sh [tests] [postdraw] [fg] [upload] [lowmip] [filter] [bind2] [resetsets] [submits] [video]: the checks of the Vulkan side, in the
# run folder setup.sh makes (default: all). Exits with 1 when one fails.
#   tests  every case/tests/test_*.ini and bench_*.ini drawn with the DLL of run
#          and with that of ref (setup.sh ref <older d3d11.dll>): the pixels
#          and the checksum of the picture have to be the same
#   postdraw replaces a skipped draw from a post command list. The picture,
#          including a following game draw (--tail), must match test_plain.
#          If a post draw fails after a valid pre draw, the picture must match
#          a run without the DLL.
#   fg     the fg_*.ini with 1 and 5 generated presents, also on an overlay thread
#          and with a frame drawn by 6 submissions, and both with an overlay
#          of 3 draws, more than one submission of the frame has, also with
#          only the last submission signalling a semaphore: the triangle of
#          the mod has to be there at the end, which a corner pixel unlike
#          that of a run without the DLL tells
#   upload test_plain with the indices copied from a staging buffer into
#          memory that is not mapped (no --pool), as a game does without
#          resizable BAR, also with --upload late, unmapped and discard: the
#          pixels have to be those of --pool; with --upload fill, srcfill and
#          lastfill those of a run without the DLL, as the indices the mod is
#          for are gone
#   lowmip lowmip_texhash with the texture copied from the second level of one
#          with two (--lowmip), whose hash the ini has, also 2x1 from 4x1
#          (--wide): with
#          track_texture_updates = 1 and match_lower_mip_textures = 1 the
#          pixels have to be those of test_texhash, which matches the texture
#          itself; with either at 0 those of the texture not replaced
#   filter filter_restore (snapshot, ps-t0 and a ps-t[Filter] line, restore)
#          and filter_identity (@FilterTest) have to show the game's texture
#          as filter_base does; filter_leak, which binds the mod's texture,
#          has to differ from it
#   bind2  test_plain with --tail (a draw of 3 indices after the one the mod
#          replaces, which has to find the game's buffers bound again),
#          the mesh bound with vkCmdBindVertexBuffers2EXT (--vb2) and also
#          vkCmdBindIndexBuffer2KHR (--bind2): the pixels have to be those of
#          vkCmdBindVertexBuffers and vkCmdBindIndexBuffer. Needs Vulkan
#          1.3, VK_EXT_extended_dynamic_state and VK_KHR_maintenance5, and
#          fails naming what the device lacks
#   resetsets test_texture and test_cb_ranges, whose mods read the texture
#          and the buffers of the game's descriptor sets, with the descriptor
#          pool reset and its sets allocated and written again every frame,
#          with 64 more (--reset-sets 64): the pixels have to be those of sets
#          allocated once and unlike those of a run without the DLL
#   submits test_gpuvb, a mesh from a vertex buffer a compute shader of the mod
#          wrote, drawn by 2 submissions that are both recorded before the
#          first is submitted (--record-ahead): the pixels have to be those of
#          2 submissions recorded one after the other and unlike those of a
#          run without the DLL, and the second submission has to be counted as
#          reading a copy handed to the D3D12 device before it. How often it
#          had to wait for that copy depends on the GPU and is only printed.
#   video  filter_leak with its texture a type = Video one (../video/case/frames.mp4,
#          frame_number clock without loop) has to show what a DDS of the colour
#          of the video's last frame shows, and that has to differ from the
#          picture of a DDS of the first frame's colour
here="$(cd "$(dirname "$0")" && pwd)"
cd "$here/run" 2>/dev/null || { echo "no run folder: run setup.sh first"; exit 1; }
ok=1

# tests keeps the DLL of run as d3d11.dll.new while ref's is in place. A check
# stopped then gets it back at its exit or, killed outright, at the next start;
# else the next one would compare ref with itself.
restore_dll() {
	[ ! -f d3d11.dll.new ] || mv -f d3d11.dll.new d3d11.dll
}
restore_dll || { echo "cannot put d3d11.dll.new back as d3d11.dll"; exit 1; }
trap restore_dll EXIT
trap 'exit 1' INT TERM HUP

harness() {
	./harness.exe --frames "${CHECK_FRAMES:-60}" --min-seconds "${CHECK_SECONDS:-0.5}" "$@"
}

picture() {
	# the lines of a run that tell its picture, and its exit code
	local out status
	out=$(harness "$@" 2>&1); status=$?
	echo "$out" | grep "^middle\|^corner\|^picture checksum\|^FAILED" | tr '\n' ' '
	echo "exit $status"
}

run_tests() {
	[ -f ../ref/d3d11.dll ] || { echo "tests: FAILED, no ref folder: setup.sh ref <older d3d11.dll>"; ok=0; return; }
	mv d3d11.dll d3d11.dll.new || { echo "tests: FAILED, cannot set the DLL of run aside"; ok=0; return; }
	local ini name want got args
	for ini in ../case/tests/test_*.ini ../case/tests/bench_*.ini; do
		[ -f "$ini" ] || { echo "tests: FAILED, no test inis in case/tests"; ok=0; break; }
		name=$(basename "$ini" .ini)
		args=(--pool)
		if [[ "$name" = test_srv_ranges || "$name" = test_srv_retained ]]; then
			args+=(--bonetick --frames 100 --min-seconds 0)
		elif [[ "$name" = test_texwrite ]]; then
			# The compute shader must keep writing the texture as its descriptor heap recycles.
			args+=(--draws 64)
		fi
		cp "$ini" Mods/test.ini
		cp ../ref/d3d11.dll d3d11.dll || { echo "tests: FAILED, cannot put the DLL of ref in place"; ok=0; break; }
		want=$(picture "${args[@]}")
		if [ -f "../case/tests/$name.want" ] && ! echo "$want" | grep -Eqf "../case/tests/$name.want"; then
			echo "FAILED $name: reference does not match $name.want: $want"
			ok=0
		fi
		cp d3d11.dll.new d3d11.dll || { echo "tests: FAILED, cannot put the DLL of run back"; ok=0; break; }
		got=$(picture "${args[@]}")
		if [ "$want" = "$got" ] && echo "$got" | grep -q "^middle.*checksum.*exit 0$" &&! echo "$got" | grep -q FAILED; then
			echo "same  $name: $got"
		else
			echo "DIFF  $name: ref [$want] new [$got]"
			ok=0
		fi
	done
	restore_dll || { echo "tests: FAILED, cannot put d3d11.dll.new back as d3d11.dll"; ok=0; }
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_postdraw() {
	local want got original
	cp ../case/tests/test_plain.ini Mods/test.ini || { ok=0; return; }
	want=$(picture --pool --tail)
	original=$(picture --pool --tail --nodll)
	cp ../case/tests/post_draw.ini Mods/test.ini || { ok=0; return; }
	got=$(picture --pool --tail)
	if [ "$want" = "$got" ] && [ "$got" != "$original" ] && echo "$got" | grep -q "^middle.*exit 0$"; then
		echo "same  postdraw: $got"
	else
		echo "DIFF  postdraw: want [$want] got [$got] without the DLL [$original]"
		ok=0
	fi
	cp ../case/tests/post_draw_fallback.ini Mods/test.ini || { ok=0; return; }
	got=$(picture --pool --tail)
	if [ "$got" = "$original" ] && echo "$got" | grep -q "^middle.*exit 0$"; then
		echo "same  postdraw fallback: $got"
	else
		echo "DIFF  postdraw fallback: want original [$original] got [$got]"
		ok=0
	fi
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_fg() {
	local ini name variant background got out status
	background=$(harness --pool --generated 1 --nodll 2>&1) && background=$(echo "$background" | sed -n 's/^corner: //p') || background=
	[ -n "$background" ] || { echo "fg: FAILED, no picture without the DLL"; ok=0; return; }
	for ini in ../case/tests/fg_*.ini; do
		name=$(basename "$ini" .ini)
		cp "$ini" Mods/test.ini
		for variant in 1 5 "5 --overlay" "1 --submits 6" "5 --submits 6" "5 --overlay --overlay-draws 3 --submits 6" \
			"5 --overlay --overlay-draws 3 --submits 6 --unsignalled-parts"; do
			out=$(harness --pool --generated $variant 2>&1); status=$?
			got=$(echo "$out" | sed -n 's/^corner: //p')
			if [ $status = 0 ] && [ -n "$got" ] && [ "$got" != "$background" ]; then
				echo "kept  $name (--generated $variant): corner $got"
			else
				echo "LOST  $name (--generated $variant): exit $status, corner ${got:-not reported}, without the DLL $background"
				ok=0
			fi
		done
	done
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_upload() {
	local want got how pooled
	cp ../case/tests/test_plain.ini Mods/test.ini
	pooled=$(picture --pool | sed 's/picture checksum [0-9a-f]* //')
	for how in plain late unmapped discard fill srcfill lastfill; do
		local args=()
		[ $how = plain ] || args=(--upload $how)
		if [ $how = fill ] || [ $how = srcfill ] || [ $how = lastfill ]; then
			want=$(picture "${args[@]}" --nodll | sed 's/picture checksum [0-9a-f]* //')
		else
			want=$pooled
		fi
		got=$(picture "${args[@]}" | sed 's/picture checksum [0-9a-f]* //')
		if [ "$want" = "$got" ] && echo "$got" | grep -q "^middle.*exit 0$"; then
			echo "same  upload $how: $got"
		else
			echo "DIFF  upload $how: want [$want] got [$got]"
			ok=0
		fi
	done
	cp ../case/tests/test_texture.ini Mods/test.ini
}

lowmip_at() {
	# the picture of lowmip_texhash with track_texture_updates = $1 and
	# match_lower_mip_textures = $2, with the further harness arguments
	local track=$1 match=$2
	shift 2
	cp d3dx.ini d3dx.ini.keep
	sed -i "s/^track_texture_updates *=.*/track_texture_updates = $track/; s/^match_lower_mip_textures *=.*/match_lower_mip_textures = $match/" d3dx.ini
	picture --pool --lowmip "$@" | sed 's/picture checksum [0-9a-f]* //'
	mv d3dx.ini.keep d3dx.ini
}

run_lowmip() {
	local replaced kept got want settings shape
	grep -q "^match_lower_mip_textures *=" d3dx.ini || { echo "lowmip: FAILED, d3dx.ini has no match_lower_mip_textures: run setup.sh again"; ok=0; return; }
	cp ../case/tests/test_texhash.ini Mods/test.ini
	replaced=$(picture --pool | sed 's/picture checksum [0-9a-f]* //')
	for shape in "" --wide; do
		cp ../case/tests/test_texhash.ini Mods/test.ini
		# Its hash is that of the texture of a run without --lowmip
		kept=$(picture --pool --lowmip $shape | sed 's/picture checksum [0-9a-f]* //')
		cp ../case/tests/lowmip_texhash.ini Mods/test.ini
		if [ "$replaced" = "$kept" ] || ! echo "$replaced" | grep -q "^middle.*exit 0$"; then
			echo "lowmip$shape: FAILED, no difference to tell: replaced [$replaced] kept [$kept]"; ok=0
			continue
		fi
		for settings in "1 1 replaced" "1 0 kept" "0 1 kept"; do
			set -- $settings
			got=$(lowmip_at $1 $2 $shape)
			[ $3 = replaced ] && want=$replaced || want=$kept
			if [ "$got" = "$want" ]; then
				echo "same  lowmip$shape track_texture_updates=$1 match_lower_mip_textures=$2: $3"
			else
				echo "DIFF  lowmip$shape track_texture_updates=$1 match_lower_mip_textures=$2: want $3 [$want], got [$got]"
				ok=0
			fi
		done
	done
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_filter() {
	local base leak got name
	cp ../case/tests/filter_base.ini Mods/test.ini
	base=$(picture --pool)
	cp ../case/tests/filter_leak.ini Mods/test.ini
	leak=$(picture --pool)
	if [ "$base" = "$leak" ] || ! echo "$base" | grep -q "^middle.*exit 0$"; then
		echo "filter: FAILED, no difference to tell: base [$base] leak [$leak]"; ok=0
	else
		sed -e 's/match_dhash = 1042084108210420/match_dhash = ffffffffffffffff/' \
		    -e 's/^    ps-t0 = ResourceTex$/    if ps-t0->HammingDistance(FilterTest) == 0\n        ps-t[FilterTest] = ref ResourceTex\n    endif/' \
		    ../case/tests/filter_leak.ini > Mods/test.ini
		got=$(picture --pool)
		if [ "$got" = "$leak" ]; then
			echo "filter: OK (matched the white game texture)"
		else
			echo "filter: FAILED, white texture: want [$leak], got [$got]"; ok=0
		fi
		cp d3dx.ini d3dx.ini.dhash || { ok=0; return; }
		sed -i '/^\[Rendering\]/a dhash_allow_rehash = 1' d3dx.ini
		for fixture in bc5-tiles bc5-mip bc7-mip bc5-refresh bc5-discard bc5-inline bc5-submit2 bc5-khr-instance bc5-block-copy bc5-mip-order; do
			[ "$fixture" = bc5-mip-order ] && sed -i '/^\[Rendering\]/a dhash_mip_size = 4' d3dx.ini
			local digest=3c3c3c3c3c3c3c3c
			[ "$fixture" = bc7-mip ] && digest=000700010000ffff
			case "$fixture" in bc5-tiles|bc5-refresh|bc5-inline) digest=000000000000ffff ;; esac
			sed -e "s/match_dhash = 1042084108210420/match_dhash = $digest/" \
			    -e 's/^    ps-t0 = ResourceTex$/    if ps-t0->HammingDistance(FilterTest) == 0\n        ps-t[FilterTest] = ref ResourceTex\n    endif/' \
			    ../case/tests/filter_leak.ini > Mods/test.ini
			got=$(picture --pool "--$fixture")
			cp ../case/tests/filter_base.ini Mods/test.ini
			local original=$(picture --pool "--$fixture")
			if [ "$got" = "$leak" ] && [ "$original" != "$leak" ]; then
				echo "filter: OK ($fixture)"
			else
				echo "filter: FAILED, $fixture original [$original], want [$leak], got [$got]"; ok=0
			fi
		done
		sed 's/^    ps-t0 = ResourceTex$/    if ps-t0->HammingDistance(FilterTest) == -1\n        ps-t0 = ResourceTex\n    endif/' \
			../case/tests/filter_leak.ini > Mods/test.ini
		for fixture in bc5-discard-mip bc5-partial bc5-stage; do
			got=$(picture --pool "--$fixture")
			if [ "$got" = "$leak" ]; then
				echo "filter: OK ($fixture has unknown distance)"
			else
				echo "filter: FAILED, $fixture: want [$leak], got [$got]"; ok=0
			fi
		done
		mv d3dx.ini.dhash d3dx.ini
		for name in filter_restore filter_identity; do
			cp ../case/tests/$name.ini Mods/test.ini
			got=$(picture --pool)
			if [ "$got" = "$base" ]; then
				echo "same  $name: the game's texture"
			else
				echo "DIFF  $name: want [$base], got [$got]"
				ok=0
			fi
		done
	fi
	cp ../case/tests/test_texture.ini Mods/test.ini
}

video_ini() {
	# video_ini <lines>: filter_leak.ini with those lines in [ResourceTex]
	python -I - ../case/tests/filter_leak.ini Mods/test.ini "$1" <<'EOF'
import sys
source, target, body = sys.argv[1:]
text = open(source, encoding="utf-8").read()
old = "[ResourceTex]\nfilename = tex_rgba.dds\n"
assert old in text
open(target, "w", encoding="utf-8").write(text.replace(old, "[ResourceTex]\n" + body))
EOF
}

run_video() {
	local video last first
	if ! cp ../../video/case/frames.mp4 Mods/ || ! python -I ../../dx12/check_video.py dds Mods; then
		echo "video: FAILED, the files could not be made"; ok=0; return
	fi
	video_ini $'type = Video\nfilename = frames.mp4\nclock = frame_number\nloop = 0\nsync = 1\ncolor_space = Linear\n' && video=$(picture --pool)
	video_ini $'filename = video-last.dds\n' && last=$(picture --pool)
	video_ini $'filename = video-first.dds\n' && first=$(picture --pool)
	rm -f Mods/frames.mp4 Mods/video-last.dds Mods/video-first.dds
	if [ "$last" = "$first" ] || ! echo "$last" | grep -q "^middle.*exit 0$"; then
		echo "video: FAILED, no difference to tell: last [$last] first [$first]"; ok=0
	elif [ "$video" = "$last" ]; then
		echo "same  video: the last frame's colour"
	else
		echo "DIFF  video: want [$last], got [$video]"; ok=0
	fi
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_bind2() {
	local want got how
	cp ../case/tests/test_plain.ini Mods/test.ini
	want=$(picture --tail)
	for how in --vb2 --bind2; do
		got=$(picture --tail $how)
		if echo "$got" | grep -q "FAILED the device lacks"; then
			echo "bind2: FAILED, $(echo "$got" | grep -o "the device lacks [^ ]*")"
			ok=0
			break
		elif [ "$want" = "$got" ] && echo "$got" | grep -q "^middle.*exit 0$"; then
			echo "same  bind2 $how: $got"
		else
			echo "DIFF  bind2 $how: want [$want] got [$got]"
			ok=0
		fi
	done
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_resetsets() {
	local name background want got
	for name in test_texture test_cb_ranges; do
		cp ../case/tests/$name.ini Mods/test.ini
		background=$(picture --nodll)
		want=$(picture)
		got=$(picture --reset-sets 64)
		if [ "$want" = "$got" ] && [ "$got" != "$background" ] && echo "$got" | grep -q "^middle.*exit 0$"; then
			echo "same  resetsets $name --reset-sets 64: $got"
		else
			echo "DIFF  resetsets $name --reset-sets 64: want [$want] got [$got] without the DLL [$background]"
			ok=0
		fi
	done
	cp ../case/tests/test_texture.ini Mods/test.ini
}

run_submits() {
	local background want got counts after waited
	cp ../case/tests/test_gpuvb.ini Mods/test.ini
	# The counts are logged every 300 frames
	background=$(CHECK_FRAMES=310 picture --pool --submits 2 --nodll)
	want=$(CHECK_FRAMES=310 picture --pool --submits 2)
	got=$(CHECK_FRAMES=310 picture --pool --submits 2 --record-ahead)
	counts=$(sed -n 's/.*D3D12 device before them: \([0-9]*\), \([0-9]*\) of them waited.*/\1 \2/p' d3d11_log.txt |
		awk '{a += $1; w += $2} END {print a + 0, w + 0}')
	after=${counts% *}
	waited=${counts#* }
	if [ "$want" = "$got" ] && [ "$got" != "$background" ] && echo "$got" | grep -q "^middle.*exit 0$" && [ "$after" -gt 0 ]; then
		echo "same  submits --record-ahead: $got, read earlier copies $after times, waited for them $waited times"
	else
		echo "DIFF  submits --record-ahead: want [$want] got [$got] without the DLL [$background], read earlier copies $after times"
		ok=0
	fi
	cp ../case/tests/test_texture.ini Mods/test.ini
}

for what in ${@:-tests postdraw fg upload lowmip filter bind2 resetsets submits}; do
	case $what in
	tests) run_tests ;;
	postdraw) run_postdraw ;;
	fg) run_fg ;;
	upload) run_upload ;;
	lowmip) run_lowmip ;;
	filter) run_filter ;;
	bind2) run_bind2 ;;
	resetsets) run_resetsets ;;
	submits) run_submits ;;
	video) run_video ;;
	*) sed -n '2,20p' "$0"; exit 1 ;;
	esac
done
[ $ok = 1 ] && echo "CHECK OK" || { echo "CHECK FAILED"; exit 1; }
