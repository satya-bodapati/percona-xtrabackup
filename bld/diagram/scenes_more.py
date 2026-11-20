"""More scenes: incremental backup (full scan / page tracking), incremental
prepare chain, reduced-lock backup and reduced-lock prepare.

Same visual language as make_gif.py (colours, panels, lanes, live tokens).
Facts behind every step: NOTES.md sections I, T, J, L, M, K.
Each scene is a list of steps (title, subtitle, seconds) plus a
draw function scene(idx, p, T) -> Canvas, where p is the progress 0..1
inside step idx and T the time in seconds since the GIF started.
"""
from gfx import Canvas, ease, lerp, mix
from make_gif import (W, H, BG, INK, MUTED, LINE, PANEL, SERVER, MAIN, REDO,
                      DATA, SINK, TARGET, LOCK, TOP, BOT, TRACK_DY, tint,
                      panel, file_chip, bubble, tokens, track)

# ---------------------------------------------------------------- geometry
LX, LW = 16, 214
MX, MW = 254, 412
RX, RW = 690, 294
BL = (LX + LW + MX) / 2
BR = (MX + MW + RX) / 2
TX0, TX1 = MX + 16, MX + MW - 16
SAY_X = MX + 168
WHITE = (255, 255, 255)
TERM = (40, 44, 52)


def win(p, a, b):
    """Progress inside window [a, b] of a step, clamped to 0..1."""
    return max(0.0, min(1.0, (p - a) / (b - a)))


def fade(p, a, b, edge=0.12):
    """1 inside [a, b], fading in and out over `edge` of the window."""
    if p < a or p > b:
        return 0.0
    u = (p - a) / (b - a)
    return min(ease(u / edge), ease((1 - u) / edge))


def wire(src, lane_y, dst=None, rev=False):
    """Orthogonal wire through a lane track, like the backup scene."""
    ty = lane_y + TRACK_DY
    if not rev:
        pts = [src, (BL, src[1]), (BL, ty), (TX1, ty)]
        if dst is None:
            return pts
        return pts + [(BR, ty), (BR, dst[1]), dst]
    return [src, (BR, src[1]), (BR, ty), (TX0, ty), (BL, ty), (BL, dst[1]),
            dst]


def flow(c, pts, T, color, n=4, speed=0.4, phase=0.0):
    track(c, pts, color)
    tokens(c, pts, T, color, n=n, speed=speed, phase=phase)


def lanes(c, spec, active, title, col, x=MX, w=MW):
    panel(c, x, TOP, w, BOT - TOP, title, col)
    for key, (y, label, lc) in spec.items():
        a = 1.0 if active.get(key) else 0.3
        c.rect(x + 8, y - 21, w - 16, 42, fill=mix(BG, tint(lc, 0.9), a), r=8)
        c.circle(x + 22, y - 9, 5, fill=mix(LINE, lc, a))
        c.text(x + 34, y - 9, label, 13, mix(LINE, INK, a), a > 0.9,
               anchor="lm")
        if key != "main":
            c.line([(x + 16, y + TRACK_DY), (x + w - 16, y + TRACK_DY)],
                   mix(BG, lc, 0.25 * a + 0.05), 2)


def say(c, y, txt, col, a=1.0, x=SAY_X):
    if a > 0:
        c.text(x, y - 9, txt, 11, mix(BG, col, a), True, anchor="lm")


def progress(c, y, name, u, col, x=SAY_X, w=170):
    c.rect(x, y - 18, w, 18, fill=PANEL, outline=tint(col, 0.5), r=5, width=1)
    c.rect(x, y - 18, max(10, w * u), 18, fill=tint(col, 0.65), r=5)
    c.text(x + 6, y - 9, name, 11, INK, mono=True, anchor="lm")
    c.text(x + w - 6, y - 9, "%d%%" % int(u * 100), 10, MUTED, anchor="rm")


def query(c, lane_y, sql_y, lines, p, t0, t1, T, color=MAIN, bx=SAY_X):
    """Main thread sends SQL to the server (arrow + tokens + bubble)."""
    if not (t0 <= p <= t1):
        return
    a = fade(p, t0, t1, 0.15)
    src, dst = (MX + 8, lane_y), (LX + LW + 4, sql_y)
    c.arrow(src[0], src[1], dst[0], dst[1], mix(BG, color, a), 2, 8)
    tokens(c, [src, dst], T, color, n=2, speed=0.9, alpha=a)
    bubble(c, bx, lane_y + 2, lines, color, a)


def header(c, steps, idx, p, tag, col):
    title, sub, _ = steps[idx]
    c.rect(0, 0, W, 64, fill=PANEL)
    c.line([(0, 64), (W, 64)], LINE, 1)
    c.badge(36, 32, idx + 1, WHITE, col, r=19)
    a = ease(p * 5)
    c.text(66, 22, title, 21, mix(BG, INK, a), True, anchor="lm")
    c.text(66, 46, sub, 14, mix(BG, MUTED, a), anchor="lm")
    x = W - 16
    for i in range(len(steps) - 1, -1, -1):
        r = 5 if i != idx else 7
        c.circle(x - r, 22, r, fill=col if i <= idx else LINE)
        x -= 2 * r + 5
    c.text(W - 16, 48, tag, 12, col, True, anchor="rm")


def cmdline(c, txt, note=None):
    y = 528
    c.rect(16, y - 16, W - 32, 32, fill=TERM, r=8)
    c.text(30, y, "$", 13, mix(DATA, BG, 0.3), True, mono=True, anchor="lm")
    c.text(46, y, txt, 13, mix(INK, BG, 0.9), mono=True, anchor="lm")
    if note:
        c.text(W - 30, y, note, 11, mix(INK, BG, 0.6), anchor="rm")


def row_y(i, top=TOP + 50, step=27):
    return top + i * step


def target_rows(c, rows, idx, p, x=RX, w=RW, top=TOP + 50, step=27):
    """rows: (name, step, threshold, colour[, disappear (step, thr)])."""
    for i, r in enumerate(rows):
        name, si, th, col = r[:4]
        y = row_y(i, top, step)
        shown = idx > si or (idx == si and p >= th)
        if shown:
            age = (p - th) if idx == si else 10
            a = ease(age * 5)
            file_chip(c, x + 14 + (1 - a) * 20, y, name, col, w=w - 56,
                      alpha=a, size=11)
            c.text(x + w - 22, y, "✓", 14, mix(BG, DATA, a), True,
                   anchor="mm")
        else:
            c.rect(x + 14, y - 10, w - 56, 20, outline=LINE, r=5, width=1)


def lsn_c(v, lo=880, hi=2010):
    f = max(0.0, min(1.0, (v - lo) / (hi - lo)))
    return mix((255, 236, 210), REDO, 0.15 + 0.75 * f)


# ======================================================================
# Incremental backup (shared by full-scan and page-tracking variants)
# ======================================================================
FROM_LSN = 1386          # full/ to_lsn = this backup's from_lsn
INC_CKPT = 1655          # checkpoint when this backup starts
INC_TO, INC_LAST = 1702, 1718

ORD_N = 16
ORD_CHANGED = {1: 1544, 4: 1470, 5: 1611, 9: 1402, 12: 1590, 14: 1433}
USR_N = 8
USR_CHANGED = {2: 1520, 6: 1641}


def old_lsn(i, n):
    return 900 + (i * 137 + n * 31) % 470


ORD_LSN = [ORD_CHANGED.get(i, old_lsn(i, 1)) for i in range(ORD_N)]
USR_LSN = [USR_CHANGED.get(i, old_lsn(i, 2)) for i in range(USR_N)]

IB_SQL_Y = 136
IB_REDO_Y = 192
IB_ORD_Y = 240          # top of the first page row
IB_USR_Y = 314
IB_SYS_Y = 368
IB_OTHER_Y = 410
IB_BINLOG_Y = 452

IB_LANES = {
    "main": (136, "Main thread", MAIN),
    "redo": (196, "Redo copier", REDO),
    "d1": (258, "Data copy #1", DATA),
    "d2": (314, "Data copy #2", DATA),
    "d3": (370, "Data copy #3", DATA),
}

