# vectors.py <vectors.exe> <vector folder>: runs vectors.exe and compares the
# message it decoded from each .bin with the .json next to it. Exits with 1 on
# any difference or when vectors.exe fails.
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def check_json_numbers(exe):
    values = [float('inf'), float('-inf'), float('nan'), 0.125]
    frame = (1 << 64) - 1
    payload = struct.pack('<QH', frame, len(values))
    for value in values:
        payload += struct.pack('<HBBf', 1, ord('x'), 1, value)
    header = struct.pack('<IHHI', 8 + len(payload), 0x13, 0, 1)  # VarsApplied
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / 'vars_applied.bin').write_bytes(header + payload)
        run = subprocess.run([exe, folder], check=True, capture_output=True, text=True, encoding='utf-8')
    got = json.loads(run.stdout)['message']
    expected = {'frame': frame, 'values': [
        {'name': 'x', 'exists': True, 'value': value} for value in (None, None, None, 0.125)
    ]}
    if got != expected:
        raise AssertionError(f'numeric JSON output: expected {expected}, got {got}')


def main():
    exe, folder = sys.argv[1], sys.argv[2]
    run = subprocess.run([exe, folder], capture_output=True, text=True, encoding='utf-8')
    sys.stderr.write(run.stderr)
    failures = 0
    seen = set()
    for line in run.stdout.splitlines():
        if not line.startswith('{'):
            print(line)
            continue
        got = json.loads(line)
        name = got.pop('file')
        seen.add(name)
        with open(os.path.join(folder, name[:-4] + '.json'), encoding='utf-8') as f:
            want = json.load(f)
        if got != want:
            print('FAIL %s: decodes to %s' % (name, json.dumps(got, ensure_ascii=False)))
            failures += 1
        else:
            print('PASS %s' % name)
    for name in sorted(os.listdir(folder)):
        if name.endswith('.json') and name[:-5] + '.bin' not in seen:
            print('FAIL %s: no result for its .bin' % name)
            failures += 1
    if run.returncode != 0 or failures:
        sys.exit(1)
    check_json_numbers(exe)
    print('PASS numeric JSON output')


main()
