"""Rank the GX command stages from a hardware log (grok/linear-budget).
    python3 n3ds/tests/gx_split_report.py LOG.txt [LOG2.txt ...]
Reads the [PERF2] gx per frame / gx split est pairs (field, main loop) and the
battle draw <phase> per frame / gx split est pairs (battle, mega-perf-2 build or
later), skips idle windows, and prints per-window and median costs per stage:
absolute us/frame, us per vertex (vtx, lit, mtx) or per triangle (tri, tex), and
the share of the timed total (vtx+lit+mtx+tri). The split also times direct
(non-FIFO) commands, so its total can exceed the FIFO-only fifo time; when it is
smaller, the remainder is decoder dispatch and untimed commands. The stage with
the largest median share is the target.
Estimates: one call in 64 is timed (btl_prof.h), so read medians, not one window.
mega-perf-3 builds also log "gx fast per frame" (setting gx_fast): the report adds
the median use of each output-identical fast path (packets dispatched whole, clip
matrices reused, lit normals and GPU triangles served by their memos). Comparing a
gx_fast=1 log with a gx_fast=0 log of the same scene gives each stage's saving.
mega-perf-4 builds add "gx cmd est" (field) and "battle draw <phase> gx cmd est":
each FIFO command's whole time by class (matrix, vertex including its triangles,
other); fifo minus their sum is the decoder and dispatch, printed per window key."""
import re, statistics, sys

GX = re.compile(r'\[PERF2\] gx per frame: fifo us=(\d+) sends=\d+ words=\d+ vtx=(\d+) tris in=(\d+)')
SPLIT = re.compile(r'gx split est us/frame: vtx=(\d+) lit=(\d+) mtx=(\d+) tri=(\d+) \(tex\+material=(\d+)\)')
BDRAW = re.compile(r'battle draw (\w+) per frame: gx-fifo us=(\d+) .*?vtx=(\d+) lit=\d+; tris in=(\d+)')
FAST = re.compile(r'gx fast per frame: packets=(\d+) of sends=(\d+) clip reuse=(\d+) lit memo=(\d+)/(\d+) '
                  r'material memo=(\d+)/(\d+)')
CMD = re.compile(r'gx cmd est us/frame: mtx=(\d+) vtx=(\d+) other=(\d+)')
STAGES = ('vtx', 'lit', 'mtx', 'tri', 'tex')

def windows(lines):
    pending = {}
    for line in lines:
        m = GX.search(line)
        if m and '[PERF2]' in line:
            pending['field'] = tuple(map(int, m.groups()))
            continue
        m = BDRAW.search(line)
        if m:
            pending['battle ' + m.group(1)] = tuple(map(int, m.groups()[1:]))
            continue
        m = SPLIT.search(line)
        if not m:
            continue
        b = re.search(r'battle draw (\w+) gx split', line)
        key = 'battle ' + b.group(1) if b else 'field'
        base = pending.pop(key, None)
        if base and base[0] > 0 and base[1] > 0:
            yield key, base, dict(zip(STAGES, map(int, m.groups())))

def main(paths):
    rows = {}
    fast = []
    cmds = {}
    for path in paths:
        with open(path, errors='replace') as f:
            lines = f.readlines()
        last = {}
        for line in lines:
            m = GX.search(line)
            if m and '[PERF2]' in line:
                last['field'] = int(m.group(1))
                continue
            m = BDRAW.search(line)
            if m:
                last['battle ' + m.group(1)] = int(m.group(2))
                continue
            m = CMD.search(line)
            if m:
                b = re.search(r'battle draw (\w+) gx cmd', line)
                key = 'battle ' + b.group(1) if b else 'field'
                fifo = last.get(key, 0)
                if fifo > 0:
                    cmds.setdefault(key, []).append((fifo,) + tuple(map(int, m.groups())))
        for key, (fifo, vtx, tris), est in windows(lines):
            rows.setdefault(key, []).append((fifo, vtx, tris, est))
        for line in lines:
            m = FAST.search(line)
            if m and int(m.group(2)) > 0:
                fast.append(tuple(map(int, m.groups())))
    if fast:
        med = lambda i: statistics.median(w[i] for w in fast)
        print(f'== gx fast paths (field main loop, {len(fast)} windows, medians per frame)')
        print(f'   packets dispatched whole {med(0):.0f} (sends {med(1):.0f}); clip matrices reused {med(2):.0f}')
        print(f'   lit memo {med(3):.0f} of {med(4):.0f} lit normals; material memo {med(5):.0f} of {med(6):.0f} GPU triangles')
    for key, ws in cmds.items():
        med = lambda i: statistics.median(w[i] for w in ws)
        dispatch = statistics.median(w[0] - w[1] - w[2] - w[3] for w in ws)
        print(f'== {key} command split ({len(ws)} windows, medians us/frame): fifo {med(0):.0f} = matrix cmds {med(1):.0f}'
              f' + vertex cmds {med(2):.0f} + other cmds {med(3):.0f} + decode/dispatch {dispatch:.0f}')
    if not rows:
        print('no gx split windows (needs a mega-perf-2+ build with the verbose log)')
        return 1
    for key, ws in rows.items():
        print(f'== {key}: {len(ws)} windows')
        med = lambda xs: statistics.median(xs) if xs else 0
        fifo = med([w[0] for w in ws]); vtx = med([w[1] for w in ws]); tris = med([w[2] for w in ws])
        print(f'   median fifo {fifo:.0f} us/frame, {vtx:.0f} vertices, {tris:.0f} triangles in')
        total = med([sum(w[3][s] for s in ('vtx', 'lit', 'mtx', 'tri')) for w in ws])
        rest = fifo - total
        ranked = []
        for s in STAGES:
            us = med([w[3][s] for w in ws])
            per = us / (tris if s in ('tri', 'tex') else vtx) if (tris if s in ('tri', 'tex') else vtx) else 0
            unit = 'tri' if s in ('tri', 'tex') else 'vtx'
            share = 100 * us / total if total else 0
            ranked.append((share, s))
            print(f'   {s:4s} {us:7.0f} us/frame  {per:5.2f} us/{unit}  {share:5.1f}% of timed'
                  + ('  (inside tri)' if s == 'tex' else ''))
        print(f'   timed total {total:.0f} us/frame; fifo minus timed {rest:.0f} us/frame '
              '(positive: decoder dispatch and untimed commands; negative: direct commands outside the FIFO)')
        top = max((r for r in ranked if r[1] != 'tex'), default=None)
        if top:
            print(f'   target: {top[1]} ({top[0]:.0f}% of timed); candidates in docs/perf/grok-perf-catalogue.md "GX stage candidates"')
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
