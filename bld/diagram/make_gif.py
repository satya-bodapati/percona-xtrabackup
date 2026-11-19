#!/usr/bin/env python3
"""Generate the animated "How XtraBackup works" diagram.

Usage:  python3 make_gif.py [--fps 10] [--out xtrabackup-how-it-works.gif]
Needs only Pillow. Facts behind each step: NOTES.md (file:line in PXB 8.4).
"""
import argparse
import math
import os

from PIL import Image

from gfx import Canvas, ease, lerp, mix

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 1000, 600

# ---------------------------------------------------------------- palette
BG = (250, 251, 253)
INK = (33, 37, 41)
MUTED = (110, 117, 125)
LINE = (206, 212, 218)
PANEL = (255, 255, 255)

SERVER = (59, 91, 219)      # indigo
MAIN = (112, 72, 232)       # purple
REDO = (247, 103, 7)        # orange
DATA = (12, 166, 120)       # teal
SINK = (134, 142, 150)      # grey
TARGET = (28, 126, 214)     # blue
LOCK = (224, 49, 49)        # red


def tint(c, t=0.88):
    """Light background version of an actor colour."""
    return mix(c, (255, 255, 255), t)


# ---------------------------------------------------------------- steps
# (scene, title, subtitle, seconds)
STEPS = [
    ("backup", "Connect and take the backup lock",
     "LOCK INSTANCE FOR BACKUP blocks DDL; INSERT/UPDATE/DELETE keep running", 3.6),
    ("backup", "Start copying the redo log",
     "From the latest checkpoint LSN into xtrabackup_logfile, every second", 3.6),
    ("backup", "Copy InnoDB tablespaces in parallel",
     "--parallel threads copy ibdata1, undo and .ibd files while redo keeps flowing", 4.8),
    ("backup", "Copy non-InnoDB files",
     "MyISAM, CSV, .sdi ... copied under the backup lock", 3.6),
    ("backup", "Pin the consistency point",
     "Main thread reads LSN, binlog position and GTID in one query", 4.8),
    ("backup", "Stop redo copy at that LSN",
     "Redo copier catches up to the log_status LSN, then exits", 3.2),
    ("backup", "Unlock and write metadata",
     "xtrabackup_checkpoints records to_lsn (checkpoint) and last_lsn (stop)", 4.0),
    ("prepare", "Prepare: load the backup",
     "xtrabackup --prepare starts InnoDB recovery on the backup copy, server not needed", 3.6),
    ("prepare", "Roll forward: apply redo",
     "Every page is brought to last_lsn, one consistent point in time", 4.4),
    ("prepare", "Roll back unfinished transactions",
     "Skipped with --apply-redo-only (incremental chains, all but the last)", 4.0),
    ("prepare", "Backup is prepared",
     "New redo files are created; backup_type = full-prepared", 3.2),
    ("restore", "Restore: --copy-back",
     "Into an empty datadir: undo, ibdata1, binlog first, then the rest in parallel", 5.2),
]
N_STEPS = len(STEPS)

# ---------------------------------------------------------------- geometry
SRV_X, SRV_W = 16, 200
XB_X, XB_W = 250, 440
TG_X, TG_W = 722, 262
TOP, BOT = 84, 500
BUS_L = (SRV_X + SRV_W + XB_X) / 2      # vertical wire between server / xb
BUS_R = (XB_X + XB_W + TG_X) / 2        # vertical wire between xb / target
TRACK_X0 = XB_X + 16
TRACK_X1 = XB_X + XB_W - 16
TRACK_DY = 9                             # track sits below the lane label

LANES = {  # y centre, label, colour
    "main": (140, "Main thread", MAIN),
    "redo": (200, "Redo copier", REDO),
    "arch": (250, "Archive monitor", REDO),
    "d1": (310, "Data copy #1", DATA),
    "d2": (360, "Data copy #2", DATA),
    "d3": (410, "Data copy #3", DATA),
    "sink": (464, "Datasinks", SINK),
}

SRV_ITEMS = {  # y centre of each server item
    "sql": 136,
    "redo": 236,
    "innodb": 316,
    "other": 404,
    "binlog": 464,
}


def target_y(i):
    return TOP + 50 + i * 27


def ortho(src, lane_y, dst=None, x1=None):
    """Orthogonal route: server edge -> left bus -> lane track -> right bus
    -> target row.  Looks like a wired diagram, never crosses lane labels."""
    ty = lane_y + TRACK_DY
    pts = [src, (BUS_L, src[1]), (BUS_L, ty), (x1 or TRACK_X1, ty)]
    if dst is not None:
        pts += [(BUS_R, ty), (BUS_R, dst[1]), dst]
    return pts