IB_ROWS = [
    ("xtrabackup_logfile", 1, 0.35, REDO),
    ("db1/orders.ibd.delta  .meta", 2, 0.10, DATA),
    ("db1/users.ibd.delta   .meta", 2, 0.16, DATA),
    ("ibdata1.delta  .meta", 2, 0.06, DATA),
    ("undo_001.delta  .meta", 2, 0.33, DATA),
    ("mysql.ibd.delta  .meta", 2, 0.60, DATA),
    ("db1/log.MYD .MYI .sdi", 4, 0.30, DATA),
    ("binlog.000043 + .index", 4, 0.55, MAIN),
    ("xtrabackup_checkpoints", 4, 0.82, MAIN),
    ("xtrabackup_info", 4, 0.88, MAIN),
]

STEPS_IBS = [
    ("Find where the last backup ended",
     "--incremental-basedir: the base backup's to_lsn becomes this from_lsn",
     7.0),
    ("Lock and copy the redo log, as in a full backup",
     "Redo from the latest checkpoint goes to xtrabackup_logfile", 6.0),
    ("Read every page, keep only the changed ones",
     "A page goes to the .delta only if its page LSN >= from_lsn (%d)"
     % FROM_LSN, 12.0),
    ("Inside a .delta and a .meta file",
     "A header page lists the page numbers; the page images follow", 9.5),
    ("Finish exactly like a full backup",
     "Non-InnoDB files in full, log_status, stop redo, unlock, metadata",
     8.0),
]

STEPS_IBT = [
    ("Find where the last backup ended",
     "Same from_lsn as without page tracking: the base backup's to_lsn",
     6.5),
    ("Lock and copy the redo log, as in a full backup",
     "Redo starts at checkpoint %d; changes after it come from the redo"
     % INC_CKPT, 5.5),
    ("Ask the server which pages changed",
     "The mysqlbackup component tracked every page written since from_lsn",
     12.0),
    ("Read only the changed pages",
     "Unchanged pages are never read; a table with no change is skipped",
     11.0),
    ("Inside a .delta and a .meta file",
     "The same format as a full-scan incremental", 7.5),
    ("Finish exactly like a full backup",
     "Non-InnoDB files in full, log_status, stop redo, unlock, metadata",
     7.5),
]


