"""Compare four LOD observations without inferring a replacement mapping."""

import argparse
from collections import defaultdict
from dataclasses import dataclass, field
import json
from pathlib import Path


@dataclass
class Evidence:
    frames: set = field(default_factory=set)
    replaced: dict = field(default_factory=lambda: defaultdict(set))
    native: dict = field(default_factory=lambda: defaultdict(set))
    shaders: set = field(default_factory=set)
    skin_inputs: set = field(default_factory=set)
    draws: int = 0

    def describe(self):
        return dict(frames=len(self.frames), draws=self.draws,
                    replacement_frames=len(set().union(*self.replaced.values())),
                    original_frames=len(set().union(*self.native.values())),
                    replacement_shaders=sorted(self.replaced), original_shaders=sorted(self.native),
                    shaders=sorted(self.shaders), skin_inputs=sorted(self.skin_inputs))


def read_capture(path):
    with path.open(encoding="utf-8") as source:
        rows = [json.loads(line) for line in source]
    if not rows or rows[-1].get("version") != 1:
        raise ValueError(f"{path} has no supported capture footer")
    footer = rows.pop()
    if footer["dropped"] or footer["rows"] != len(rows):
        raise ValueError(f"{path} has missing events")
    if len({row["api"] for row in rows}) != 1:
        raise ValueError(f"{path} needs observations from one graphics API")
    # Match only preceding dispatches within the same recording. Even an exact
    # address match is a clue, since other operations can overwrite the output.
    skin = {}
    groups = defaultdict(Evidence)
    unresolved = set()
    frames = set()
    unknown = repeated = 0
    for row in rows:
        frame = row["frame"]
        order = row["order"]
        if not 1 <= order <= footer["submitted"] or row["submissions"] < 1:
            raise ValueError(f"{path} has an invalid submission")
        if row["submissions"] > 1:
            repeated += 1
        if row["kind"] == "skin":
            output = row["output"]
            if row["submissions"] == 1 and output["serial"]:
                skin[order, output["serial"], output["offset"]] = (
                    row["source"]["upload_hash"], row["weights"]["upload_hash"])
            continue
        if row["kind"] != "draw":
            raise ValueError(f"{path} has an unknown event")
        if not row["instances"] or not row["count"]:
            continue
        shape = (row["count"], row["first"], row["base"], row["instances"], row["first_instance"])
        digest, upload_bytes = row["index_hash"], 0
        if not digest and "index_upload" in row:
            upload = row["index_upload"]
            if upload["bytes"] >= (row["first"] + row["count"]) * row["width"]:
                digest, upload_bytes = upload["hash"], upload["bytes"]
        known = digest and row["width"] in (2, 4)
        if not known or row["submissions"] > 1:
            unresolved.add(shape)
            unknown += int(not known)
            continue
        frames.add(frame)
        index_range = (digest, upload_bytes, row["width"], shape)
        bindings = tuple(sorted((v["slot"], v["serial"], v["offset"], v["stride"]) for v in row["streams"]))
        group = groups[index_range, row["ib"], row["offset"], bindings]
        group.frames.add(frame)
        group.draws += 1
        shaders = f'{row["vs"]:016x}/{row["ps"]:016x}'
        group.shaders.add(shaders)
        if row["mod_draw"] and row["skipped"]:
            group.replaced[shaders].add(frame)
        elif not row["mod_draw"] and not row["skipped"]:
            group.native[shaders].add(frame)
        for stream in row["streams"]:
            inputs = skin.get((order, stream["serial"], stream["offset"]))
            if inputs:
                group.skin_inputs.add(f"{inputs[0]:08x}/{inputs[1]:08x}")
    if len(frames) < 2:
        raise ValueError(f"{path} needs known index ranges in at least two frames")
    summary = dict(capture=footer["capture"], indexed_frames=len(frames), unknown_indices=unknown,
                   replayed_rows=repeated, ranges=len({key[0] for key in groups}), bindings=len(groups))
    return (footer["pid"], footer["configuration"], rows[0]["api"]), summary, groups, unresolved


def recurring(passes):
    return {shaders for shaders, frames in passes.items() if len(frames) >= 2}


def compare(paths):
    sessions, summaries, groups, unresolved = zip(*(read_capture(path) for path in paths))
    if len(set(sessions)) != 1:
        raise ValueError("Use one process, configuration and graphics API")
    ids = [summary["capture"] for summary in summaries]
    if any(a >= b for a, b in zip(ids, ids[1:])):
        raise ValueError("Supply distinct captures in chronological order")
    near, transition, far, returned = groups
    uncertain = unresolved[0] | unresolved[2] | unresolved[3]
    # A whole upload and an exact slice cannot establish each other's absence.
    exact, shared = set(), set()
    near_ranges, far_ranges, return_ranges = ({key[0] for key in phase} for phase in (near, far, returned))
    for ranges in (near_ranges, far_ranges, return_ranges):
        for _, upload_bytes, _, shape in ranges:
            (shared if upload_bytes else exact).add(shape)
    uncertain.update(exact & shared)
    phases = ("near", "transition", "far", "return")
    report = dict(api=sessions[0][2], captures=dict(zip(phases, summaries)), changes=[])
    for key in sorted((near.keys() & returned.keys()) | far.keys()):
        index_range, ib, offset, bindings = key
        digest, upload_bytes, width, shape = index_range
        start, middle, end = near.get(key), far.get(key), returned.get(key)
        if start and end:
            baseline = recurring(start.replaced) & recurring(end.replaced)
            if not baseline:
                continue
            if not middle:
                if shape in uncertain:
                    continue
                observation = "replacement_binding_absent" if index_range in far_ranges else "replacement_range_absent"
            else:
                originals = recurring(middle.native)
                if (baseline - middle.replaced.keys()) & originals:
                    if start.skin_inputs and end.skin_inputs and not middle.skin_inputs:
                        observation = "skin_input_unobserved"
                    else:
                        observation = "replacement_unobserved"
                elif shape not in uncertain and originals and baseline.isdisjoint(middle.shaders):
                    new_shaders = originals - start.shaders - end.shaders
                    observation = "different_shaders" if new_shaders else "replacement_pass_absent"
                else:
                    continue
        elif (middle and shape not in uncertain and index_range not in near_ranges
              and index_range not in return_ranges):
            if recurring(middle.replaced):
                observation = "far_only_replacement"
            elif recurring(middle.native) and not middle.replaced:
                observation = "far_only_original"
            else:
                continue
        else:
            continue
        details = {phase: group[key].describe() for phase, group in zip(phases, groups) if key in group}
        if key in transition:
            details["transition"]["frame_ids"] = sorted(transition[key].frames)
        count, first, base, instances, first_instance = shape
        change = dict(observation=observation, ib=ib, offset=offset, width=width, count=count,
                      first=first, base=base, instances=instances, first_instance=first_instance,
                      vertex_bindings=[dict(slot=slot, serial=serial, offset=start, stride=stride)
                                       for slot, serial, start, stride in bindings], phases=details)
        if upload_bytes:
            change["index_upload"] = dict(hash=digest, bytes=upload_bytes)
        else:
            change["index_hash"] = f"{digest:08x}"
        report["changes"].append(change)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", type=Path, nargs=4, metavar=("NEAR", "TRANSITION", "FAR", "RETURN"))
    args = parser.parse_args()
    try:
        print(json.dumps(compare(args.captures), indent=2))
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