# Backup directory rows: (name, scene step it appears in, progress threshold)
TARGET_ROWS = [
    ("xtrabackup_logfile", 1, 0.35, REDO),
    ("ibdata1", 2, 0.30, DATA),
    ("undo_001  undo_002", 2, 0.42, DATA),
    ("mysql.ibd", 2, 0.62, DATA),
    ("db1/orders.ibd", 2, 0.80, DATA),
    ("db1/users.ibd", 2, 0.95, DATA),
    ("db1/log.MYD  .MYI  .sdi", 3, 0.75, DATA),
    ("binlog.000042 + .index", 4, 0.72, MAIN),
    ("xtrabackup_binlog_info", 4, 0.90, MAIN),
    ("xtrabackup_checkpoints", 6, 0.45, MAIN),
    ("xtrabackup_info", 6, 0.60, MAIN),
    ("xtrabackup_tablespaces", 6, 0.70, MAIN),
    ("backup-my.cnf", 6, 0.80, MAIN),
]

# Data copy lanes: per step, list of (file, start, end) progress windows
DATA_JOBS = {
    2: {"d1": [("ibdata1", 0.0, 0.30), ("db1/orders.ibd", 0.32, 0.80)],
        "d2": [("undo_001", 0.0, 0.20), ("undo_002", 0.22, 0.42),
               ("db1/users.ibd", 0.45, 0.95)],
        "d3": [("mysql.ibd", 0.0, 0.62)]},
    3: {"d1": [("log.MYD", 0.05, 0.75)],
        "d2": [("log.MYI", 0.05, 0.55)],
        "d3": [("log.sdi", 0.05, 0.35)]},
}

# ---------------------------------------------------------------- LSN model
LSN_RATE = 14.0  # LSN units per second of backup animation


def step_starts():
    t, out = 0.0, []
    for s in STEPS:
        out.append(t)
        t += s[3]
    return out, t


STARTS, TOTAL = step_starts()
BACKUP_END = STARTS[7]
START_LSN = 1000           # checkpoint LSN when redo copy starts
LSN0 = START_LSN + 20      # server LSN at t=0 (checkpoint lags current)
T_STATUS = STARTS[4] + 0.45 * STEPS[4][3]   # moment log_status is read
STOP_LSN = int(LSN0 + LSN_RATE * T_STATUS)
CKPT_LSN = STOP_LSN - 24
T_REDO_START = STARTS[1] + 0.25 * STEPS[1][3]
T_REDO_STOP = STARTS[5] + 0.70 * STEPS[5][3]


def server_lsn(T):
    return LSN0 + LSN_RATE * min(T, BACKUP_END)


def copied_lsn(T):
    if T < T_REDO_START:
        return None
    lag = 9 + 5 * math.sin(T * 2.1)
    if T < STARTS[5]:
        return max(START_LSN, server_lsn(T) - lag)
    # catch up to STOP_LSN and stop there
    t0 = STARTS[5]
    v0 = max(START_LSN, server_lsn(t0) - (9 + 5 * math.sin(t0 * 2.1)))
    v0 = min(v0, STOP_LSN)
    p = ease((T - t0) / (T_REDO_STOP - t0))
    return lerp(v0, STOP_LSN, p)


# ---------------------------------------------------------------- helpers
def along(pts, u):
    """Point at fraction u along a polyline."""
    segs = [(pts[i], pts[i + 1]) for i in range(len(pts) - 1)]
    lens = [math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in segs]
    total = sum(lens)
    d = u * total
    for (a, b), L in zip(segs, lens):
        if d <= L or L == total:
            f = d / L if L else 0
            return lerp(a[0], b[0], f), lerp(a[1], b[1], f)
        d -= L
    return pts[-1]


def tokens(c, pts, T, color, n=4, speed=0.45, size=9, phase=0.0, alpha=1.0):
    """Moving packets along a path: the 'live arrows' of a running thread."""
    col = mix(BG, color, alpha)
    for k in range(n):
        u = (T * speed + k / n + phase) % 1.0
        x, y = along(pts, u)
        c.rect(x - size / 2, y - size / 2, size, size, fill=col, r=2)


def track(c, pts, color, alpha=1.0, arrow=True):
    col = mix(BG, color, 0.35 * alpha)
    for i in range(len(pts) - 2):
        c.line([pts[i], pts[i + 1]], col, 2)
    if arrow:
        a, b = pts[-2], pts[-1]
        c.arrow(a[0], a[1], b[0], b[1], col, 2, 7)
    else:
        c.line([pts[-2], pts[-1]], col, 2)


def panel(c, x, y, w, h, title, color):
    c.rect(x, y, w, h, fill=PANEL, outline=mix(color, BG, 0.45), r=12, width=2)
    c.rect(x, y, w, 30, fill=tint(color, 0.82), r=12)
    c.rect(x, y + 18, w, 12, fill=tint(color, 0.82), r=0)
    c.text(x + 12, y + 15, title, 14, mix(color, INK, 0.35), True, anchor="lm")


