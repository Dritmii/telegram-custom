"""Keeps file times stable between CI runs, so ninja rebuilds only real changes.

A fresh checkout makes every file new. The times are stored next to the build
(with git blob hashes): a file with the same hash gets its old time back, a
changed one gets the current time. Usage: source_times.py <repo> <state file>
"""
import json, os, subprocess, sys, time

repo, state = sys.argv[1:]
listing = subprocess.run(
    ['git', '-c', 'safe.directory=*', 'ls-files', '-s', '-z', '--recurse-submodules'],
    cwd=repo, check=True, capture_output=True).stdout.decode('utf-8')

old = {}
if os.path.isfile(state):
    with open(state, encoding='utf-8') as f:
        old = json.load(f)

now = int(time.time())
new, changed = {}, []
for entry in filter(None, listing.split('\0')):
    info, path = entry.split('\t', 1)
    full = os.path.join(repo, path)
    if info.startswith('120000') or not os.path.isfile(full):
        continue
    blob = info.split(' ')[1]
    known = old.get(path)
    if not known or known[0] != blob:
        known = [blob, now]
        changed.append(path)
    os.utime(full, (known[1], known[1]))
    new[path] = known

os.makedirs(os.path.dirname(os.path.abspath(state)), exist_ok=True)
with open(state, 'w', encoding='utf-8') as f:
    json.dump(new, f)
print(f'{len(changed)} of {len(new)} files changed')
if old:
    print('\n'.join(changed[:50]))
