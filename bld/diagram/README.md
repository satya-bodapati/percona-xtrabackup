# Animated "How XtraBackup works" diagrams

Animated GIFs for the PXB docs (ticket PXB-3144, docs PR percona/pxb-docs 454),
drawn by a Python script so they can be regenerated and changed by a prompt.
Nobody edits the GIFs by hand: change the code or the step text, then rebuild.

This file is written for the next person or agent who must change or extend
the diagrams. Read it fully before touching the code.

## Files

| File | What it is |
|------|------------|
| `make_gif.py` | Driver + the first three scenes: full backup, full prepare, copy-back. `python3 make_gif.py` builds every GIF. |
| `scenes_more.py` | Incremental backup (full scan, page tracking), incremental prepare chain, reduced-lock backup and prepare. `SCENES` at the end registers them. |
| `gfx.py` | Tiny Pillow drawing layer: `Canvas` (rect, circle, line, arrow, text, pill, badge), `ease`, `mix`. 2x supersampling. |
| `peek.py` | Renders single frames to PNG for checking a layout: `python3 peek.py incremental-prepare /tmp/peek 2:0.5`. |
| `NOTES.md` | Every fact shown in a diagram, with file:line in the PXB 8.4 source. |
| `STORYBOARD.md` | Per GIF: layout, actors, and what each step shows. |
| `fonts/` | DejaVu Sans / Mono (free licence), so output does not depend on the machine. |
| `xtrabackup-*.gif`, `still-*.png` | Outputs. The still is the last frame of each GIF. |

Needs only Python 3 and Pillow (`pip3 install --user pillow`). A full build
takes a few minutes; `--only <name>` builds one GIF
(`backup`, `prepare`, `restore`, or a key of `scenes_more.SCENES`).

## Decisions already made (keep them)

These came from review with the PXB team. Do not undo them without asking.

1. **Facts come from the code, not from the docs.** Every claim in a frame has
   a row in NOTES.md with file:line in the 8.4 tree. If you add a claim, add
   the row first. If docs and code disagree, the code wins and STORYBOARD.md
   records the difference.
2. **Threads are lanes, and running threads show live moving arrows.** Each
   xtrabackup thread has its own lane; work moving between objects is a wire
   with moving square tokens (`tokens()` / `flow()`), routed orthogonally
   through the lane (`ortho()` / `route()` / `wire()`), never crossing labels.
3. **One GIF per phase or feature**, not one long GIF: backup, prepare,
   copy-back, incremental backup (full scan), incremental backup
   (`--page-tracking`), incremental prepare chain, reduced-lock backup,
   reduced-lock prepare.
   **Placement (decided with Satya, 2026-12-08):** the "How XtraBackup works"
   page shows only the 5 core GIFs: full backup, full prepare, incremental
   backup, incremental prepare, copy-back. Reduced lock (backup + prepare)
   goes on the `--lock-ddl` page, with one line that it works the same for
   incremental (`.delta` instead of `.ibd`). Page tracking goes on the
   page-tracking page. No combined GIFs (lock mode x backup type).
4. **Real mechanics, step by step, slow.** For example prepare shows: read redo
   in 64 KB chunks, hash table, LSN comparison (`start_lsn >= page_lsn`),
   page reads by I/O threads, apply, flush, InnoDB starting normally, undo
   headers, rollback that writes new redo, shutdown. Steps last 5 to 13 s
   and each holds 2 s at its end (`--fps 8 --hold 2.0`).
5. **ByteByteGo-like look**: light background, three panels (source / threads
   / target), rounded boxes, one colour per actor, short sentences, a
   numbered step header with progress dots, a dark command-line strip at the
   bottom showing the exact command for the step.
6. **Illustrative numbers are consistent across GIFs**: full backup to_lsn
   1386, inc1 1386 → 1702 (last_lsn 1718), inc2 1702 → 1960 (last 1990);
   spaces 11 t1→t2, 12 t_old (dropped), 13 t_idx (index build), 14 orders,
   15 t_new (created), 16 enc (bad copy). Keep them when adding scenes.
7. Keep each GIF under about 2 MB (GitHub and the docs site show them inline).

## How a frame is drawn

- A GIF is a list of **steps** `(title, subtitle, seconds)` plus a **scene
  function** `scene(idx, p, T) -> Canvas`. `idx` is the step, `p` the
  progress 0..1 inside it, `T` seconds since the GIF started (drives token
  movement). The scene is a pure function of these three values: no state.
- Inside a step, things happen in **progress windows**: `win(p, a, b)` gives
  0..1 inside [a, b], `fade(p, a, b)` fades a bubble in and out. Choose
  windows so only one or two things move at a time.
- Geometry is fixed per scene: 1000x600, header 0-64, panels from y 84 to
  500, command strip at y 528. Lanes are `{key: (y, label, colour)}`; the
  lane label is at y-9, the wire (track) at y+9, status text at x = panel
  x + 168. Keep lane labels short (≤ 16 characters) or the status text
  overlaps them.
- Colours: `SERVER` indigo, `MAIN` purple (main thread, SQL), `REDO` orange,
  `DATA` teal (copy and apply threads), `SINK` grey, `TARGET` blue, `LOCK`
  red (lock, rollback, deletes). Use `tint()`/`mix()` of these only:
  `build_palette()` builds the one fixed 256-colour palette from these ramps
  (no dithering, so colours never flicker). A brand-new colour will be
  snapped to the nearest palette entry.
- Frames are drawn at 2x and downscaled (anti-aliasing for free).

## How to change or add something

1. Read the code path in PXB and write the facts into NOTES.md with
   file:line. Check option defaults and order of operations; most past
   mistakes were order (for example: the lock and the redo copy start
   before page tracking is queried).
2. Write the steps into STORYBOARD.md: what each step shows, which threads
   are active, which arrows move.
3. Code it. A new GIF = a `STEPS_X` list + a `scene_x()` function + an entry
   in `scenes_more.SCENES` (name → steps, function, output file). Reuse
   `panel`, `lanes`, `wire`, `flow`, `query`, `bubble`, `progress`,
   `target_rows`, `header`, `cmdline`.
4. Check layouts with `peek.py` at several `step:progress` points and look at
   the PNGs (overlaps are the usual bug). Then build the GIF.
5. Commit code, notes, storyboard and outputs together.

Prompt that works for a new session:
"Read bld/diagram/README.md, NOTES.md and STORYBOARD.md. Add a GIF that
shows <feature>, in the same style. Verify every fact in the PXB 8.4 code
first and add it to NOTES.md with file:line."