def file_chip(c, x, y, name, color, w=None, alpha=1.0, size=12):
    w = w or c.text_w(name, size, mono=True) + 16
    c.rect(x, y - 10, w, 20, fill=mix(BG, tint(color, 0.80), alpha),
           outline=mix(BG, mix(color, BG, 0.4), alpha), r=5, width=1)
    c.text(x + 8, y, name, size, mix(BG, INK, alpha), mono=True, anchor="lm")
    return w


def bubble(c, x, y, lines, color, alpha=1.0, size=12, mono=True):
    """Speech-bubble with SQL / values, anchored at its left middle."""
    if alpha <= 0:
        return
    w = max(c.text_w(s, size, mono=mono) for s in lines) + 20
    h = len(lines) * (size + 6) + 12
    c.rect(x, y - h / 2, w, h, fill=mix(BG, (255, 255, 255), alpha),
           outline=mix(BG, color, alpha), r=8, width=2)
    for i, s in enumerate(lines):
        c.text(x + 10, y - h / 2 + 6 + (size + 6) * i + (size + 6) / 2, s, size,
               mix(BG, INK, alpha), mono=mono, anchor="lm")


def header(c, idx, p):
    scene, title, sub, _ = STEPS[idx]
    scene_col = {"backup": MAIN, "prepare": REDO, "restore": TARGET}[scene]
    c.rect(0, 0, W, 64, fill=PANEL)
    c.line([(0, 64), (W, 64)], LINE, 1)
    c.badge(36, 32, idx + 1, (255, 255, 255), scene_col, r=19)
    a = ease(p * 5)
    c.text(66, 22, title, 21, mix(BG, INK, a), True, anchor="lm")
    c.text(66, 46, sub, 14, mix(BG, MUTED, a), anchor="lm")
    # progress dots, grouped by scene
    x = W - 16
    for i in range(N_STEPS - 1, -1, -1):
        sc = {"backup": MAIN, "prepare": REDO, "restore": TARGET}[STEPS[i][0]]
        r = 5 if i != idx else 7
        col = sc if i <= idx else LINE
        c.circle(x - r, 32, r, fill=col)
        x -= 2 * r + 5
        if i in (7, 11):
            x -= 8
    lbl = {"backup": "xtrabackup --backup", "prepare": "xtrabackup --prepare",
           "restore": "xtrabackup --copy-back"}[scene]
    c.text(W - 16, 52, lbl, 12, scene_col, True, mono=True, anchor="rm")


# ---------------------------------------------------------------- scene A
def lock_on(idx, p):
    if idx == 0:
        return p > 0.55
    return 1 <= idx <= 5 or (idx == 6 and p < 0.25)


def draw_server(c, idx, p, T):
    panel(c, SRV_X, TOP, SRV_W, BOT - TOP, "MySQL server  (online)", SERVER)
    x = SRV_X + 12
    iw = SRV_W - 24
    # SQL endpoint
    y = SRV_ITEMS["sql"]
    c.rect(x, y - 16, iw, 32, fill=tint(SERVER, 0.9), r=8)
    c.text(x + 10, y - 6, "SQL connection", 13, INK, True, anchor="lm")
    c.text(x + 10, y + 8, "DML keeps running", 11, MUTED, anchor="lm")
    # lock badge
    ly = y + 32
    if lock_on(idx, p):
        c.pill(SRV_X + SRV_W / 2, ly, "BACKUP LOCK: DDL blocked", 11,
               (255, 255, 255), LOCK)
    else:
        c.pill(SRV_X + SRV_W / 2, ly, "no backup lock", 11, MUTED,
               tint(SINK, 0.8))
    # redo log ring with moving write head (server keeps writing)
    cx, cy, R = SRV_X + 46, SRV_ITEMS["redo"], 24
    nseg = 12
    head = (server_lsn(T) / 8.0) % nseg
    for k in range(nseg):
        a0 = -math.pi / 2 + k * 2 * math.pi / nseg
        age = (head - k) % nseg
        col = mix(SERVER, tint(SERVER, 0.85), min(1, age / nseg * 1.4))
        c.circle(cx + R * math.cos(a0), cy + R * math.sin(a0), 5.5, fill=col)
    c.text(cx, cy, "redo", 11, SERVER, True, anchor="mm")
    c.text(cx + 36, cy - 14, "Redo log", 13, INK, True, anchor="lm")
    c.text(cx + 36, cy + 2, "#innodb_redo", 11, MUTED, mono=True, anchor="lm")
    c.text(cx + 36, cy + 17, "circular, reused", 11, MUTED, anchor="lm")
    # InnoDB files
    y = SRV_ITEMS["innodb"]
    c.text(x, y - 30, "InnoDB tablespaces", 13, INK, True, anchor="lm")
    for i, n in enumerate(["ibdata1", "undo_00*", "*.ibd"]):
        file_chip(c, x, y - 8 + i * 24, n, SERVER, w=iw)
    # other engines
    y = SRV_ITEMS["other"]
    c.text(x, y - 20, "Other engines", 13, INK, True, anchor="lm")
    file_chip(c, x, y, ".MYD .MYI .CSV .sdi", SERVER, w=iw)
    # binlog
    y = SRV_ITEMS["binlog"]
    c.text(x, y - 20, "Binary log", 13, INK, True, anchor="lm")
    file_chip(c, x, y, "binlog.000042", SERVER, w=iw)


