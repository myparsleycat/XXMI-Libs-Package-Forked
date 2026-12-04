# Sourced by the bench commands.
#
# lockstep_rounds <runs> <variant...> runs the variants as harness processes
# at the same time, their timed frames taking turns on one processor
# (lockstep.h), <runs> times over, and prints what lockstep.py makes of it.
# With BENCH_OVERLAP=1, run r+1 starts up while run r is timing; that holds
# the memory and video memory of two runs at once. The caller defines
#   lockstep_dir <variant>   the run folder of a variant
#   lockstep_run <variant> <lockstep argument> <times file>
#                            runs the harness of a variant in its folder with
#                            the arguments of the bench and those two, which
#                            it passes as the harness spells them
# BENCH_LABEL goes before every line, BENCH_EXTRA_NAME names the second number
# of the times files (lockstep.py --extra) when the harness writes one.
# Returns 1 when a run fails; the runs after it are not made.
# The variables here start with _ls_: the caller's functions see them, and
# they would hide the caller's own of the same name.

# _ls_start <run> [previous run still timing]
_ls_start() {
	local _ls_r=$1 _ls_n=0 _ls_v _ls_dir _ls_previous=
	[ -n "$2" ] && _ls_previous=:$_ls_ring-$2
	for _ls_v in $_ls_variants; do
		_ls_dir=$(lockstep_dir $_ls_v)
		rm -f "$_ls_dir/bench_${_ls_v}_$_ls_r.txt"
		lockstep_run $_ls_v $_ls_ring-$_ls_r:$_ls_n:$_ls_count$_ls_previous "$(cygpath -m "$_ls_dir/bench_${_ls_v}_$_ls_r.txt")" \
			> "$_ls_dir/bench_${_ls_v}_$_ls_r.out" 2>&1 &
		_ls_pids[$_ls_v:$_ls_r]=$!
		_ls_n=$((_ls_n + 1))
	done
}

_ls_end() {
	local _ls_r=$1 _ls_v _ls_dir _ls_status _ls_out _ls_load _ls_failed=0
	for _ls_v in $_ls_variants; do
		_ls_dir=$(lockstep_dir $_ls_v)
		wait ${_ls_pids[$_ls_v:$_ls_r]}
		_ls_status=$?
		_ls_out="$_ls_dir/bench_${_ls_v}_$_ls_r.out"
		if [ $_ls_status != 0 ]; then
			tail -5 "$_ls_out" >&2
			echo "${BENCH_LABEL}$_ls_v: run $_ls_r failed (exit code $_ls_status)" >&2
			_ls_failed=1
		fi
		_ls_load=$(sed -n 's/^other processes: \([0-9]*\)%.*/\1/p' "$_ls_out")
		_ls_results+=($_ls_v $_ls_r "$(cygpath -m "$_ls_dir/bench_${_ls_v}_$_ls_r.txt")" "${_ls_load:-?}")
	done
	return $_ls_failed
}

lockstep_rounds() {
	local _ls_runs=$1 _ls_r _ls_v _ls_failed=0
	if ! [[ $_ls_runs =~ ^[1-9][0-9]*$ ]]; then
		printf '%s: expected a positive run count, got %s\n' "lockstep" "$_ls_runs" >&2
		return 1
	fi
	shift
	local _ls_variants="$*" _ls_count=$# _ls_ring=$$-$RANDOM
	local -A _ls_pids=()
	local _ls_results=() _ls_extra=()
	# For the files that tell a ring has ended (lockstep.h)
	local _ls_markers
	_ls_markers=$(mktemp -d) || return 1
	local -x XH_LOCKSTEP_DIR
	XH_LOCKSTEP_DIR=$(cygpath -m "$_ls_markers")
	_ls_start 1
	for _ls_r in $(seq $_ls_runs); do
		[ $_ls_r -lt $_ls_runs ] && [ "$BENCH_OVERLAP" = 1 ] && _ls_start $((_ls_r + 1)) $_ls_r
		if ! _ls_end $_ls_r; then
			_ls_failed=1
			# The next run would wait for this one to end
			if [ $_ls_r -lt $_ls_runs ] && [ "$BENCH_OVERLAP" = 1 ]; then
				for _ls_v in $_ls_variants; do
					kill ${_ls_pids[$_ls_v:$((_ls_r + 1))]} 2> /dev/null
					wait ${_ls_pids[$_ls_v:$((_ls_r + 1))]} 2> /dev/null
				done
			fi
			break
		fi
		[ $_ls_r -lt $_ls_runs ] && [ "$BENCH_OVERLAP" != 1 ] && _ls_start $((_ls_r + 1))
	done
	[ -n "$BENCH_EXTRA_NAME" ] && _ls_extra=(--extra "$BENCH_EXTRA_NAME")
	python "$(dirname "${BASH_SOURCE[0]}")/lockstep.py" "${_ls_extra[@]}" "$BENCH_LABEL" "${_ls_results[@]}" || _ls_failed=1
	rm -f "$_ls_markers"/*.done
	rmdir "$_ls_markers"
	return $_ls_failed
}
