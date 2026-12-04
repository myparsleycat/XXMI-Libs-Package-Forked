"""The result of a lockstep bench (lockstep.h).

    lockstep.py [--extra <name>] <label> <variant> <run> <times file> <other processes %> ...

Each times file has a line per timed frame: its block and its time in ms.
With --extra, the lines have a third number, whose median is printed after
the time, followed by its name.
The first frame of a block starts after the other variants' blocks have
replaced what was in the processor's caches and is left out; a block's time
is the median of its other frames.

Prints, per variant, the median block time (the median over runs when there
are several), and for every variant other than ref and nodll the median over
the blocks of its block time divided by ref's time of the same block, per run
and the median over runs. A process can be a few percent faster or slower
than another with the same DLL for all of its life, so only separate runs,
which are new processes, show how far a ratio can be trusted.
"""
import sys
from collections import defaultdict
from statistics import StatisticsError, median


def median_or_none(values):
    try:
        return median(values)
    except StatisticsError:
        return None


def read_blocks(path, column):
    frames = defaultdict(list)
    with open(path) as f:
        for line in f:
            fields = line.split()
            frames[int(fields[0])].append(float(fields[column]))
    return {block: median(times[1:]) for block, times in frames.items() if len(times) > 1}


def text(value, digits):
    return '-' if value is None else '%.*f' % (digits, value)


def main():
    args = sys.argv[1:]
    extra_name = None
    if args[:1] == ['--extra'] and len(args) > 1:
        extra_name, args = args[1], args[2:]
    if len(args) < 5 or (len(args) - 1) % 4:
        sys.exit(__doc__)
    label, args = args[0], args[1:]
    variants, runs = [], []
    blocks, extras = {}, {}
    loads = defaultdict(list)
    for at in range(0, len(args), 4):
        variant, run, path, load = args[at:at + 4]
        if variant not in variants:
            variants.append(variant)
        if run not in runs:
            runs.append(run)
        try:
            blocks[variant, run] = read_blocks(path, 1)
            extras[variant, run] = read_blocks(path, 2) if extra_name else {}
        except (OSError, ValueError, IndexError):
            blocks[variant, run] = extras[variant, run] = {}
        loads[variant].append(load + '%')
    failed = False

    for variant in variants:
        per_run = [median_or_none(blocks.get((variant, run), {}).values()) for run in runs]
        failed |= None in per_run
        line = '%s%s: %s ms' % (label, variant, text(median_or_none([v for v in per_run if v is not None]), 4))
        if extra_name:
            extra = [median_or_none(extras.get((variant, run), {}).values()) for run in runs]
            line += ', %s %s' % (text(median_or_none([v for v in extra if v is not None]), 3), extra_name)
        line += '   ('
        if len(runs) > 1:
            line += 'runs: %s; ' % ' '.join(text(v, 4) for v in per_run)
        print(line + 'other processes: %s)' % ' '.join(loads[variant]))

    if 'ref' in variants:
        for variant in variants:
            if variant in ('ref', 'nodll'):
                continue
            per_run = []
            for run in runs:
                ref, own = blocks.get(('ref', run), {}), blocks.get((variant, run), {})
                if not ref or own.keys() != ref.keys() or any(time <= 0 for time in ref.values()):
                    failed = True
                    per_run.append(None)
                    continue
                per_run.append(median(own[b] / ref[b] for b in own))
            line = '%s%s/ref: %s' % (label, variant, text(median_or_none([v for v in per_run if v is not None]), 3))
            if len(runs) > 1:
                line += '   (runs: %s)' % ' '.join(text(v, 3) for v in per_run)
            print(line)
    sys.exit(1 if failed else 0)


main()