def lane_state(idx, p):
    """Which lanes are active (1.0) or idle (low alpha) at this moment."""
    s = {k: 0.3 for k in LANES}
    s["main"] = 1.0
    redo_on = (idx == 1 and p > 0.25) or 2 <= idx <= 4 or (idx == 5 and p < 0.7)
    if redo_on:
        s["redo"] = s["arch"] = 1.0
    if idx in (2, 3):
        for k in ("d1", "d2", "d3"):
            s[k] = 1.0
        s["sink"] = 0.7
    return s


def draw_lanes(c, idx, p, T):
    panel(c, XB_X, TOP, XB_W, BOT - TOP, "xtrabackup process  (threads)", MAIN)
    st = lane_state(idx, p)
    for key, (y, label, col) in LANES.items():
        a = st[key]
        c.rect(XB_X + 8, y - 21, XB_W - 16, 42, fill=mix(BG, tint(col, 0.9), a),
               r=8)
        c.circle(XB_X + 22, y - 9, 5, fill=mix(LINE, col, a))
        c.text(XB_X + 34, y - 9, label, 13, mix(LINE, INK, a), a > 0.9,
               anchor="lm")
        if key != "main" and key != "sink":
            # the thread's "wire"
            c.line([(TRACK_X0, y + TRACK_DY), (TRACK_X1, y + TRACK_DY)],
                   mix(BG, col, 0.25 * a + 0.05), 2)
    c.text(TRACK_X1, LANES["d1"][0] - 9, "--parallel=3", 11,
           mix(LINE, DATA, st["d1"]), mono=True, anchor="rm")
    # datasink chain, on the track row of its lane
    y = LANES["sink"][0] + TRACK_DY - 2
    x = XB_X + 34
    for n in ["compress", "encrypt", "xbstream", "dir | stdout"]:
        w = c.text_w(n, 11, mono=True) + 12
        c.rect(x, y - 9, w, 18, fill=PANEL, outline=mix(LINE, SINK, st["sink"]),
               r=5, width=1)
        c.text(x + 6, y, n, 11, mix(LINE, INK, st["sink"]), mono=True,
               anchor="lm")
        x += w + 4
        if n != "dir | stdout":
            c.arrow(x - 2, y, x + 5, y, mix(LINE, SINK, st["sink"]), 1, 4)
            x += 7
    c.text(TRACK_X1, LANES["sink"][0] - 9, "optional, own thread pools", 11,
           MUTED, anchor="rm")


def draw_target(c, idx, p, T):
    panel(c, TG_X, TOP, TG_W, BOT - TOP, "Backup directory  (or --stream)",
          TARGET)
    for i, (name, si, th, col) in enumerate(TARGET_ROWS):
        y = target_y(i)
        if idx > si or (idx == si and p >= th):
            age = (p - th) if idx == si else 10
            a = ease(age * 5)
            file_chip(c, TG_X + 14 + (1 - a) * 20, y, name, col, w=TG_W - 56,
                      alpha=a)
            c.text(TG_X + TG_W - 22, y, "✓", 14, mix(BG, DATA, a), True,
                   anchor="mm")
        else:
            c.rect(TG_X + 14, y - 10, TG_W - 56, 20, outline=LINE, r=5,
                   width=1)


