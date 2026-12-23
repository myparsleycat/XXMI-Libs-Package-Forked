"""Offline DDS comparison. Run build.bat first. Requires Python 3.12+ and NumPy 2."""
import argparse
from collections import Counter, defaultdict
from pathlib import Path
import struct
import subprocess

import numpy as np


HERE = Path(__file__).resolve().parent
SIZES = (256, 128, 64)
GRIDS = (8, 16, 32)
DDSD_DEPTH = 0x800000
DDSCAPS2_CUBEMAP_MASK = 0xfe00
DDSCAPS2_VOLUME = 0x200000
SAMPLE = np.dtype([("dhash", "<u8"), ("v1", "u1", 64), ("grid", "<f4", (sum(s*s for s in GRIDS), 4))])


def corpus(directory):
    groups = defaultdict(dict)
    totals = Counter()
    for root, dirs, files in directory.walk():
        dirs[:] = sorted(d for d in dirs if not (root/d).is_junction() and not (root/d).is_symlink())
        for name in sorted(files):
            if not name.lower().endswith(".dds"):
                continue
            path = root/name
            if path.is_symlink():
                continue
            with path.open("rb") as file:
                header = file.read(148)
                if len(header) < 128 or header[:4] != b"DDS ":
                    continue
                flags, height, width, _, depth, levels = struct.unpack_from("<6I", header, 8)
                caps2, = struct.unpack_from("<I", header, 112)
                totals["DDS"] += 1
                totals["single"] += levels <= 1
                if (height != width or width < 256 or width & (width - 1)
                        or levels < width.bit_length() - 4 or depth > 1 or flags & DDSD_DEPTH
                        or caps2 & (DDSCAPS2_CUBEMAP_MASK | DDSCAPS2_VOLUME)):
                    continue
                fourcc = header[84:88]
                if fourcc == b"DX10" and len(header) == 148:
                    fmt, dimension, flags, layers = struct.unpack_from("<4I", header, 128)
                    if dimension != 3 or layers != 1 or flags & 4 or fmt not in (83, 98, 99):
                        continue
                    offset = 148
                elif fourcc in (b"BC5U", b"ATI2"):
                    fmt, offset = 83, 128
                else:
                    continue
                # Each 4x4 BC5/BC7 block is 16 bytes, with no padding in these DDS files.
                file.seek(offset + (width**2 - 256**2)*4//3)
                data = [file.read(side**2) for side in (*SIZES, 32, 16)]
                if len(data[-1]) == 16**2:
                    groups[fmt].setdefault(data[0], data[1:])
    print(directory, dict(totals), flush=True)
    return groups


def sample(worker, fmt, side, data):
    worker.stdin.write(struct.pack("<II", fmt, side) + data)
    worker.stdin.flush()
    return np.frombuffer(worker.stdout.read(SAMPLE.itemsize), SAMPLE, 1)[0]


def features(records):
    yield "dHash", records["dhash"]
    yield "v1", records["v1"].astype(np.int16)
    n = len(records)
    start = 0
    for side in GRIDS:
        pixels = records["grid"][:, :, start:start+side**2].reshape(n, 3, side, side, 4)
        start += side**2
        for cells in (2, 4, 8):
            block = side // cells
            means = pixels.reshape(n, 3, cells, block, cells, block, 4).mean((3, 5))
            values = np.floor(means.reshape(n, 3, -1)*255 + 0.5).astype(np.int16)
            if cells == 4 and side == 16:
                delta = np.abs(values - records["v1"])
                print("v1 vs NumPy, max byte error", delta.max(), "differing bytes", np.count_nonzero(delta))
            else:
                yield f"grid{side}/{cells}", values
        if side == 16:
            avg = pixels.mean((2, 3))
            mad = np.abs(pixels - avg[:, :, None, None, :]).mean((2, 3))
            yield "mean+MAD", np.floor(np.concatenate([avg, mad], -1)*255 + 0.5).astype(np.int16)
            basis = np.cos(np.arange(8)[:, None]*np.pi*(np.arange(side)+.5)/side)
            coef = (basis @ pixels.mean(-1, dtype=np.float64) @ basis.T).reshape(n, 3, 64)
            coef[:, :, 0] = 0
            bits = coef > np.median(coef, axis=-1, keepdims=True)
            yield "DCT64", np.packbits(bits, axis=-1).view(np.uint64)[:, :, 0]


def distances(name, a, b):
    if a.ndim == 1:
        d = np.bitwise_count(a[:, None] ^ b[None, :]).astype(np.int32)
        if name == "dHash":
            d[(a[:, None] == 0) != (b[None, :] == 0)] = 64
        return d
    d = np.empty((len(a), len(b)), np.int32)
    for i in range(0, len(a), 32):
        d[i:i+32] = np.abs(a[i:i+32, None] - b[None, :]).sum(-1, dtype=np.int32)
    return d


def evaluate(group, fmt, records, ranks, trials):
    n = len(records)
    rng = np.random.default_rng(1337+n)
    rows = np.arange(n)[:, None, None]
    keys = rng.random((n, 64, n), dtype=np.float32)
    np.put_along_axis(keys, np.broadcast_to(rows, (n, 64, 1)), 2, axis=2)
    order = keys.argsort(axis=2)[:, :, :-1]
    flat = records["v1"][:, 0].reshape(n, 16, 4)
    print(group, fmt, "unique", n)
    for name, data in features(records):
        separation = distances(name, data[:, 0], data[:, 0])
        np.fill_diagonal(separation, 10**8)
        for j, size in enumerate(SIZES[1:], 1):
            d = distances(name, data[:, 0], data[:, j])
            own = d.diagonal().copy()
            np.fill_diagonal(d, 10**8)
            other = d.min(axis=1)
            counts = np.array([(own < other).sum(), (own == other).sum(), (own > other).sum()])
            ranks[name, size] += counts
            if name in ("v1", "dHash"):
                print(name, size, "unique/tie/wrong", counts, "self, nearest other p10/50/90",
                      np.percentile([own, other], [10, 50, 90], axis=1).T.tolist())
                for label, mask in (("flat", np.ptp(flat, axis=1).max(1) <= 2),
                                    ("near", separation.min(axis=1) <= np.percentile(separation.min(axis=1), 10))):
                    print(label, mask.sum(), "unique", (own[mask] < other[mask]).sum())
            if n < 10:
                continue
            absent = d[rows, order[:, :, :8]]
            target = np.broadcast_to(own[:, None], (n, 64))
            present = np.concatenate([target[:, :, None], absent[:, :, :7]], axis=2)
            held_out = separation[rows, order[:, :, 8:]]
            trials[group, fmt, name, size] = np.stack([
                target, *np.sort(present, axis=2)[:, :, :2].transpose(2, 0, 1),
                *np.sort(absent, axis=2)[:, :, :2].transpose(2, 0, 1),
                held_out[:, :, :16].min(2), held_out.min(2),
                np.broadcast_to((np.ptp(flat, axis=1).max(1) <= 2)[:, None], target.shape)
            ]).reshape(8, -1)


def validate(trials, train, test):
    print("calibrate on", train, "test on", test)
    for name, size in sorted({(k, s) for _, _, k, s in trials}):
        thresholds = {}
        for fmt in sorted({fmt for _, fmt, _, _ in trials}):
            if (train, fmt, name, 128) not in trials or (test, fmt, name, size) not in trials:
                continue
            _, _, _, a, b, _, _, _ = trials[train, fmt, name, 128]
            # Inclusive cap with at most 1% false accepts in the training split.
            thresholds[fmt] = int(np.sort(np.where(2*a < b, a, 10**8))[len(a)//100]) - 1
        if not thresholds:
            continue
        policies = ["cap"]
        if name == "v1":
            policies += ["default", "16 references", "all held-out"]
        if name == "dHash":
            policies += ["legacy"]
        for policy in policies:
            totals = np.zeros(5, dtype=np.int64)
            for fmt, limit in thresholds.items():
                good, best, second, a, b, few, rest, flat = trials[test, fmt, name, size]
                if policy == "legacy":
                    accept, false = best <= 16, a <= 16
                else:
                    if policy == "default":
                        limit = np.where(flat, 0, 64)
                    gap = {"cap": 10**8, "default": 10**8, "16 references": few, "all held-out": rest}[policy]
                    accept = (best <= limit) & (2*best < second) & (2*best < gap)
                    false = (a <= limit) & (2*a < b) & (2*a < gap)
                correct = (good == best) & (best < second)
                totals += [len(a), (accept & correct).sum(), (accept & ~correct).sum(), (~accept).sum(), false.sum()]
            print(name, size, policy, {"legacy": 16, "default": "0/64"}.get(policy, thresholds), "n", totals[0],
                  "correct/wrong/reject/absent-accepted %", np.round(100*totals[1:]/totals[0], 3))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("directories", nargs="+", type=Path)
    parser.add_argument("--hardware", action="store_true")
    args = parser.parse_args()
    command = [HERE/"bin/sample.exe"]
    if args.hardware:
        command.append("--hardware")
    ranks, trials = Counter(), {}
    with subprocess.Popen(command, cwd=HERE, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as worker:
        for index, directory in enumerate(args.directories):
            for fmt, items in sorted(corpus(directory).items()):
                tails = Counter(v[-1] for v in items.values())
                print("shared 16px tail groups", sum(c > 1 for c in tails.values()))
                if len(items) < 2:
                    continue
                records = np.empty((len(items), 3), SAMPLE)
                changed = 0
                for i, (a, (b, c, _, _)) in enumerate(items.items()):
                    for j, raw in enumerate((a, b, c)):
                        records[i, j] = sample(worker, fmt, SIZES[j], raw)
                    if fmt in (98, 99):
                        changed += sample(worker, 197-fmt, 256, a)["dhash"] != records[i, 0]["dhash"]
                if fmt != 83:
                    print("UNORM vs sRGB differing dHashes", changed)
                evaluate(index, fmt, records, ranks, trials)
        worker.stdin.close()
        if worker.wait():
            raise SystemExit("D3D11 sampling failed")
    for key, counts in ranks.items():
        print(key, "unique/tie/wrong", counts, "unique %", round(100*counts[0]/counts.sum(), 2))
    for train in range(len(args.directories)):
        for test in range(len(args.directories)):
            if test != train:
                validate(trials, train, test)


if __name__ == "__main__":
    main()