def ib_page_pos(f, i):
    if f == "orders":
        return LX + 14 + (i % 8) * 24, IB_ORD_Y + (i // 8) * 26
    return LX + 14 + i * 24, IB_USR_Y


def ib_scene(kind, idx, p, T):
    """kind = 'scan' (full scan) or 'tpt' (page tracking)."""
    steps = STEPS_IBS if kind == "scan" else STEPS_IBT
    # map to logical stages
    if kind == "scan":
        stage = ["from", "redo", "read", "delta", "finish"][idx]
    else:
        stage = ["from", "redo", "track", "read", "delta", "finish"][idx]
    c = Canvas(W, H, BG)
    sx = LX + LW
    # --------------------------------------------------- server
    panel(c, LX, TOP, LW, BOT - TOP, "MySQL server  (online)", SERVER)
    x, iw = LX + 12, LW - 24
    c.rect(x, IB_SQL_Y - 16, iw, 32, fill=tint(SERVER, 0.9), r=8)
    c.text(x + 10, IB_SQL_Y - 6, "SQL connection", 13, INK, True, anchor="lm")
    c.text(x + 10, IB_SQL_Y + 8, "DML keeps running", 11, MUTED, anchor="lm")
    locked = not (stage == "from" and p <= 0.62) and \
        not (stage == "finish" and p >= 0.72)
    c.pill(LX + LW / 2, IB_SQL_Y + 32,
           "BACKUP LOCK: DDL blocked" if locked else "no backup lock", 11,
           WHITE if locked else MUTED, LOCK if locked else tint(SINK, 0.8))
    file_chip(c, x, IB_REDO_Y + 12, "#innodb_redo", SERVER, w=iw, size=11)
    known = not (stage == "from" and p < 0.45)
    tracked = kind == "tpt" and (stage in ("read", "delta", "finish") or
                                 (stage == "track" and p > 0.62))
    c.text(x, IB_ORD_Y - 12, "db1/orders.ibd  (16 pages)", 11, INK, True,
           anchor="lm")
    c.text(x, IB_USR_Y - 12, "db1/users.ibd  (8 pages)", 11, INK, True,
           anchor="lm")
    # pages: visited/kept state comes from the read stage
    rd = read_state(kind, stage, p)
    for f, n, lsns, ch in (("orders", ORD_N, ORD_LSN, ORD_CHANGED),
                           ("users", USR_N, USR_LSN, USR_CHANGED)):
        for i in range(n):
            px, py = ib_page_pos(f, i)
            changed = i in ch
            if not known:
                fill = tint(SERVER, 0.82)
            else:
                fill = REDO if changed else tint(SERVER, 0.82)
            st = rd.get((f, i))
            outline, wdt = None, 2
            if st == "cur":
                outline = INK
            c.rect(px, py, 22, 22, fill=fill, r=4, outline=outline, width=wdt)
            if st == "kept":
                c.text(px + 11, py + 11, "✓", 12, WHITE, True, anchor="mm")
            elif st == "skip":
                c.line([(px + 5, py + 11), (px + 17, py + 11)], MUTED, 2)
            elif st == "notread":
                c.rect(px + 3, py + 3, 16, 16, outline=tint(SINK, 0.4), r=3,
                       width=1)
            if tracked and changed:
                c.circle(px + 19, py + 3, 4, fill=MAIN)
    file_chip(c, x, IB_SYS_Y, "ibdata1  undo  mysql.ibd", SERVER, w=iw,
              size=11)
    file_chip(c, x, IB_OTHER_Y, ".MYD .MYI .CSV .sdi", SERVER, w=iw, size=11)
    file_chip(c, x, IB_BINLOG_Y, "binlog.000043", SERVER, w=iw, size=11)
    # legend
    ly = 474
    if known:
        c.rect(x, ly, 12, 12, fill=REDO, r=3)
        c.text(x + 16, ly + 6, "LSN ≥ %d" % FROM_LSN, 10, INK, anchor="lm")
        c.rect(x + 98, ly, 12, 12, fill=tint(SERVER, 0.82), r=3)
        c.text(x + 114, ly + 6, "older", 10, INK, anchor="lm")
        if tracked:
            c.circle(x + 160, ly + 6, 4, fill=MAIN)
            c.text(x + 167, ly + 6, "tracked", 10, INK, anchor="lm")

    # --------------------------------------------------- threads
    act = {"main": True}
    redo_on = stage in ("read", "delta", "track") or (stage == "redo" and p > 0.3) or \
        (stage == "finish" and p < 0.62)
    act["redo"] = redo_on
    for d in ("d1", "d2", "d3"):
        act[d] = stage == "read" or (stage == "finish" and p < 0.35)
    lanes(c, IB_LANES, act, "xtrabackup --backup  (threads)", MAIN)
    # --------------------------------------------------- target
    panel(c, RX, TOP, RW, BOT - TOP, "inc1/  (incremental backup)", TARGET)
    ridx = {"from": -1, "track": 1, "redo": 1, "read": 2, "delta": 3,
            "finish": 4}[stage]
    target_rows(c, IB_ROWS, ridx, 1.0 if stage == "track" else p)

    # --------------------------------------------------- flows
    my = IB_LANES["main"][0]
    if redo_on:
        ry = IB_LANES["redo"][0]
        path = wire((sx, IB_REDO_Y + 12), ry, (RX + 12, row_y(0)))
        flow(c, path, T, REDO, n=6, speed=0.22)
        say(c, ry, "read → parse → write", REDO)

    if stage == "from":
        lines = ["--incremental-basedir=full/",
                 "full/xtrabackup_checkpoints:",
                 "   to_lsn = %d" % FROM_LSN,
                 "→ copy pages with LSN ≥ %d" % FROM_LSN,
                 "(or give --incremental-lsn=%d)" % FROM_LSN]
        if kind == "tpt":
            lines += ["full/ was also taken with --page-tracking,",
                      "so the server tracks changed pages."]
        bubble(c, SAY_X - 40, my + 80, lines, MAIN, ease((p - 0.05) * 4),
               size=12)
        query(c, my, IB_SQL_Y, ["LOCK INSTANCE FOR BACKUP"], p, 0.62, 1.0, T,
              LOCK)
    elif stage == "track":
        query(c, my, IB_SQL_Y, ["SELECT mysqlbackup_page_track_set(1)",
                                "→ keep tracking, for the NEXT backup"],
              p, 0.0, 0.2, T)
        query(c, my, IB_SQL_Y, ["SELECT mysqlbackup_page_track_",
                                "       get_start_lsn()"], p, 0.22, 0.42, T)
        query(c, my, IB_SQL_Y, ["SELECT mysqlbackup_page_track_",
                                "  get_changed_pages(%d, %d)"
                                % (FROM_LSN, INC_CKPT)], p, 0.44, 0.66, T)
        if p > 0.34:
            bubble(c, MX + 16, 262, [
                "tracking started at LSN 1200 ≤ %d ✓" % FROM_LSN,
                "(started later than from_lsn → full scan)"],
                MAIN, ease((p - 0.34) * 4), size=11)
        if p > 0.58:
            bubble(c, MX + 16, 344, [
                "server writes #meb/<id>.idx: (space, page) pairs",
                "orders: 1 4 5 9 12 14     users: 2 6",
                "range = from_lsn %d .. start checkpoint %d"
                % (FROM_LSN, INC_CKPT)], SERVER, ease((p - 0.58) * 4),
                size=11)
        if p > 0.76:
            bubble(c, MX + 16, 430, [
                "xtrabackup loads it into a map: space → pages",
                "Pages changed after %d: in the copied redo" % INC_CKPT],
                MAIN, ease((p - 0.76) * 4), size=11)
    elif stage == "redo":
        say(c, my, "start checkpoint LSN = %d" % INC_CKPT, MAIN,
            ease((p - 0.2) * 4))
    elif stage == "read":
        ib_read_flows(c, kind, p, T)
        say(c, my, "waits for data threads …", MUTED)
    elif stage == "delta":
        delta_anatomy(c, p, kind)
    elif stage == "finish":
        jobs = [("log.MYD", "d1"), ("log.MYI", "d2"), ("log.sdi", "d3")]
        for n, (f, ln) in enumerate(jobs):
            u = win(p, 0.02, 0.32 - n * 0.05)
            if 0 < u < 1:
                ly_ = IB_LANES[ln][0]
                path = wire((sx, IB_OTHER_Y), ly_, (RX + 12, row_y(6)))
                flow(c, path, T, DATA, n=4, speed=0.45, phase=n / 3)
                progress(c, ly_, f + " (whole file)", u, DATA)
        query(c, my, IB_SQL_Y, ["FLUSH NO_WRITE_TO_BINLOG BINARY LOGS",
                                "SELECT ... performance_schema.log_status"],
              p, 0.34, 0.54, T)
        if 0.54 <= p <= 0.62:
            path = wire((sx, IB_BINLOG_Y), my + 4, (RX + 12, row_y(7)))
            flow(c, path, T, MAIN, n=4, speed=0.8)
        if 0.6 < p < 0.72:
            say(c, IB_LANES["redo"][0] + 22, "stop at log_status LSN %d"
                % INC_LAST, LOCK)
        query(c, my, IB_SQL_Y, ["UNLOCK INSTANCE"], p, 0.70, 0.80, T, LOCK)
        if p > 0.8:
            bubble(c, MX + 30, 330, [
                "inc1/xtrabackup_checkpoints",
                "  backup_type = incremental",
                "  from_lsn = %d" % FROM_LSN,
                "  to_lsn   = %d" % INC_TO,
                "  last_lsn = %d" % INC_LAST],
                MAIN, ease((p - 0.8) * 5), size=12)
    # counters (bottom right)
    if stage in ("read", "delta", "finish"):
        o_read, o_kept, u_read, u_kept = counts(kind, stage, p)
        cy = 418
        c.text(RX + 14, cy, "pages read → written to .delta", 11, INK, True,
               anchor="lm")
        c.text(RX + 14, cy + 20, "orders.ibd  %2d read  → %d" % (o_read, o_kept),
               11, INK, mono=True, anchor="lm")
        c.text(RX + 14, cy + 38, "users.ibd   %2d read  → %d" % (u_read, u_kept),
               11, INK, mono=True, anchor="lm")
        if stage != "read" or p > 0.95:
            note = "I/O like a full backup" if kind == "scan" else \
                "only changed pages read"
            c.text(RX + 14, cy + 58, note, 11,
                   LOCK if kind == "scan" else DATA, True, anchor="lm")
    cmd = "xtrabackup --backup --incremental-basedir=full/ --target-dir=inc1/"
    if kind == "tpt":
        cmd = ("xtrabackup --backup --page-tracking "
               "--incremental-basedir=full/ --target-dir=inc1/")
    cmdline(c, cmd)
    tag = "incremental backup: full scan" if kind == "scan" else \
        "incremental backup: --page-tracking"
    header(c, steps, idx, p, tag, MAIN)
    return c


def ib_order(kind, f):
    """Pages a data thread reads, in order."""
    n = ORD_N if f == "orders" else USR_N
    ch = ORD_CHANGED if f == "orders" else USR_CHANGED
    if kind == "scan":
        return list(range(n))
    return sorted(ch)


def ib_window(kind, f):
    if f == "orders":
        return (0.04, 0.88)
    return (0.10, 0.80)


def read_state(kind, stage, p):
    """(file, page) -> 'cur' | 'kept' | 'skip' | 'notread'."""
    out = {}
    done_all = stage in ("delta", "finish")
    if stage not in ("read", "delta", "finish"):
        return out
    for f in ("orders", "users"):
        n = ORD_N if f == "orders" else USR_N
        ch = ORD_CHANGED if f == "orders" else USR_CHANGED
        order = ib_order(kind, f)
        a, b = ib_window(kind, f)
        u = 1.0 if done_all else win(p, a, b)
        pos = u * len(order)
        for j, pg in enumerate(order):
            if j < int(pos) or u >= 1.0:
                out[(f, pg)] = "kept" if pg in ch else "skip"
            elif j == int(pos):
                out[(f, pg)] = "cur"
        if kind == "tpt":
            for pg in range(n):
                if pg not in ch:
                    out[(f, pg)] = "notread"
    return out


def counts(kind, stage, p):
    res = []
    for f in ("orders", "users"):
        ch = ORD_CHANGED if f == "orders" else USR_CHANGED
        order = ib_order(kind, f)
        a, b = ib_window(kind, f)
        u = 1.0 if stage != "read" else win(p, a, b)
        k = min(len(order), int(u * len(order)))
        visited = order[:k]
        res += [len(visited), sum(1 for v in visited if v in ch)]
    return res


def ib_read_flows(c, kind, p, T):
    sx = LX + LW
    st = read_state(kind, "read", p)
    for f, ln, row in (("orders", "d1", 1), ("users", "d2", 2)):
        cur = [pg for (ff, pg), s in st.items() if ff == f and s == "cur"]
        ly_ = IB_LANES[ln][0]
        ch = ORD_CHANGED if f == "orders" else USR_CHANGED
        lsns = ORD_LSN if f == "orders" else USR_LSN
        if not cur:
            continue
        pg = cur[0]
        px, py = ib_page_pos(f, pg)
        keep = pg in ch
        path = wire((sx, py + 11), ly_, (RX + 12, row_y(row)) if keep else None)
        flow(c, path, T, DATA if keep else SINK, n=4, speed=0.5)
        txt = "p%-2d LSN %d %s %d → %s" % (
            pg, lsns[pg], "≥" if keep else "<", FROM_LSN,
            "keep" if keep else "skip")
        say(c, ly_, txt, DATA if keep else MUTED)
        if kind == "tpt" and pg > 0:
            c.text(TX0 + 4, ly_ + TRACK_DY + 13, "jumps straight to page %d"
                   % pg, 10, MUTED, anchor="lm")
    # d3: system tablespaces
    ly_ = IB_LANES["d3"][0]
    u = win(p, 0.05, 0.85)
    if 0 < u < 1:
        path = wire((sx, IB_SYS_Y), ly_, (RX + 12, row_y(3 + min(2, int(u * 3)))))
        flow(c, path, T, DATA, n=4, speed=0.45, phase=0.3)
        j = min(2, int(u * 3))
        name = ["ibdata1", "undo_001", "mysql.ibd"][j]
        how = "same rule" if kind == "scan" else \
            ("full scan" if j == 2 else "tracked pages")
        progress(c, ly_, "%s (%s)" % (name, how), (u * 3) % 1.0, DATA,
                 w=200)
    # rule bubble
    if kind == "scan":
        lines = ["Write filter, for every page read:",
                 "keep if page LSN ≥ from_lsn %d" % FROM_LSN,
                 "Every page is READ: same I/O as a full backup;",
                 "only the changed ones are WRITTEN."]
    else:
        lines = ["Read filter: only pages in the server's list",
                 "(nearby pages merged into one read).",
                 "Full scan anyway: mysql.ibd and tables with",
                 "an index build or encryption change."]
    bubble(c, MX + 16, 446, lines, DATA, ease((p - 0.15) * 4), size=11,
           mono=False)


def delta_anatomy(c, p, kind):
    """Zoomed .delta and .meta layout drawn over the thread panel."""
    x0, y0, w, h = MX + 8, TOP + 36, MW - 16, BOT - TOP - 44
    a = ease(p * 4)
    c.rect(x0, y0, w, h, fill=mix(BG, PANEL, a), outline=mix(BG, DATA, a),
           r=10, width=2)
    c.text(x0 + 12, y0 + 18, "db1/orders.ibd.delta", 14, mix(BG, INK, a),
           True, mono=True, anchor="lm")
    # header page cells
    pages = sorted(ORD_CHANGED)
    cells = ["XTRA"] + [str(v) for v in pages] + ["FFFFFFFF"]
    cx, cy = x0 + 12, y0 + 52
    c.text(cx, cy - 14, "header page (4-byte slots)", 11, mix(BG, MUTED, a),
           anchor="lm")
    for i, t in enumerate(cells):
        ua = ease((p - 0.08 - i * 0.04) * 6)
        cw = 52 if i == 0 else (78 if t == "FFFFFFFF" else 30)
        col = MAIN if i == 0 else (SINK if t == "FFFFFFFF" else DATA)
        c.rect(cx, cy, cw, 26, fill=mix(BG, tint(col, 0.75), ua),
               outline=mix(BG, col, ua), r=4, width=1)
        c.text(cx + cw / 2, cy + 13, t, 11, mix(BG, INK, ua), True,
               mono=True, anchor="mm")
        cx += cw + 3
    # page images
    py = cy + 58
    c.text(x0 + 12, py - 14, "then the page images, in the same order",
           11, mix(BG, MUTED, a), anchor="lm")
    px = x0 + 12
    for i, pg in enumerate(pages):
        ua = ease((p - 0.40 - i * 0.04) * 6)
        c.rect(px, py, 56, 44, fill=mix(BG, tint(REDO, 0.55), ua),
               outline=mix(BG, REDO, ua), r=5, width=1)
        c.text(px + 28, py + 14, "page %d" % pg, 11, mix(BG, INK, ua), True,
               anchor="mm")
        c.text(px + 28, py + 31, "16 KB", 10, mix(BG, MUTED, ua),
               anchor="mm")
        px += 62
    # notes
    nb = ease((p - 0.62) * 5)
    ny = py + 70
    for i, t in enumerate([
            "A block: 1 header page + up to page_size/4 − 1 pages.",
            "Magic \"xtra\" = more blocks follow, \"XTRA\" = last block.",
            "prepare writes each page at offset page_no × page_size."]):
        c.text(x0 + 12, ny + i * 18, t, 11, mix(BG, INK, nb), anchor="lm")
    # .meta card
    mb = ease((p - 0.75) * 5)
    bubble(c, x0 + 12, ny + 96, [
        "db1/orders.ibd.meta",
        "  page_size = 16384",
        "  zip_size = 0",
        "  space_id = 14",
        "  space_flags = ..."], TARGET, mb, size=11)
    if kind == "tpt":
        c.text(x0 + w - 12, ny + 96, "identical with", 11, mix(BG, MUTED, mb),
               anchor="rm")
        c.text(x0 + w - 12, ny + 112, "or without page tracking", 11,
               mix(BG, MUTED, mb), anchor="rm")


def scene_inc_scan(idx, p, T):
    return ib_scene("scan", idx, p, T)


def scene_inc_tpt(idx, p, T):
    return ib_scene("tpt", idx, p, T)


# ======================================================================
# Incremental prepare chain
# ======================================================================
STEPS_IP = [
    ("Prepare the full backup, redo only",
     "--apply-redo-only: roll forward, but do NOT roll back open transactions",
     9.0),
    ("Check that inc1 continues full/",
     "full/ must be log-applied, and its to_lsn must equal inc1's from_lsn",
     7.0),
    ("Write inc1's changed pages into full/",
     "--parallel threads read each .delta and write every page at its place",
     10.0),
    ("Apply inc1's redo, still redo only",
     "inc1/xtrabackup_logfile is replayed on full/; still no rollback", 8.5),
    ("Last incremental: prepare without --apply-redo-only",
     "inc2 pages, inc2 redo, then roll back unfinished transactions", 13.0),
]

IP_LANES = {
    "main": (136, "Main thread", MAIN),
    "d1": (196, "Delta apply #1", DATA),
    "d2": (240, "Delta apply #2", DATA),
    "d3": (284, "Delta apply #3", DATA),
    "redo": (348, "Redo apply", REDO),
    "rb": (410, "Rollback thread", LOCK),
}

# page LSNs of full/db1/orders.ibd through the chain
BASE = [old_lsn(i, 1) for i in range(16)]
FULL_REDO = {2: 1352, 8: 1371}
INC1_DELTA = dict(ORD_CHANGED)
INC1_REDO = {3: 1680, 4: 1697, 12: 1716}
INC2_DELTA = {0: 1760, 5: 1822, 7: 1905, 15: 1733, 12: 1870}
INC2_REDO = {7: 1975, 10: 1990}
RB_PAGE = (7, 2010)
INC2_TO, INC2_LAST = 1960, 1990
FULL_TO, FULL_LAST = FROM_LSN, 1398

# (stage, step, p-window) for each change; source label
IP_EVENTS = (
    [("full redo", 0, 0.15, 0.65, pg, v) for pg, v in FULL_REDO.items()] +
    [("inc1 delta", 2, 0.08, 0.80, pg, v) for pg, v in INC1_DELTA.items()] +
    [("inc1 redo", 3, 0.15, 0.70, pg, v) for pg, v in INC1_REDO.items()] +
    [("inc2 delta", 4, 0.03, 0.26, pg, v) for pg, v in INC2_DELTA.items()] +
    [("inc2 redo", 4, 0.30, 0.50, pg, v) for pg, v in INC2_REDO.items()] +
    [("rollback", 4, 0.58, 0.80, RB_PAGE[0], RB_PAGE[1])])


def ip_event_time(ev):
    """Moment (step, p) at which this event lands, spread in its window."""
    same = [e for e in IP_EVENTS if e[0] == ev[0]]
    j = same.index(ev)
    a, b = ev[2], ev[3]
    return ev[1], a + (b - a) * (j + 0.5) / len(same)


def ip_page(i, idx, p):
    """(lsn, source, active-colour or None) of page i at (idx, p)."""
    v, src, hot = BASE[i], "full", None
    for ev in IP_EVENTS:
        if ev[4] != i:
            continue
        st, t = ip_event_time(ev)
        if idx > st or (idx == st and p >= t):
            v, src = ev[5], ev[0]
            if idx == st and p - t < 0.08:
                hot = {"delta": DATA, "redo": REDO,
                       "rollback": LOCK}[ev[0].split()[-1]]
    return v, src, hot


def ip_meta(idx, p):
    if idx == 0:
        return ("log-applied" if p > 0.85 else "full-backuped", FULL_TO,
                FULL_LAST)
    if idx < 3 or (idx == 3 and p < 0.85):
        return ("log-applied", FULL_TO, FULL_LAST)
    if idx == 3 or (idx == 4 and p < 0.86):
        return ("log-applied", INC_TO, INC_LAST)
    return ("full-prepared", INC2_TO, INC2_LAST)


def ip_cards(c, idx, p):
    x, w = LX + 10, LW - 20
    btype, to, last = ip_meta(idx, p)
    cards = [
        ("full/  (the target)", ["backup_type", btype, "to_lsn = %d" % to],
         MAIN, 122),
        ("inc1/", ["from %d → to %d" % (FROM_LSN, INC_TO),
                   "*.delta  *.meta", "xtrabackup_logfile"], TARGET, 244),
        ("inc2/", ["from %d → to %d" % (INC_TO, INC2_TO),
                   "*.delta  *.meta", "xtrabackup_logfile"], TARGET, 366),
    ]
    hot = {0: 0, 1: 1, 2: 1, 3: 1, 4: 2}[idx]
    for i, (title, lines, col, y) in enumerate(cards):
        on = i == 0 or i == hot
        oc = col if on else LINE
        c.rect(x, y, w, 108, fill=PANEL if on else BG, outline=oc, r=8,
               width=2 if on else 1)
        c.text(x + 10, y + 16, title, 13, INK if on else MUTED, True,
               mono=True, anchor="lm")
        for j, t in enumerate(lines):
            c.text(x + 10, y + 40 + j * 20, t, 11,
                   INK if on else MUTED, j == 1 and i == 0, mono=True,
                   anchor="lm")
    # LSN chain check (step 2)
    if idx == 1:
        a = ease((p - 0.2) * 4)
        y1, y2 = 122 + 80, 244 + 40
        c.line([(x + w - 8, y1), (x + w + 4, y1), (x + w + 4, y2),
                (x + w - 8, y2)], mix(BG, DATA, a), 2)
        c.text(x + w - 4, (y1 + y2) / 2, "=", 16, mix(BG, DATA, a), True,
               anchor="rm")
    return {0: 122, 1: 244, 2: 366}


def scene_inc_prepare(idx, p, T):
    c = Canvas(W, H, BG)
    panel(c, LX, TOP, LW, BOT - TOP, "Backups on disk", TARGET)
    cards = ip_cards(c, idx, p)
    # ------------------------------------------------ threads
    act = {"main": True}
    dwin = {2: (0.05, 0.85), 4: (0.0, 0.29)}.get(idx)
    for d in ("d1", "d2", "d3"):
        act[d] = dwin is not None and dwin[0] <= p <= dwin[1]
    act["redo"] = (idx == 0 and p < 0.75) or (idx == 3 and p < 0.8) or \
        (idx == 4 and 0.28 <= p <= 0.55)
    act["rb"] = idx == 4 and 0.55 <= p <= 0.84
    lanes(c, IP_LANES, act, "xtrabackup --prepare  (threads)", REDO)
    # ------------------------------------------------ target pages
    panel(c, RX, TOP, RW, BOT - TOP, "full/db1/orders.ibd  (pages)", MAIN)
    gx, gy = RX + 12, TOP + 42
    for i in range(16):
        v, src, hot = ip_page(i, idx, p)
        x = gx + (i % 4) * 68
        y = gy + (i // 4) * 50
        c.rect(x, y, 64, 44, fill=lsn_c(v), r=6,
               outline=hot if hot else None, width=3)
        c.text(x + 5, y + 10, "p%d" % i, 10, INK, True, anchor="lm")
        c.text(x + 59, y + 10, src.split()[0] if src != "full" else "", 9,
               INK, anchor="rm")
        c.text(x + 32, y + 30, str(v), 12, INK, True, mono=True, anchor="mm")
    btype, to, last = ip_meta(idx, p)
    by = 352
    c.rect(RX + 12, by, RW - 24, 100, fill=tint(MAIN, 0.92), r=8)
    c.text(RX + 22, by + 16, "full/xtrabackup_checkpoints", 12, INK, True,
           mono=True, anchor="lm")
    for j, t in enumerate(["backup_type = " + btype,
                           "to_lsn   = %d" % to, "last_lsn = %d" % last]):
        c.text(RX + 22, by + 40 + j * 20, t, 12,
               LOCK if (j == 0 and btype == "full-prepared") else INK,
               j == 0, mono=True, anchor="lm")
    c.text(RX + 14, 470, "colour = page LSN   (label = where", 10, MUTED,
           anchor="lm")
    c.text(RX + 14, 484, "the latest version came from)", 10, MUTED,
           anchor="lm")

    # ------------------------------------------------ flows
    my = IP_LANES["main"][0]

    def page_xy(i):
        return gx + (i % 4) * 68, gy + (i // 4) * 50 + 22

    def card_src(card, line):
        return (LX + LW, cards[card] + 40 + line * 20)

    def land(stage_name, lane, color, src):
        for ev in IP_EVENTS:
            if ev[0] != stage_name:
                continue
            st, t = ip_event_time(ev)
            if st == idx and t - 0.14 <= p <= t:
                x, y = page_xy(ev[4])
                path = wire(src, IP_LANES[lane][0], (RX + 8, y))
                flow(c, path, T, color, n=3, speed=0.55)
                return ev
        return None

    if idx == 0:
        say(c, my, "crash recovery on full/", MAIN)
        ev = land("full redo", "redo", REDO, card_src(0, 2))
        if p < 0.75:
            say(c, IP_LANES["redo"][0], "scan → hash → read → apply", REDO)
        if p > 0.55:
            bubble(c, MX + 30, 255, [
                "Stop after the redo. No rollback:",
                "a transaction open at this point may commit",
                "in inc1, and inc1's redo expects the pages",
                "exactly as the backup left them."], REDO,
                ease((p - 0.55) * 4), size=12, mono=False)
    elif idx == 1:
        say(c, my, "read both xtrabackup_checkpoints", MAIN)
        bubble(c, MX + 24, 250, [
            "full/  backup_type = log-applied   ✓",
            "full/ to_lsn %d = inc1/ from_lsn %d ✓" % (FROM_LSN, FROM_LSN),
            "",
            "Wrong order or a missing incremental:",
            "error, nothing is changed."], MAIN, ease((p - 0.1) * 4),
            size=12)
    elif idx in (2, 4):
        card = 1 if idx == 2 else 2
        names = ["orders.ibd.delta", "users.ibd.delta", "ibdata1.delta"]
        w0, w1 = dwin
        if w0 <= p <= w1:
            say(c, my, "waits for delta threads …", MUTED)
            ev = land("%s delta" % ("inc1" if idx == 2 else "inc2"), "d1",
                      DATA, card_src(card, 1))
            if ev:
                say(c, IP_LANES["d1"][0], "page %d → offset %d × 16 KB"
                    % (ev[4], ev[4]), DATA)
            for n, ln in ((1, "d2"), (2, "d3")):
                u = win(p, w0 + 0.03 * n, w1 - 0.05 * n)
                if 0 < u < 1:
                    path = wire(card_src(card, 1), IP_LANES[ln][0])
                    flow(c, path, T, DATA, n=3, speed=0.5, phase=n / 3)
                    progress(c, IP_LANES[ln][0], names[n], u, DATA)
        if idx == 2:
            bubble(c, MX + 16, 350, [
                ".meta: space id, page size → open the file",
                "    (a new table's file is created)",
                ".delta: header page → page numbers → write",
                "Tables dropped since full/: .ibd removed"], DATA,
                ease((p - 0.2) * 4), size=11, mono=False)
        if idx == 4:
            if 0.28 <= p <= 0.55:
                say(c, my, "crash recovery with inc2's redo", MAIN)
                land("inc2 redo", "redo", REDO, card_src(2, 2))
                say(c, IP_LANES["redo"][0], "apply if record LSN ≥ page LSN",
                    REDO)
            elif 0.55 < p <= 0.84:
                say(c, my, "InnoDB starts normally", MAIN)
                say(c, IP_LANES["rb"][0], "undo → reverse change, new redo",
                    LOCK)
                x, y = page_xy(RB_PAGE[0])
                path = wire((LX + LW, cards[0] + 60), IP_LANES["rb"][0],
                            (RX + 8, y))
                flow(c, path, T, LOCK, n=3, speed=0.45)
            elif p > 0.84:
                say(c, my, "shutdown", MAIN)
                bubble(c, MX + 24, 250, [
                    "full/ is now full-prepared.",
                    "Restore it with --copy-back.",
                    "Each incremental in between used",
                    "--apply-redo-only; only the LAST did not."],
                    DATA, ease((p - 0.84) * 6), size=12, mono=False)
    elif idx == 3:
        say(c, my, "crash recovery with inc1's redo", MAIN)
        land("inc1 redo", "redo", REDO, card_src(1, 2))
        if p < 0.8:
            say(c, IP_LANES["redo"][0], "apply if record LSN ≥ page LSN", REDO)
        bubble(c, MX + 16, 236, [
            "inc1/xtrabackup_logfile → inc1/#innodb_redo",
            "Same recovery as a full prepare,",
            "from inc1's checkpoint to its last_lsn %d." % INC_LAST,
            "--apply-redo-only again: no rollback."], REDO,
            ease((p - 0.1) * 4), size=11, mono=False)
    cmds = {
        0: "xtrabackup --prepare --apply-redo-only --target-dir=full",
        1: "xtrabackup --prepare --apply-redo-only --target-dir=full "
           "--incremental-dir=inc1",
        4: "xtrabackup --prepare --target-dir=full --incremental-dir=inc2",
    }
    cmdline(c, cmds.get(idx, cmds[1]))
    header(c, STEPS_IP, idx, p, "incremental prepare", REDO)
    return c


# ======================================================================
# Reduced-lock backup
# ======================================================================
STEPS_RB = [
    ("Start without the backup lock",
     "--lock-ddl=REDUCED: DDL may run while InnoDB files are copied", 7.0),
    ("Copy InnoDB files; the redo shows every DDL",
     "Each CREATE, RENAME, DROP and index build is seen and remembered", 13.0),
    ("Take the backup lock",
     "No new DDL from here; FLUSH ENGINE LOGS + log_status give an LSN", 8.0),
    ("Copy non-InnoDB files; redo catches up",
     "The redo must be parsed up to that LSN so that no DDL is missed", 7.0),
    ("Turn the DDL list into marker files",
     ".ren for renames, .del for drops, .new for new or rebuilt tables",
     12.0),
    ("Finish like a full backup",
     "Binlog, log_status, stop redo, unlock, metadata", 7.5),
]

RB_LANES = {
    "main": (136, "Main thread", MAIN),
    "redo": (190, "Redo copier", REDO),
    "d1": (240, "Data copy #1", DATA),
    "d2": (286, "Data copy #2", DATA),
    "d3": (332, "Data copy #3", DATA),
}
RB_SQL_Y = 136
RB_DDL_Y = 192          # top of "other sessions" box
RB_FILES_Y = 340        # first InnoDB chip
RB_OTHER_Y = 474

# DDL during step 1: (p when run, statement, tracker line, space id)
RB_DDL = [
    (0.28, "RENAME TABLE t1 TO t2", "rename  space 11  db1/t1 → db1/t2", 11),
    (0.44, "DROP TABLE t_old", "drop    space 12  db1/t_old", 12),
    (0.60, "CREATE TABLE t_new ...", "create  space 15  db1/t_new", 15),
    (0.76, "ALTER TABLE t_idx ADD INDEX", "recopy  space 13  (index build,", 13),
]

RB_ROWS = [
    ("xtrabackup_logfile", 1, 0.06, REDO),
    ("ibdata1  undo  mysql.ibd", 1, 0.10, DATA),
    ("db1/t1.ibd", 1, 0.27, DATA),
    ("db1/t_old.ibd", 1, 0.40, DATA),
    ("db1/t_idx.ibd", 1, 0.55, DATA),
    ("db1/orders.ibd", 1, 0.85, DATA),
    ("db1/log.MYD .MYI .sdi", 3, 0.70, DATA),
    ("db1/11.ren", 4, 0.16, MAIN),
    ("db1/12.del", 4, 0.32, LOCK),
    ("db1/t_new.ibd.new", 4, 0.66, DATA),
    ("db1/t_idx.ibd.new", 4, 0.80, DATA),
    ("binlog.000043 + .index", 5, 0.35, MAIN),
    ("xtrabackup_checkpoints", 5, 0.85, MAIN),
]

RB_COPY = {  # step 1: lane -> [(file chip index, start, end)]
    "d1": [(None, 0.02, 0.10), (0, 0.11, 0.27)],
    "d2": [(1, 0.05, 0.40), (3, 0.42, 0.85)],
    "d3": [(2, 0.08, 0.55)],
}
RB_ROW_OF = {None: 1, 0: 2, 1: 3, 2: 4, 3: 5}


def rb_lock(idx, p):
    return (idx == 2 and p > 0.2) or idx in (3, 4) or (idx == 5 and p < 0.72)


def scene_reduced_backup(idx, p, T):
    c = Canvas(W, H, BG)
    sx = LX + LW
    panel(c, LX, TOP, LW, BOT - TOP, "MySQL server  (online)", SERVER)
    x, iw = LX + 12, LW - 24
    c.rect(x, RB_SQL_Y - 16, iw, 32, fill=tint(SERVER, 0.9), r=8)
    c.text(x + 10, RB_SQL_Y - 6, "SQL connection", 13, INK, True, anchor="lm")
    c.text(x + 10, RB_SQL_Y + 8, "DML keeps running", 11, MUTED, anchor="lm")
    lk = rb_lock(idx, p)
    c.pill(LX + LW / 2, RB_SQL_Y + 32,
           "BACKUP LOCK: DDL blocked" if lk else "no lock: DDL allowed", 11,
           WHITE, LOCK if lk else DATA)
    # other sessions running DDL
    by = RB_DDL_Y
    c.rect(x, by, iw, 112, fill=PANEL, outline=LINE, r=6, width=1)
    c.text(x + 8, by + 12, "other sessions", 11, MUTED, True, anchor="lm")
    for j, (t0, sql, _, _) in enumerate(RB_DDL):
        if idx > 1 or (idx == 1 and p >= t0):
            a = ease((p - t0) * 8) if idx == 1 else 1.0
            c.text(x + 8, by + 32 + j * 18, sql, 10, mix(BG, INK, a),
                   mono=True, anchor="lm")
    if idx >= 2 and p > 0.6 or idx > 2:
        blocked = rb_lock(idx, p)
        c.text(x + 8, by + 32 + 4 * 18, "DROP TABLE t9" + ("  … waits"
                                                         if blocked else " ✓"),
               10, LOCK if blocked else INK, blocked, mono=True, anchor="lm")
    # InnoDB files on the server
    fy = RB_FILES_Y
    c.text(x, fy - 18, "InnoDB files  (space id)", 11, INK, True, anchor="lm")
    t1 = "db1/t2.ibd     11" if idx > 1 or (idx == 1 and p > 0.30) else \
        "db1/t1.ibd     11"
    dropped = idx > 1 or (idx == 1 and p > 0.46)
    created = idx > 1 or (idx == 1 and p > 0.62)
    chips = [(t1, True), ("db1/t_old.ibd  12", not dropped),
             ("db1/t_idx.ibd  13", True), ("db1/orders.ibd 14", True),
             ("db1/t_new.ibd  15", created)]
    for j, (t, on) in enumerate(chips):
        y = fy + j * 23
        if on:
            file_chip(c, x, y, t, SERVER, w=iw, size=10)
        else:
            c.rect(x, y - 10, iw, 20, outline=LINE, r=5, width=1)
            if j == 1:
                c.text(x + 8, y, "(dropped)", 10, MUTED, anchor="lm")
    file_chip(c, x, RB_OTHER_Y, ".MYD .MYI .sdi  binlog", SERVER, w=iw,
              size=10)
    # ------------------------------------------------ threads
    act = {"main": True}
    act["redo"] = 1 <= idx <= 4 or (idx == 5 and p < 0.6)
    for d in ("d1", "d2", "d3"):
        act[d] = idx == 1 or (idx == 3 and 0.1 < p < 0.75) or \
            (idx == 4 and 0.45 < p < 0.85 and d in ("d1", "d2"))
    lanes(c, RB_LANES, act, "xtrabackup --backup  (threads)", MAIN)
    # DDL tracker box
    tx, ty, tw = MX + 8, 366, MW - 16
    c.rect(tx, ty, tw, 128, fill=tint(REDO, 0.93), outline=tint(REDO, 0.5),
           r=8, width=1)
    c.text(tx + 10, ty + 13, "DDL tracker  (in memory, fed by the redo parser)",
           11, mix(REDO, INK, 0.4), True, anchor="lm")
    copied = [11, 12, 13, 14]
    nshown = 0
    if idx == 1:
        nshown = sum(1 for v in (0.27, 0.40, 0.55, 0.85) if p >= v)
    elif idx > 1:
        nshown = 4
    c.text(tx + 10, ty + 32, "copied without lock: " +
           " ".join(str(v) for v in copied[:nshown]), 10, INK, mono=True,
           anchor="lm")
    hl = None
    if idx == 4:
        hl = 0 if p < 0.2 else (1 if p < 0.36 else (2 if p < 0.70 else 3))
    for j, (t0, _, line, _) in enumerate(RB_DDL):
        seen = t0 + 0.07
        if idx > 1 or (idx == 1 and p >= seen):
            a = ease((p - seen) * 8) if idx == 1 else 1.0
            col = LOCK if hl == j else INK
            txt = line + (" pages not in redo)" if j == 3 else "")
            c.text(tx + 10, ty + 52 + j * 18, txt, 10, mix(BG, col, a),
                   hl == j, mono=True, anchor="lm")
    # ------------------------------------------------ target
    panel(c, RX, TOP, RW, BOT - TOP, "Backup directory", TARGET)
    target_rows(c, RB_ROWS, idx, p, step=26.5)
    # ------------------------------------------------ flows
    my = RB_LANES["main"][0]
    ry = RB_LANES["redo"][0]
    if act["redo"]:
        path = wire((sx, fy - 30), ry, (RX + 12, row_y(0, step=26.5)))
        flow(c, path, T, REDO, n=6, speed=0.22)
        say(c, ry, "read → parse → write", REDO)
    if idx == 0:
        query(c, my, RB_SQL_Y, ["SHOW VARIABLES", "version check"], p, 0.0,
              0.45, T)
        bubble(c, MX + 24, 262, [
            "--lock-ddl=REDUCED:",
            "no LOCK INSTANCE / LOCK TABLES FOR BACKUP yet.",
            "A DDL tracker is created instead."], MAIN,
            ease((p - 0.45) * 4), size=12, mono=False)
    elif idx == 1:
        say(c, my, "waits for data threads …", MUTED)
        for ln, jobs in RB_COPY.items():
            for (chip, a0, a1) in jobs:
                u = win(p, a0, a1)
                if 0 < u < 1:
                    sy = fy + chip * 23 if chip is not None else fy - 30
                    path = wire((sx, sy), RB_LANES[ln][0],
                                (RX + 12, row_y(RB_ROW_OF[chip], step=26.5)))
                    flow(c, path, T, DATA, n=4, speed=0.45)
                    name = "ibdata1 ..." if chip is None else \
                        chips[chip][0].split()[0][4:]
                    progress(c, RB_LANES[ln][0], name, u, DATA)
        # DDL detected: pulse from redo lane into the tracker
        for (t0, _, _, _) in RB_DDL:
            if t0 <= p <= t0 + 0.08:
                path = [(TX1 - 30, ry + TRACK_DY), (TX1 - 30, ty)]
                c.arrow(path[0][0], path[0][1], path[1][0], path[1][1] - 2,
                        LOCK, 2, 8)
                tokens(c, path, T, LOCK, n=2, speed=1.2)
                c.text(TX1 - 36, ry + 28, "DDL in redo", 10, LOCK, True,
                       anchor="rm")
    elif idx == 2:
        query(c, my, RB_SQL_Y, ["LOCK INSTANCE FOR BACKUP",
                                "(Percona Server: LOCK TABLES FOR BACKUP)"],
              p, 0.0, 0.38, T, LOCK)
        query(c, my, RB_SQL_Y, ["FLUSH NO_WRITE_TO_BINLOG ENGINE LOGS"], p,
              0.40, 0.62, T)
        query(c, my, RB_SQL_Y, ["SELECT ... performance_schema.log_status",
                                "→ LSN 1540"], p, 0.64, 1.0, T)
    elif idx == 3:
        parsed = int(lerp(1496, 1540, win(p, 0.1, 0.85)))
        say(c, my, "wait: redo parsed %d / 1540" % parsed,
            DATA if parsed >= 1540 else MAIN)
        for n, (f, ln) in enumerate((("log.MYD", "d1"), ("log.MYI", "d2"),
                                     ("log.sdi", "d3"))):
            u = win(p, 0.1, 0.72 - n * 0.1)
            if 0 < u < 1:
                path = wire((sx, RB_OTHER_Y), RB_LANES[ln][0],
                            (RX + 12, row_y(6, step=26.5)))
                flow(c, path, T, DATA, n=4, speed=0.45, phase=n / 3)
                progress(c, RB_LANES[ln][0], f, u, DATA)
    elif idx == 4:
        say(c, my, "handle_ddl_operations()", MAIN)
        ex = (RX + 12)
        if p < 0.2:
            bubble(c, MX + 24, 262, ["db1/11.ren  (space 11)",
                                     "  1", "  db1/t2.ibd"],
                   MAIN, fade(p, 0.02, 0.2), size=11)
        elif p < 0.36:
            bubble(c, MX + 24, 262, ["db1/12.del  (empty file:",
                                     "  space 12 was dropped)"],
                   LOCK, fade(p, 0.2, 0.36), size=11)
        for n, (chip, ln, row, a0, a1) in enumerate(
                ((4, "d1", 9, 0.46, 0.66), (2, "d2", 10, 0.50, 0.80))):
            u = win(p, a0, a1)
            if 0 < u < 1:
                path = wire((sx, fy + chip * 23), RB_LANES[ln][0],
                            (ex, row_y(row, step=26.5)))
                flow(c, path, T, DATA, n=4, speed=0.45, phase=n / 2)
                nm = ["t_new.ibd", "t_idx.ibd"][n]
                progress(c, RB_LANES[ln][0], nm + " again", u, DATA)
        if p > 0.82:
            bubble(c, MX + 16, 262, [
                "A file that failed to copy without the lock",
                "gets a .crpt marker and is copied again as .new.",
                "Prepare applies all markers before the redo."],
                MAIN, ease((p - 0.82) * 6), size=11, mono=False)
    elif idx == 5:
        query(c, my, RB_SQL_Y, ["FLUSH NO_WRITE_TO_BINLOG BINARY LOGS",
                                "SELECT ... performance_schema.log_status"],
              p, 0.0, 0.3, T)
        if 0.3 <= p <= 0.4:
            path = wire((sx, RB_OTHER_Y), my + 4,
                        (RX + 12, row_y(11, step=26.5)))
            flow(c, path, T, MAIN, n=4, speed=0.8)
        if 0.42 < p < 0.6:
            say(c, ry, "stop at log_status LSN", LOCK)
        query(c, my, RB_SQL_Y, ["UNLOCK INSTANCE"], p, 0.6, 0.72, T, LOCK)
        if p > 0.74:
            bubble(c, MX + 16, 262, [
                "The lock was held only from step 3 on:",
                "copying the InnoDB files did not block DDL.",
                "xtrabackup_checkpoints: lock_ddl_type = REDUCED"],
                MAIN, ease((p - 0.74) * 5), size=11, mono=False)
    cmdline(c, "xtrabackup --backup --lock-ddl=REDUCED --target-dir=backup/",
            "cannot be combined with --page-tracking")
    header(c, STEPS_RB, idx, p, "reduced-lock backup", MAIN)
    return c


# ======================================================================
# Reduced-lock prepare: marker files before the redo
# ======================================================================
STEPS_RP = [
    ("Prepare sees marker files from a REDUCED backup",
     "lock_ddl_type = REDUCED in xtrabackup_checkpoints; fixed order below",
     7.0),
    (".crpt: delete a bad copy",
     "A file that failed to copy without the lock is deleted", 6.5),
    (".del: delete dropped tables",
     "db1/12.del → delete the tablespace with space id 12", 6.5),
    (".ren: rename tables",
     "db1/11.ren holds the new name → space 11 becomes db1/t2.ibd", 6.5),
    (".new: put the recopied files in place",
     "x.ibd.new → x.ibd, replacing the copy taken without the lock", 8.0),
    ("Then redo and undo, as in a full prepare",
     "Create/rename/delete records in the redo are skipped: files are right",
     8.5),
]

RPL_X, RPL_W = 16, 300
RPM_X, RPM_W = 340, 330
RPR_X, RPR_W = 694, 290

# backup dir rows: (name, deleted at step, renamed-to, rename step, kind)
RP_FILES = [
    ("db1/enc.ibd", 1, None, None, "crpt"),
    ("db1/enc.ibd.crpt", 1, None, None, "crpt"),
    ("db1/enc.ibd.new", None, "db1/enc.ibd", 4, "new"),
    ("db1/t_old.ibd", 2, None, None, "del"),
    ("db1/12.del", 2, None, None, "del"),
    ("db1/t1.ibd", None, "db1/t2.ibd", 3, "ren"),
    ("db1/11.ren", 3, None, None, "ren"),
    ("db1/t_idx.ibd", 4, None, None, "new"),
    ("db1/t_idx.ibd.new", None, "db1/t_idx.ibd", 4, "new"),
    ("db1/t_new.ibd.new", None, "db1/t_new.ibd", 4, "new"),
    ("db1/orders.ibd", None, None, None, None),
]
KIND_COL = {"crpt": LOCK, "del": LOCK, "ren": MAIN, "new": DATA}
# (marker row, target row) per step
RP_LINKS = {1: [(1, 0)], 2: [(4, 3)], 3: [(6, 5)],
            4: [(2, 0), (8, 7), (9, 9)]}
RP_SPACES = [  # space id, name per step 0..5
    (11, ["db1/t1.ibd"] * 3 + ["db1/t2.ibd"] * 3),
    (12, ["db1/t_old.ibd"] * 2 + ["(deleted)"] * 4),
    (13, ["db1/t_idx.ibd  (old)"] * 4 + ["db1/t_idx.ibd  (recopy)"] * 2),
    (14, ["db1/orders.ibd"] * 6),
    (15, ["—  (only .new)"] * 4 + ["db1/t_new.ibd"] * 2),
    (16, ["db1/enc.ibd  (bad copy)"] + ["—  (deleted)"] * 3 +
     ["db1/enc.ibd  (recopy)"] * 2),
]


def rp_row_y(i):
    return TOP + 52 + i * 34


def scene_reduced_prepare(idx, p, T):
    c = Canvas(W, H, BG)
    panel(c, RPL_X, TOP, RPL_W, BOT - TOP, "Backup directory", TARGET)
    x, w = RPL_X + 12, RPL_W - 100
    u = win(p, 0.30, 0.75)
    for i, (name, del_at, ren_to, ren_at, kind) in enumerate(RP_FILES):
        y = rp_row_y(i)
        col = KIND_COL.get(kind, SERVER)
        is_marker = name.endswith((".crpt", ".del", ".ren"))
        a, txt = 1.0, name
        struck = False
        if del_at is not None:
            if idx > del_at:
                a = 0.0
            elif idx == del_at:
                a = 1 - u
                struck = u > 0
        if ren_to is not None and ren_at is not None:
            if idx > ren_at or (idx == ren_at and u > 0.5):
                txt = ren_to
        if a <= 0.02:
            c.rect(x, y - 11, w, 22, outline=LINE, r=5, width=1)
            continue
        bgc = col if (is_marker or name.endswith(".new")) else SERVER
        file_chip(c, x, y, txt, bgc, w=w, alpha=a, size=12)
        if struck:
            c.line([(x + 6, y), (x + 6 + (w - 12) * u, y)], mix(BG, LOCK, a),
                   2)
        if ren_at == idx and 0.4 < u < 0.7:
            c.rect(x - 2, y - 13, w + 4, 26, outline=col, r=6, width=2)
        if is_marker:
            c.text(x + w + 6, y, "marker", 10, mix(BG, col, a), True,
                   anchor="lm")
    # links: marker → target, drawn on the right edge of the list
    for j, (mrow, trow) in enumerate(RP_LINKS.get(idx, [])):
        y1, y2 = rp_row_y(mrow), rp_row_y(trow)
        kind = RP_FILES[mrow][4]
        col = KIND_COL[kind]
        if mrow == trow:
            continue
        xx = RPL_X + RPL_W - 12 - j * 8
        a = fade(p, 0.05, 0.85)
        pts = [(x + w, y1), (xx, y1), (xx, y2), (x + w + 2, y2)]
        c.line(pts[:-1], mix(BG, col, a * 0.6), 2)
        c.arrow(pts[-2][0], pts[-2][1], pts[-1][0] + 4, pts[-1][1],
                mix(BG, col, a), 2, 7)
        if a > 0.3:
            tokens(c, pts, T, col, n=2, speed=0.6, phase=j / 3)
    # ------------------------------------------------ middle
    spec = {"main": (136, "Main thread", MAIN)}
    lanes(c, spec, {"main": True}, "xtrabackup --prepare", REDO, RPM_X, RPM_W)
    say(c, 136, ["read lock_ddl_type", "process *.crpt", "process *.del",
                 "process *.ren", "process *.new",
                 "start InnoDB recovery"][idx], MAIN, x=RPM_X + 150)
    order = [("1", ".crpt", "delete the bad copy", LOCK),
             ("2", ".del", "delete tablespace by space id", LOCK),
             ("3", ".ren", "rename space id → new name", MAIN),
             ("4", ".new", "x.ibd.new replaces x.ibd", DATA),
             ("5", "redo", "then undo, as usual", REDO)]
    oy = 186
    c.text(RPM_X + 14, oy, "order in the code", 12, INK, True, anchor="lm")
    for j, (n, ext, what, col) in enumerate(order):
        y = oy + 26 + j * 34
        cur = (j + 1) == idx or (j == 4 and idx == 5)
        done = (j + 1) < idx
        fill = tint(col, 0.8) if cur else (tint(SINK, 0.9) if done else PANEL)
        c.rect(RPM_X + 12, y - 14, RPM_W - 24, 28, fill=fill,
               outline=col if cur else LINE, r=6, width=2 if cur else 1)
        c.badge(RPM_X + 28, y, n, WHITE, col if not done else SINK, r=9)
        c.text(RPM_X + 46, y, ext, 12, INK, True, mono=True, anchor="lm")
        c.text(RPM_X + 96, y, what, 11, INK if not done else MUTED,
               anchor="lm")
        if done:
            c.text(RPM_X + RPM_W - 22, y, "✓", 13, DATA, True, anchor="mm")
    if idx == 5:
        bubble(c, RPM_X + 12, 438, [
            "Redo create/rename/delete records:",
            "parsed, not replayed (files are right).",
            "Recopied .new pages are newer: older",
            "records skipped by the LSN rule."], REDO,
            ease((p - 0.1) * 4), size=11, mono=False)
    elif idx == 0:
        bubble(c, RPM_X + 12, 438, [
            "Incremental + REDUCED: the same markers",
            "also delete or rename .delta/.meta files",
            "(.new.delta and .new.meta for new tables)."], MUTED,
            ease((p - 0.3) * 4), size=11, mono=False)
    # ------------------------------------------------ right: space map
    panel(c, RPR_X, TOP, RPR_W, BOT - TOP, "Tablespaces InnoDB will open",
          MAIN)
    c.text(RPR_X + 14, TOP + 46, "space id → file", 12, INK, True,
           anchor="lm")
    for j, (sid, names) in enumerate(RP_SPACES):
        y = TOP + 80 + j * 40
        before = names[max(0, idx - 1)] if idx > 0 else names[0]
        now = names[idx]
        changing = before != now and idx > 0
        t = now if (not changing or u > 0.5) else before
        hot = changing and 0.3 < p < 0.85
        c.rect(RPR_X + 12, y - 15, RPR_W - 24, 30,
               fill=tint(MAIN, 0.85) if hot else tint(MAIN, 0.94),
               outline=MAIN if hot else None, r=6, width=2)
        c.text(RPR_X + 22, y, str(sid), 12, INK, True, mono=True, anchor="lm")
        c.text(RPR_X + 52, y, t, 11,
               MUTED if t.startswith(("(", "—")) else INK, mono=True,
               anchor="lm")
    cmdline(c, "xtrabackup --prepare --target-dir=backup/",
            "backup taken with --lock-ddl=REDUCED")
    header(c, STEPS_RP, idx, p, "reduced-lock prepare", REDO)
    return c


SCENES = {
    # name: (steps, scene function, output file)
    "incremental-backup": (STEPS_IBS, scene_inc_scan,
                           "xtrabackup-incremental-backup.gif"),
    "incremental-page-tracking": (STEPS_IBT, scene_inc_tpt,
                                  "xtrabackup-incremental-page-tracking.gif"),
    "incremental-prepare": (STEPS_IP, scene_inc_prepare,
                            "xtrabackup-incremental-prepare.gif"),
    "reduced-lock-backup": (STEPS_RB, scene_reduced_backup,
                            "xtrabackup-reduced-lock-backup.gif"),
    "reduced-lock-prepare": (STEPS_RP, scene_reduced_prepare,
                             "xtrabackup-reduced-lock-prepare.gif"),
}