def flows(c, idx, p, T):
    """All live arrows of the backup scene: one token stream per thread."""
    st = lane_state(idx, p)
    sx = SRV_X + SRV_W
    tx = TG_X + 12
    # redo copier: server redo -> lane -> xtrabackup_logfile
    ry = LANES["redo"][0]
    rpath = ortho((sx, SRV_ITEMS["redo"]), ry, (tx, target_y(0)))
    track(c, rpath, REDO, st["redo"])
    if st["redo"] > 0.9:
        tokens(c, rpath, T, REDO, n=7, speed=0.22)
        c.text(TRACK_X1, ry - 9, "read → parse → write", 11, REDO,
               True, anchor="rm")
    # archive monitor
    ay = LANES["arch"][0]
    if st["arch"] > 0.9:
        c.text(TRACK_X1, ay - 9, "innodb_redo_log_archive_start()", 10,
               mix(INK, REDO, 0.5), mono=True, anchor="rm")
        c.text(TRACK_X0 + 4, ay + TRACK_DY + 1,
               "server archives redo; else copier reads #innodb_redo", 10,
               MUTED, anchor="lm")
    # data copy lanes
    jobs = DATA_JOBS.get(idx, {})
    for n, k in enumerate(("d1", "d2", "d3")):
        y = LANES[k][0]
        cur = None
        for (f, a, b) in jobs.get(k, []):
            if a <= p <= b:
                cur = (f, (p - a) / (b - a))
        if idx == 2:
            src_y = SRV_ITEMS["innodb"] - 8 + n * 24
        else:
            src_y = SRV_ITEMS["other"]
        path = ortho((sx, src_y), y, (tx, y + TRACK_DY))
        if idx in (2, 3):
            track(c, path, DATA, 1.0 if cur else 0.35)
        if cur:
            tokens(c, path, T, DATA, n=5, speed=0.42, phase=n / 3)
            f, fp = cur
            bx, bw = XB_X + 150, 170
            c.rect(bx, y - 18, bw, 18, fill=PANEL, outline=tint(DATA, 0.5),
                   r=5, width=1)
            c.rect(bx, y - 18, max(10, bw * fp), 18, fill=tint(DATA, 0.65),
                   r=5)
            c.text(bx + 6, y - 9, f, 11, INK, mono=True, anchor="lm")
            c.text(bx + bw - 6, y - 9, "%d%%" % int(fp * 100), 10, MUTED,
                   anchor="rm")


def main_thread_story(c, idx, p, T):
    """Queries the main thread sends to the server."""
    y = LANES["main"][0]
    sx = SRV_X + SRV_W
    bx = XB_X + 150

    def query(lines, t0, t1, color=MAIN):
        if not (t0 <= p <= t1):
            return
        u = (p - t0) / (t1 - t0)
        a = min(ease(u * 6), ease((1 - u) * 6))
        path = [(XB_X + 8, y), (sx + 4, SRV_ITEMS["sql"])]
        c.arrow(path[0][0], path[0][1], path[1][0], path[1][1],
                mix(BG, color, a), 2, 8)
        tokens(c, path, T, color, n=2, speed=0.9, alpha=a)
        bubble(c, bx, y, lines, color, a)

    if idx == 0:
        query(["SHOW VARIABLES", "version check: 8.4 = 8.4"], 0.0, 0.48)
        query(["LOCK INSTANCE FOR BACKUP"], 0.5, 1.0, LOCK)
    elif idx == 1:
        query(["latest checkpoint LSN = %d" % START_LSN,
               "start the redo threads"], 0.0, 1.0)
    elif idx in (2, 3):
        a = ease(p * 6)
        c.text(bx, y - 9, "waits for data threads …", 12,
               mix(BG, MUTED, a), anchor="lm")
    elif idx == 4:
        query(["FLUSH NO_WRITE_TO_BINLOG BINARY LOGS"], 0.0, 0.28)
        query(["SELECT ... FROM", "performance_schema.log_status"], 0.30, 0.55)
        if p > 0.45:
            a = ease((p - 0.45) * 5)
            bubble(c, bx + 10, y + 70,
                   ["LSN            = %d" % STOP_LSN,
                    "LSN_checkpoint = %d" % CKPT_LSN,
                    "binlog.000042 : 157",
                    "GTID  3e11fa47-...:1-571"], SERVER, a, size=11)
        if 0.56 <= p <= 0.72:
            path = ortho((sx, SRV_ITEMS["binlog"]), y + 4,
                         (TG_X + 12, target_y(7)))
            track(c, path, MAIN)
            tokens(c, path, T, MAIN, n=4, speed=0.8)
            c.text(XB_X + 150, y - 9, "copy binlog.000042 up to pos 157", 12,
                   MAIN, anchor="lm")
    elif idx == 5:
        a = ease(p * 6)
        c.text(bx, y - 9, "stop redo copy at LSN %d" % STOP_LSN, 12,
               mix(BG, MAIN, a), True, anchor="lm")
    elif idx == 6:
        query(["UNLOCK INSTANCE"], 0.0, 0.30, LOCK)
        if p > 0.32:
            a = ease((p - 0.32) * 5)
            bubble(c, bx - 60, y + 175,
                   ["xtrabackup_checkpoints",
                    "  backup_type = full-backuped",
                    "  from_lsn = 0",
                    "  to_lsn   = %d   (checkpoint)" % CKPT_LSN,
                    "  last_lsn = %d   (redo stop)" % STOP_LSN],
                   MAIN, a, size=12)


