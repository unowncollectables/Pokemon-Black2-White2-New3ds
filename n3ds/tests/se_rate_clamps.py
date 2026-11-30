"""Findings-only audio measurement (grok/perf-catalogue). Run from anywhere after extraction:
    python3 n3ds/tests/se_rate_clamps.py
Reads extract/b2_us/files/swan_sound_data.sdat (never committed) and res/sound.
Measure which SE notes hit wave_out.c's rate clamps (48 kHz ceiling at the start-time decimation,
4 kHz floor), from the ROM's own SDAT + the repo's extracted sequences/banks. Static model: note pitch =
key - base_key + bend*range/128 (bend as last set on the track), with later bends on the same track
until the next note counted as the note's live range. Calls/jumps/random are ignored (lower bound)."""
import json, glob, math, os, re, sys
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, ROOT)
from tools.data import sdat, swar
from tools.data.sseq import parse_key
CLOCK_DS, CLOCK_PORT = 16756991, 16777216
arc = sdat.read(open(f'{ROOT}/extract/b2_us/files/swan_sound_data.sdat', 'rb').read())
wa_names = arc['names']['wave_archives']
wa = {}
for i, name in enumerate(wa_names):
    rec = arc['records']['wave_archives'][i]
    if name and rec:
        fid = int.from_bytes(rec[:2], 'little')
        try: wa[name] = swar.read(arc['files'][fid])
        except Exception: pass
def inst_for(bank, prog, key):
    for ins in bank['instruments']:
        p = ins['program']; ps = p if isinstance(p, list) else [p]
        if prog not in ps: continue
        t = ins['type']
        if t == 'split':
            for r in ins['regions']:
                if key <= parse_key(r['up_to']): return r
            return None
        if t == 'drums':
            idx = key - parse_key(ins['first_key'])
            ks = ins.get('instruments') or ins.get('keys') or []
            return ks[idx] if 0 <= idx < len(ks) else None
        return ins
    return None
stats = dict(notes=0, wave=0, ceil=0, floor=0, decim=0)
worst = []
for seqdir in sorted(glob.glob(f'{ROOT}/res/sound/sequences/se/*')):
    meta = json.load(open(f'{seqdir}/data.json'))
    bankname = re.sub(r'^BANK_(SE|MUS|ME|PV|PMWB)_', '', meta['bank']).lower()
    bp = glob.glob(f'{ROOT}/res/sound/banks/*/{bankname}/data.json')
    if not bp: continue
    bank = json.load(open(bp[0]))
    sp = glob.glob(f'{seqdir}/*.s')
    if not sp: continue
    text = open(sp[0]).read()
    for sec in re.split(r'^\w+:\s*$', text, flags=re.M):
        prog, bend, rng, notes = 0, 0, 2, []
        for line in sec.splitlines():
            parts = line.strip().replace(',', ' ').split()
            if not parts: continue
            op = parts[0]
            if op == 'program': prog = int(parts[1])
            elif op == 'bend_range': rng = int(parts[1])
            elif op == 'pitch_bend':
                bend = int(parts[1])
                if notes: notes[-1][2].append(bend * rng / 128)
            elif op == 'note':
                notes.append([parse_key(parts[1]), prog, [bend * rng / 128], rng])
        for key, pg, bends, r in notes:
            stats['notes'] += 1
            ins = inst_for(bank, pg, key)
            if not ins or ins.get('type') != 'wave': continue
            waves = wa.get(ins['wave_archive'])
            if not waves or ins['wave'] >= len(waves): continue
            w = waves[ins['wave']]
            if not w['timer']: continue
            stats['wave'] += 1
            base = CLOCK_PORT / w['timer']
            semi0 = key - parse_key(ins['base_key'])
            start = base * 2 ** ((semi0 + bends[0]) / 12)
            decim = 1
            while start / decim > 48000: decim *= 2
            if decim > 1: stats['decim'] += 1
            hi = base * 2 ** ((semi0 + max(bends)) / 12) / decim
            lo = base * 2 ** ((semi0 + min(bends)) / 12) / decim
            name = os.path.basename(seqdir)
            # genuine DS: timer = clock/rate clamped to [0x10, 0xFFFF] -> rate in [255.7 Hz, 1.047 MHz]
            def ds(rr): return min(max(rr * CLOCK_DS / CLOCK_PORT, CLOCK_DS / 0xFFFF), CLOCK_DS / 0x10)
            for rr, edge in ((hi * decim, 'hi'), (lo * decim, 'lo')):
                port_eff = min(max(rr / decim, 4000), 48000) * decim
                err = 1200 * math.log2(port_eff / ds(rr))
                if abs(err) > 10:
                    stats['ceil' if err < 0 else 'floor'] += 1
                    worst.append((abs(err), 'flat (48k ceiling)' if err < 0 else 'sharp (4k floor)', name, rr))
                    break
print(stats, '(ceil/floor = notes off the genuine driver by >10 cents)')
names = arc['names']['sequences']
for sid in (1352, 1374, 1370, 1658):
    n = names[sid] if sid < len(names) else None
    hits = [w for w in worst if n and w[2] == n.replace('SEQ_SE_', '').lower()]
    print('SEQ', sid, n, 'clamp hits:', len(hits), ('worst %.0f cents' % max(h[0] for h in hits)) if hits else '')
print('port sample clock vs DS SPU timer clock: %+.2f cents on every sampled note' % (1200 * math.log2(CLOCK_PORT / CLOCK_DS)))
print('tick rate: port tempo*0.8/s vs driver tempo/(240*2728*64/33513982)/s ratio = %.5f' % (0.8 / (1 / (240 * 2728 * 64 / 33513982))))
for c, kind, name, r in sorted(worst, reverse=True)[:25]:
    print(f'{c:7.0f} cents {kind:20s} {name:24s} rate {r:9.0f} Hz')

# The four SEs named in the perf brief: which instrument kind actually plays them
for s in ('select1', 'dansa', 'wall_hit', 'fld_09'):
    meta = json.load(open(f'{ROOT}/res/sound/sequences/se/{s}/data.json'))
    bn = re.sub(r'^BANK_(SE|MUS|ME|PV|PMWB)_', '', meta['bank']).lower()
    bank = json.load(open(glob.glob(f'{ROOT}/res/sound/banks/*/{bn}/data.json')[0]))
    kinds = []
    for ins in bank['instruments']:
        k = ins['type']
        if k == 'wave':
            w = wa[ins['wave_archive']][ins['wave']]
            k += ' (fmt %d, timer %d = %.0f Hz on DS, %.0f Hz in port)' % (w['format'], w['timer'], CLOCK_DS / w['timer'], CLOCK_PORT / w['timer'])
        kinds.append('prog %s %s' % (ins['program'], k))
    print(f'{s:9s} {meta["player"]:14s}', '; '.join(kinds))
