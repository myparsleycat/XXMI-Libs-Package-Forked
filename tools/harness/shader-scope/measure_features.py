"""Compare candidates against the roles in fingerprint_cases.py."""
from collections import Counter
from hashlib import blake2b
import json
from pathlib import Path
from statistics import median
import struct
import subprocess
import sys


def simhash(grams, bits):
    votes = [0] * bits
    for gram, count in grams.items():
        digest = blake2b(struct.pack("<III", *gram), digest_size=32).digest()
        for i in range(bits):
            votes[i] += count if digest[i // 8] & (1 << (i % 8)) else -count
    return sum(1 << i for i, vote in enumerate(votes) if vote > 0)


def overlap(a, b):
    return (a & b).total() / max(a.total(), b.total())


def main(executable, folder):
    rows = [row for row in json.loads((folder / "cases.json").read_text())["shaders"]
            if row["split"] != "compatibility"]
    results = subprocess.check_output([executable, folder, "--measure"], text=True)
    samples = {}
    for row in results.splitlines():
        if "\t" not in row:
            continue
        name, nanos, token, record = row.split("\t")
        f = json.loads(record)["features"]
        ops = f["operations"]
        grams = Counter(zip(ops, ops[1:], ops[2:]))
        structure = (f["stage"], [(i["location"], i["mask"], i["scalar"]) for i in f["outputs"]],
                     [(r["kind"], r["dimension"]) for r in f["resources"]], f["samples"], f["discards"])
        samples[name] = (int(nanos), len(token), structure, Counter(ops), grams,
                         simhash(grams, 128), simhash(grams, 256),
                         [i["active"] for i in f["inputs"] + f["outputs"]])
    for fmt in sorted({r["format"] for r in rows}):
        group = [samples[r["file"]] for r in rows if r["format"] == fmt]
        print(fmt, "median ns", median(x[0] for x in group), "token chars",
              min(x[1] for x in group), max(x[1] for x in group))
    counts = {}
    for ref in rows:
        if ref["split"] != "reference":
            continue
        for candidate in rows:
            if ref["format"] != candidate["format"] or candidate["split"] != "evaluation":
                continue
            a, b = samples[ref["file"]], samples[candidate["file"]]
            expected = ref["family"] == candidate["family"]
            structure = a[2] == b[2]
            histogram = structure and overlap(a[3], b[3]) >= .75
            exact = histogram and overlap(a[4], b[4]) >= .625
            variants = dict(structure=structure, histogram=histogram, triples=exact,
                            sim128=histogram and (a[5] ^ b[5]).bit_count() <= 32,
                            sim256=histogram and (a[6] ^ b[6]).bit_count() <= 64,
                            active=exact and a[7] == b[7])
            for name, match in variants.items():
                counts.setdefault(name, Counter())["TP" if match and expected else "FP" if match else
                                                   "FN" if expected else "TN"] += 1
    for name, totals in counts.items():
        print(name, dict(totals))


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