def lsn_ruler(c, idx, p, T):
    y = 548
    x0, x1 = XB_X, TG_X + TG_W
    c.text(SRV_X + 4, y - 14, "LSN timeline", 13, INK, True, anchor="lm")
    c.text(SRV_X + 4, y + 4, "(illustrative values)", 11, MUTED, anchor="lm")
    lo, hi = START_LSN - 30, LSN0 + LSN_RATE * BACKUP_END + 20

    def X(v):
        return x0 + (v - lo) / (hi - lo) * (x1 - x0)

    c.rect(x0, y - 6, x1 - x0, 12, fill=tint(SERVER, 0.9), r=6)
    sl = server_lsn(T)
    c.rect(x0, y - 6, X(sl) - x0, 12, fill=tint(SERVER, 0.6), r=6)
    cl = copied_lsn(T)
    if cl is not None:
        c.rect(X(START_LSN), y - 6, X(cl) - X(START_LSN), 12, fill=REDO, r=6)
    c.circle(X(sl), y, 7, fill=SERVER)
    c.text(X(sl), y + 22, "server LSN %d" % sl, 11, SERVER, True, anchor="mm")
    if cl is not None:
        c.line([(X(START_LSN), y - 16), (X(START_LSN), y + 8)], INK, 2)
        c.text(X(START_LSN) + 4, y - 22, "start = checkpoint %d" % START_LSN,
               11, INK, anchor="lm")
    if T >= T_STATUS:
        xs = X(STOP_LSN)
        c.line([(xs, y - 16), (xs, y + 8)], LOCK, 2)
        c.text(xs - 4, y - 22, "stop = log_status LSN %d" % STOP_LSN, 11,
               LOCK, True, anchor="rm")
    if cl is not None:
        c.text(x0 - 6, y, "redo copied", 11, REDO, True, anchor="rm")


def scene_backup(idx, p, T):
    c = Canvas(W, H, BG)
    draw_server(c, idx, p, T)
    draw_lanes(c, idx, p, T)
    draw_target(c, idx, p, T)
    flows(c, idx, p, T)
    main_thread_story(c, idx, p, T)
    lsn_ruler(c, idx, p, T)
    header(c, idx, p)
    return c


# ---------------------------------------------------------------- scene B
GRID_X, GRID_Y = 300, 150
COLS, ROWS, CELL = 12, 6, 34
TABLES = ["ibdata1", "undo", "mysql.ibd", "orders.ibd", "users.ibd",
          "log.MYD"]
# page LSN after copy: deterministic pseudo-random spread
PAGE_LSN = [[START_LSN + ((r * 7 + k * 13) * 37) % (STOP_LSN - START_LSN)
             for k in range(COLS)] for r in range(ROWS)]
UNDO_CELLS = {(3, 4), (3, 9), (4, 2)}   # rows changed by unfinished trx


def lsn_colour(v):
    f = (v - START_LSN) / (STOP_LSN - START_LSN)
    return mix((255, 236, 210), REDO, 0.15 + 0.75 * f)


