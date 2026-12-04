#!/bin/bash
# bench.sh [runs] [harness args]: the median recording and presenting times a
# frame of the harness without the DLL, with the one in ref and with the one
# in run, and run/ref. The three run at the same time and their timed frames
# take turns (../common/lockstep.h); runs (default 5) is how many times over.
# BENCH_FRAMES is the frames of a run (default 500, 100 of them warmup),
# BENCH_BLOCK the frames of a turn (default 4). BENCH_OVERLAP=0 waits for a
# run to end before the next starts up (default 1). The harness of bin goes
# into run and ref first when it differs from theirs.
cd "$(dirname "$0")"
runs=${1:-5}
shift
harness_args=("$@")
for dir in run ref; do
	for built in harness.exe harness.pdb; do
		[ -d $dir ] && [ -f bin/$built ] && { cmp -s bin/$built $dir/$built || cp bin/$built $dir/$built; }
	done
	rm -f $dir/bench_*
done
. ../common/bench.inc.sh
BENCH_EXTRA_NAME="ms presenting"
BENCH_OVERLAP=${BENCH_OVERLAP:-1}
lockstep_dir() {
	[ $1 = nodll ] && echo "$PWD/run" || echo "$PWD/$1"
}
lockstep_run() {
	local extra=
	[ $1 = nodll ] && extra=nodll
	cd "$(lockstep_dir $1)" && exec ./harness.exe frames=${BENCH_FRAMES:-500} warmup=100 $extra "${harness_args[@]}" \
		lockstep=$2 block=${BENCH_BLOCK:-4} times="$3"
}
lockstep_rounds $runs nodll ref run
