#!/usr/bin/env python3
"""Lists libmain.so's link inputs from `ninja -t query libmain.so` (run in the build dir).
  link_inputs.py rest            -> every input except the generated game code objects (mk9_recomp.dir)
  link_inputs.py shard I N       -> shard I of N of the game code objects, balanced by source size
"""
import os, subprocess, sys
B = os.environ["B"]; ROOT = os.environ["GITHUB_WORKSPACE"]
out = subprocess.run(["ninja", "-C", B, "-t", "query", "libmain.so"], capture_output=True, text=True, check=True).stdout
inputs, section = [], None
for line in out.splitlines():
    s = line.strip()
    if s.startswith("input:"): section = "in"; continue
    if s.startswith("outputs:"): section = None; continue
    if section == "in" and s:
        inputs.append(s.lstrip("| ").strip())
inputs = [i for i in inputs if i]
recomp = [i for i in inputs if "mk9_recomp.dir/" in i and i.endswith(".o")]
if sys.argv[1] == "rest":
    print("\n".join(i for i in inputs if i not in recomp and (i.endswith(".o") or i.endswith(".a"))))
    sys.exit()
idx, n = int(sys.argv[2]), int(sys.argv[3])
def weight(o):
    rel = o.split("mk9_recomp.dir/", 1)[1][:-2]  # generated/default/x.cpp
    p = os.path.join(ROOT, "app", rel)
    w = os.path.getsize(p) if os.path.exists(p) else 50000
    return w // 4 if rel.endswith("mk9_register.cpp") else w   # -O0
bins = [[0, []] for _ in range(n)]
for o in sorted(recomp, key=lambda o: (-weight(o), o)):
    b = min(bins, key=lambda b: b[0]); b[0] += weight(o); b[1].append(o)
sys.stderr.write("shard %d/%d: %d of %d objects, %.1f MB source\n" % (idx, n, len(bins[idx][1]), len(recomp), bins[idx][0] / 1e6))
print("\n".join(bins[idx][1]))
