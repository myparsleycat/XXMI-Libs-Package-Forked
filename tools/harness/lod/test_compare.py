import json
from pathlib import Path
import tempfile
import unittest

from compare import compare


class DistanceComparison(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.paths = [Path(directory.name) / f"{i}.jsonl" for i in range(4)]
        self.draw = dict(api="dx12", kind="draw", submissions=1, width=2, first=0, base=0,
                         first_instance=0, instances=1, count=60, index_hash=123, ib=1, offset=0,
                         streams=[], vs=1, ps=2, mod_draw=True, skipped=True)
        self.original = dict(self.draw, mod_draw=False, skipped=False)
        self.far = dict(self.original, index_hash=456, count=30, ib=2)
        self.capture(0, self.draw)
        self.capture(1, self.draw, self.far)
        self.capture(3, self.draw)

    def capture(self, phase, *draws):
        events = [dict(draw, frame=frame, order=frame) for frame in (1, 2) for draw in draws]
        footer = dict(version=1, pid=3, configuration=4, capture=phase + 1, rows=len(events),
                      dropped=0, submitted=2)
        self.paths[phase].write_text("".join(json.dumps(row) + "\n" for row in [*events, footer]),
                                     encoding="utf-8")

    def test_incomplete_identity_cannot_establish_absence(self):
        for partial in [dict(self.original, index_hash=0), dict(self.original, submissions=2)]:
            with self.subTest(partial=partial):
                self.capture(2, partial, self.far)
                changes = compare(self.paths)["changes"]
                self.assertEqual([item["observation"] for item in changes], ["far_only_original"])
                self.capture(2, partial, dict(self.original, vs=9))
                self.assertEqual(compare(self.paths)["changes"], [])

    def test_shader_change_preserves_index_range(self):
        self.capture(2, dict(self.original, vs=9))
        self.assertEqual([item["observation"] for item in compare(self.paths)["changes"]],
                         ["different_shaders"])

    def test_shared_upload_identifies_each_subrange(self):
        shared = dict(self.draw, index_hash=0, index_upload=dict(hash=321, bytes=240))
        other = dict(shared, first=60)
        for phase in (0, 1, 3):
            self.capture(phase, shared, other, self.far)
        self.capture(2, shared, self.far)
        changes = compare(self.paths)["changes"]
        self.assertEqual([(item["observation"], item["first"], item["index_upload"]) for item in changes],
                         [("replacement_range_absent", 60, shared["index_upload"])])

    def test_shader_pass_loses_replacement_while_another_still_matches(self):
        other = dict(self.draw, ps=9)
        for phase in (0, 1, 3):
            self.capture(phase, self.draw, other)
        self.capture(2, self.original, other)
        self.assertEqual([item["observation"] for item in compare(self.paths)["changes"]],
                         ["replacement_unobserved"])

    def test_unrelated_original_pass_does_not_hide_shader_change(self):
        shadow = dict(self.original, ps=0)
        for phase in (0, 1, 3):
            self.capture(phase, self.draw, shadow)
        self.capture(2, dict(self.original, vs=9), shadow)
        self.assertEqual([item["observation"] for item in compare(self.paths)["changes"]],
                         ["different_shaders"])

    def test_retained_shadow_alone_is_not_a_new_shader(self):
        shadow = dict(self.original, ps=0)
        for phase in (0, 1, 3):
            self.capture(phase, self.draw, shadow)
        self.capture(2, shadow)
        self.assertEqual([item["observation"] for item in compare(self.paths)["changes"]],
                         ["replacement_pass_absent"])

    def test_shared_indices_and_shader_keep_vertex_bindings_separate(self):
        stream = dict(slot=0, serial=7, offset=32, stride=16, upload_hash=0)
        other = dict(self.draw, streams=[dict(stream, offset=512)])
        for phase in (0, 1, 3):
            self.capture(phase, dict(self.draw, streams=[stream]), other)
        self.capture(2, dict(self.original, streams=[stream]), other)
        changes = compare(self.paths)["changes"]
        self.assertEqual([item["observation"] for item in changes], ["replacement_unobserved"])
        self.assertEqual(changes[0]["vertex_bindings"][0]["offset"], 32)

    def test_unchanged_object_cannot_supply_the_missing_original(self):
        other = dict(self.original, ib=42)
        for phase in (0, 1, 3):
            self.capture(phase, self.draw, other)
        self.capture(2, other)
        self.assertEqual([item["observation"] for item in compare(self.paths)["changes"]],
                         ["replacement_binding_absent"])

    def test_explicit_far_replacement_is_visible_during_a_round_trip(self):
        far = dict(self.far, mod_draw=True, skipped=True)
        self.capture(1, self.draw, far)
        self.capture(2, far)
        changes = compare(self.paths)["changes"]
        self.assertCountEqual([(item["observation"], item["count"]) for item in changes],
                              [("replacement_range_absent", 60), ("far_only_replacement", 30)])
