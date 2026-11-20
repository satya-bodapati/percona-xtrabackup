#!/usr/bin/env python3
"""Render single frames to PNG to check a layout without building a GIF.

Usage:  python3 peek.py <scene> <outdir> <step:progress> [...]
  scene: a key of scenes_more.SCENES, or backup / prepare / restore
  e.g.   python3 peek.py incremental-prepare /tmp/peek 2:0.5 4:0.9
Steps are 0-based; progress is 0..1 inside the step.
"""
import os
import sys

import make_gif as M
import scenes_more as S

name, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
for spec in sys.argv[3:]:
    i, p = spec.split(":")
    i, p = int(i), float(p)
    if name in S.SCENES:
        img = S.SCENES[name][1](i, p, 3.3).done()
    else:
        first = {"backup": 0, "prepare": M.PREP0, "restore": M.REST0}[name]
        idx = first + i
        img = M.render(idx, p, M.STARTS[idx] + p * M.STEPS[idx][3])
    path = os.path.join(out, "%s-%d-%02d.png" % (name, i, int(p * 100)))
    img.save(path)
    print(path)