def scene_prepare(idx, p, T):
    c = Canvas(W, H, BG)
    k = idx - 7
    panel(c, 16, TOP, 250, BOT - TOP, "Backup directory", TARGET)
    files = ["xtrabackup_logfile", "xtrabackup_checkpoints", "ibdata1",
             "undo_001  undo_002", "mysql.ibd", "db1/orders.ibd",
             "db1/users.ibd", "db1/log.MYD .MYI"]
    for i, f in enumerate(files):
        col = REDO if i == 0 else (MAIN if i == 1 else DATA)
        name = f
        if i == 0 and k >= 0:
            name = "#innodb_redo/#ib_redo0" if k < 3 else "#innodb_redo/*"
        file_chip(c, 28, TOP + 54 + i * 28, name, col, w=226)
    c.text(28, TOP + 54 + 8 * 28 + 8, "incremental: .delta pages", 11, MUTED,
           anchor="lm")
    c.text(28, TOP + 54 + 8 * 28 + 24, "are merged in first", 11, MUTED,
           anchor="lm")
    c.text(28, TOP + 54 + 8 * 28 + 48, "--lock-ddl=REDUCED: .new .ren", 11,
           MUTED, anchor="lm")
    c.text(28, TOP + 54 + 8 * 28 + 64, ".del files are applied first", 11,
           MUTED, anchor="lm")

    panel(c, 284, TOP, 700, BOT - TOP,
          "Embedded InnoDB recovery  (pages coloured by page LSN)", REDO)
    # grid
    roll = ease((p - 0.05) / 0.85) if k == 1 else (1.0 if k > 1 else 0.0)
    for r in range(ROWS):
        c.text(GRID_X + COLS * (CELL + 4) + 12, GRID_Y + r * (CELL + 6) +
               CELL / 2, TABLES[r], 12, INK, mono=True, anchor="lm")
        for col in range(COLS):
            x = GRID_X + col * (CELL + 4)
            y = GRID_Y + r * (CELL + 6)
            v = PAGE_LSN[r][col]
            sweep = (col + r * 0.5) / (COLS + ROWS * 0.5)
            here = 1.0 if roll >= 1 else ease((roll - sweep * 0.8) * 5)
            fill = mix(lsn_colour(v), lsn_colour(STOP_LSN), here)
            c.rect(x, y, CELL, CELL, fill=fill, r=5)
            undo = (r, col) in UNDO_CELLS
            if undo and k >= 1 and not (k >= 2 and p > 0.55) and k < 3:
                if k == 1 and here < 0.5:
                    continue
                c.rect(x + 3, y + 3, CELL - 6, CELL - 6, outline=LOCK, r=4,
                       width=2)
                c.text(x + CELL / 2, y + CELL / 2, "trx", 10, LOCK, True,
                       anchor="mm")
    gy = GRID_Y + ROWS * (CELL + 6) + 16
    # legend
    c.rect(GRID_X, gy, 160, 12, fill=lsn_colour(START_LSN), r=4)
    for i in range(16):
        c.rect(GRID_X + i * 10, gy, 10, 12,
               fill=lsn_colour(START_LSN + i / 15 * (STOP_LSN - START_LSN)))
    c.text(GRID_X, gy + 24, "older page", 11, MUTED, anchor="lm")
    c.text(GRID_X + 160, gy + 24, "page LSN = %d" % STOP_LSN, 11, MUTED,
           anchor="rm")

    msg_y = gy + 62
    if k == 0:
        a = ease(p * 4)
        bubble(c, GRID_X, msg_y, [
            "Pages were copied at different moments, so their LSNs differ.",
            "xtrabackup_logfile is used as the redo log of this InnoDB."],
            REDO, a, size=12, mono=False)
        path = [(254, TOP + 54), (GRID_X - 14, TOP + 54),
                (GRID_X - 14, GRID_Y + ROWS * (CELL + 6))]
        track(c, path, REDO, a)
    elif k == 1:
        path = [(254, TOP + 54), (GRID_X - 14, TOP + 54),
                (GRID_X - 14, GRID_Y + ROWS * (CELL + 6))]
        track(c, path, REDO)
        if p < 0.9:
            tokens(c, path, T, REDO, n=5, speed=0.6)
        bubble(c, GRID_X, msg_y, [
            "Redo records from checkpoint %d up to last_lsn %d" % (
                START_LSN, STOP_LSN),
            "are applied to every page that is older than the record."],
            REDO, ease(p * 4), size=12, mono=False)
    elif k == 2:
        bubble(c, GRID_X, msg_y, [
            "Undo logs reverse changes of transactions not committed at",
            "last_lsn.  XA PREPARED stay prepared (--rollback-prepared-trx)."],
            LOCK, ease(p * 4), size=12, mono=False)
    elif k == 3:
        bubble(c, GRID_X, msg_y, [
            "xtrabackup_checkpoints:  backup_type = full-prepared",
            "The backup is consistent at LSN %d: ready to restore." % STOP_LSN],
            DATA, ease(p * 4), size=12, mono=False)
    header(c, idx, p)
    return c


# ---------------------------------------------------------------- scene C
def scene_restore(idx, p, T):
    c = Canvas(W, H, BG)
    LX, LW = 16, 250
    MX, MW = 290, 420
    RX, RW = 734, 250
    panel(c, LX, TOP, LW, BOT - TOP, "Prepared backup", TARGET)
    panel(c, MX, TOP, MW, BOT - TOP, "xtrabackup --copy-back  (threads)", DATA)
    panel(c, RX, TOP, RW, BOT - TOP, "datadir  (must be empty)", SERVER)
    bl, br = (LX + LW + MX) / 2, (MX + MW + RX) / 2
    order = ["undo_001  undo_002", "#innodb_redo/", "ibdata1",
             "binlog.000042 .index", "mysql.ibd", "db1/orders.ibd",
             "db1/users.ibd", "db1/log.MYD .MYI"]
    windows = [(0.03, 0.13), (0.13, 0.19), (0.19, 0.31), (0.31, 0.43),
               (0.47, 0.80), (0.47, 0.70), (0.47, 0.62), (0.70, 0.90)]
    lane_of = [0, 0, 0, 0, 1, 2, 3, 2]
    lanes = [(150, "Main thread", MAIN, "1-4 in this order"),
             (240, "Copy thread #1", DATA, ""),
             (300, "Copy thread #2", DATA, "--parallel=3"),
             (360, "Copy thread #3", DATA, "")]
    busy = [False] * 4
    for i in range(len(order)):
        if windows[i][0] <= p < windows[i][1]:
            busy[lane_of[i]] = True
    for j, (y, lbl, col, note) in enumerate(lanes):
        a = 1.0 if busy[j] else 0.35
        c.rect(MX + 8, y - 21, MW - 16, 42, fill=mix(BG, tint(col, 0.9), a),
               r=8)
        c.circle(MX + 22, y - 9, 5, fill=mix(LINE, col, a))
        c.text(MX + 34, y - 9, lbl, 13, mix(LINE, INK, a), a > 0.9,
               anchor="lm")
        if note:
            c.text(MX + MW - 16, y - 9, note, 11, mix(LINE, col, a),
                   mono=note.startswith("--"), anchor="rm")
    for i, f in enumerate(order):
        y = TOP + 54 + i * 32
        a0, a1 = windows[i]
        n = i + 1 if i < 4 else 5
        file_chip(c, LX + 12, y, f, DATA, w=LW - 50)
        c.badge(LX + LW - 22, y, n, (255, 255, 255),
                MAIN if n < 5 else DATA, r=10)
        if p >= a1:
            file_chip(c, RX + 12, y, f, SERVER, w=RW - 48)
            c.text(RX + RW - 18, y, "✓", 14, DATA, True, anchor="mm")
        else:
            c.rect(RX + 12, y - 10, RW - 48, 20, outline=LINE, r=5, width=1)
        if a0 <= p < a1:
            ly, _, col, _ = lanes[lane_of[i]]
            ty = ly + TRACK_DY
            path = [(LX + LW, y), (bl, y), (bl, ty), (MX + MW - 16, ty),
                    (br, ty), (br, y), (RX + 12, y)]
            track(c, path, col)
            tokens(c, path, T, col, n=4, speed=0.7, phase=i / 8)
            u = (p - a0) / (a1 - a0)
            bx, bw = MX + 168, 150
            c.rect(bx, ly - 18, bw, 18, fill=PANEL, outline=tint(col, 0.5),
                   r=5, width=1)
            c.rect(bx, ly - 18, max(10, bw * u), 18, fill=tint(col, 0.65), r=5)
            c.text(bx + 6, ly - 9, f.split()[0], 11, INK, mono=True,
                   anchor="lm")
    bubble(c, MX + 16, BOT - 70, ["Compressed or encrypted backup?",
                                   "Run --decompress / --decrypt first:",
                                   "copy-back skips .zst .lz4 .xbcrypt files."],
           LOCK, ease(p * 4), size=12, mono=False)
    header(c, idx, p)
    return c


# ---------------------------------------------------------------- driver
def render(idx, p, T):
    scene = STEPS[idx][0]
    if scene == "backup":
        return scene_backup(idx, p, T).done()
    if scene == "prepare":
        return scene_prepare(idx, p, T).done()
    return scene_restore(idx, p, T).done()


def build_palette():
    cols = []
    actors = [SERVER, MAIN, REDO, DATA, SINK, TARGET, LOCK]
    for a in actors:
        for k in range(10):           # towards the background / white
            cols.append(mix(a, BG, k / 10))
        for k in range(1, 5):         # towards ink (text on tints)
            cols.append(mix(a, INK, k / 5))
    for k in range(24):               # greys for text and lines
        cols.append(mix(INK, BG, k / 23))
    for k in range(8):
        cols.append(mix(LINE, (255, 255, 255), k / 7))
    # page-LSN ramp of the prepare scene
    for k in range(16):
        cols.append(lsn_colour(START_LSN + k / 15 * (STOP_LSN - START_LSN)))
    cols.append((255, 255, 255))
    cols = list(dict.fromkeys(cols))[:256]
    flat = [v for c in cols for v in c]
    flat += flat[:3] * (256 - len(cols))
    p = Image.new("P", (1, 1))
    p.putpalette(flat)
    return p


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fps", type=float, default=8)
    ap.add_argument("--out", default=os.path.join(HERE,
                                                  "xtrabackup-how-it-works.gif"))
    ap.add_argument("--still", default=os.path.join(HERE,
                                                    "xtrabackup-backup-final.png"))
    args = ap.parse_args()

    frames, durs = [], []
    hold = 1.2  # seconds held still at the end of each step
    for idx, (_, _, _, sec) in enumerate(STEPS):
        n = max(2, int(round((sec) * args.fps)))
        for f in range(n):
            p = f / (n - 1)
            T = STARTS[idx] + p * sec
            frames.append(render(idx, p, T))
            durs.append(int(1000 / args.fps))
        durs[-1] += int(hold * 1000)

    # Stills: end of backup (step 7) and the very last frame.
    render(6, 1.0, STARTS[6] + STEPS[6][3]).save(args.still)
    frames[-1].save(os.path.join(HERE, "xtrabackup-final-frame.png"))

    # One fixed palette built from the actor colours: every actor keeps its
    # exact hue in every frame, and anti-aliased edges map to its ramps.
    pal = build_palette()
    q = [fr.quantize(palette=pal, dither=Image.Dither.NONE) for fr in frames]
    q[0].save(args.out, save_all=True, append_images=q[1:], duration=durs,
              loop=0, optimize=True, disposal=1)
    print("frames=%d  seconds=%.1f  size=%.0f KB  -> %s" % (
        len(frames), sum(durs) / 1000, os.path.getsize(args.out) / 1024,
        args.out))


if __name__ == "__main__":
    main()
