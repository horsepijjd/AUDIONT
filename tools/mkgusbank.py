#!/usr/bin/env python3
"""Makes a patch bank for AUDIONT's GUS wavetable synthesizer (drv/gusbank.h) from
Gravis UltraSound .PAT patches and a Timidity configuration file.

  mkgusbank.py CFG OUT.BIN [--dir DIR] [--kb N] [--rate HZ]

  CFG   Timidity .cfg ("bank 0" / "drumset 0" sections: "<n> file.pat [amp=..] [pan=..]"),
        e.g. FreePats' freepats.cfg; or a Gravis ULTRASND.INI style list "<n> name" with
        the patches in --dir (the original GUS patch set: ULTRASND\\MIDI\\*.PAT)
  --dir directory the patch names are relative to (default: the "dir" line of CFG)
  --kb  most bytes of GUS memory an instrument may use (default 32): samples are
        resampled to a lower rate and cut after their loop to fit
  --rate  highest sample rate kept (default 22050)
  --samples  key-split samples kept per instrument (default 6)

Programs missing from the set get the nearest program of the same General MIDI family
(8 programs each); drum notes without a patch stay silent.  The file goes to
%SystemRoot%\\System32\\drivers\\audiont\\fw\\GUSBANK.BIN (setup copies FW\\*), or anywhere
named by the registry value GusBank.  The driver reads it again when the MIDI device
is next opened, so no restart is needed.
"""
import argparse, math, os, re, struct, sys
import numpy as np

GB_MAGIC = b'AUDGUS01'
LOOP, BIDI, FIXED, ONESHOT = 1, 2, 4, 8

def parse_cfg(path, base):
    progs, drums, d = {}, {}, base
    cur = None
    for line in open(path, encoding='latin1'):
        line = line.split('#')[0].strip()
        if not line: continue
        w = line.split()
        if w[0] == 'dir': d = d or w[1]; continue
        if w[0] == 'bank': cur = progs if w[1] == '0' else None; continue
        if w[0] == 'drumset': cur = drums if w[1] == '0' else None; continue
        if cur is None and w[0].isdigit(): cur = progs        # ULTRASND.INI style list
        if cur is not None and w[0].isdigit() and len(w) > 1:
            opts = dict(x.split('=', 1) for x in w[2:] if '=' in x)
            name = w[1] if '.' in os.path.basename(w[1]) else w[1] + '.pat'
            cur[int(w[0])] = (name, opts)
    return progs, drums, d or ''

def find(d, name):
    p = os.path.join(d, name)
    if os.path.exists(p): return p
    lo = {f.lower(): f for f in os.listdir(os.path.dirname(p) or '.')}
    f = lo.get(os.path.basename(p).lower())
    return os.path.join(os.path.dirname(p), f) if f else None

def read_pat(path):
    b = open(path, 'rb').read()
    if not b.startswith(b'GF1PATCH'): raise ValueError('not a GF1 patch')
    off = 129 + 63
    nsamp = b[off + 6]
    off += 47
    out = []
    for _ in range(nsamp):
        h = b[off:off + 96]; off += 96
        frac = h[7]
        size, ls, le = struct.unpack_from('<III', h, 8)
        rate = struct.unpack_from('<H', h, 20)[0]
        lo, hi, root = struct.unpack_from('<III', h, 22)
        tune = struct.unpack_from('<h', h, 34)[0]
        bal = h[36]
        erate, eoff = h[37:43], h[43:49]
        modes = h[55]
        raw = b[off:off + size]; off += size
        if modes & 1:
            a = np.frombuffer(raw[:size // 2 * 2], dtype='<u2' if modes & 2 else '<i2').astype(np.float64)
            if modes & 2: a -= 32768
            ls //= 2; le //= 2
            a /= 32768.0
        else:
            a = np.frombuffer(raw, dtype=np.uint8 if modes & 2 else np.int8).astype(np.float64)
            if modes & 2: a -= 128
            a /= 128.0
        if modes & 16: a = a[::-1]                               # backward
        out.append(dict(data=a, ls=ls, le=le, rate=rate, lo=lo, hi=hi, root=root, tune=tune, bal=bal,
                        erate=erate, eoff=eoff, modes=modes))
    return out

def note_of(mhz):
    if mhz <= 0: return 60
    return 69 + 12 * math.log2(mhz / 1000.0 / 440.0)

def resample(a, ratio):
    """windowed sinc low-pass + linear resampling (ratio < 1 down)"""
    if ratio >= 0.999: return a
    n = 16
    t = np.arange(-n, n + 1)
    h = np.sinc(t * ratio * 0.9) * np.hanning(2 * n + 1)
    h /= h.sum()
    f = np.convolve(a, h, mode='same')
    x = np.arange(0, len(a) - 1, 1 / ratio)
    return np.interp(x, np.arange(len(a)), f)

def ramp_ms(rate, frm, to):
    """GUS envelope stage time: 8-bit offsets frm -> to at ramp rate byte"""
    inc = rate & 63
    if not inc: return 2000.0
    s = rate >> 6
    frames = abs(to - frm) * 16 * (8 ** s) / inc
    return max(1.0, frames / 44.1)

def code_ms(ms):
    ms = min(max(ms, 1.0), 30000.0)
    return min(255, max(0, round(16 * math.log2(ms))))

def pick(samples, maxs):
    """at most maxs of the key-split samples, spread over the keyboard; each one kept
    takes over the keys of the dropped ones next to it"""
    if len(samples) <= maxs: return samples
    s = sorted(samples, key=lambda x: x['root'])
    idx = sorted(set(round(i * (len(s) - 1) / (maxs - 1)) for i in range(maxs))) if maxs > 1 else [len(s) // 2]
    kept = [dict(s[i]) for i in idx]
    for k in range(len(kept)):
        kept[k]['lo'] = 0 if k == 0 else int(math.sqrt(kept[k - 1]['root'] * kept[k]['root']))
        kept[k]['hi'] = 0 if k == len(kept) - 1 else int(math.sqrt(kept[k]['root'] * kept[k + 1]['root'])) - 1
    return kept

def convert(samples, drum, amp, kb, maxrate, pan_opt, maxs):
    """-> (headers, data bytes) for one instrument"""
    budget = kb * 1024
    samples = pick(samples, maxs)
    keep = []
    for s in samples:
        a = s['data']
        looped = bool(s['modes'] & 4) and s['le'] > s['ls'] + 2
        end = min(len(a), s['le'] + 1) if looped else len(a)
        keep.append((s, a[:end], looped))
    need = sum(len(a) * min(1.0, maxrate / max(s['rate'], 1)) for s, a, _ in keep)
    scale = min(1.0, budget / max(need, 1))
    hdrs, blob = [], bytearray()
    for s, a, looped in keep:
        ratio = min(1.0, maxrate / max(s['rate'], 1)) * scale
        if ratio < 1: ratio = max(ratio, 8000.0 / max(s['rate'], 1))
        ratio = min(ratio, 1.0)
        b = resample(a, ratio)
        rate = max(1000, round(s['rate'] * len(b) / max(len(a), 1)))
        ls = int(round(s['ls'] * len(b) / max(len(a), 1)))
        le = int(round(s['le'] * len(b) / max(len(a), 1)))
        per = budget // max(len(keep), 1)
        if not looped and len(b) > per:                         # cut with a fade
            b = b[:per].copy()
            fade = min(len(b), 256)
            b[-fade:] *= np.linspace(1, 0, fade)
        if looped:
            le = min(le, len(b) - 1); ls = min(ls, le - 1)
            b = np.concatenate([b[:le], b[ls:ls + 1]])          # interpolation guard: loop start after the end
        else:
            b = np.concatenate([b, [0.0]])
        peak = float(np.max(np.abs(b))) or 1.0
        att = min(255, round(-20 * math.log10(peak) / 0.375)) if peak < 1 else 0
        q = np.clip(np.round(b / peak * 127), -128, 127).astype(np.int8)
        e, o = s['erate'], s['eoff']
        attack = ramp_ms(e[0], 0, o[0])
        if s['modes'] & 32:
            # sustain at offset 2 while the key is down, stages 3 - 5 after it
            decay = ramp_ms(e[1], o[0], o[1]) + ramp_ms(e[2], o[1], o[2])
            release = ramp_ms(e[3], o[2], o[3]) + ramp_ms(e[4], o[3], o[4]) + ramp_ms(e[5], o[4], o[5])
            sustain = max(0, o[0] - o[2])
        else:
            # no sustain: the envelope runs through all stages while the key is down
            decay = sum(ramp_ms(e[k], o[k - 1], o[k]) for k in range(1, 6))
            release = ramp_ms(e[3], o[2], o[5]) if o[2] > o[5] else 60.0
            sustain = max(0, o[0] - o[5])
        mode = (LOOP if looped else 0) | (BIDI if looped and s['modes'] & 8 else 0)
        if drum:
            mode |= FIXED
            if not looped: mode |= ONESHOT
        vol = att + (round(-20 * math.log10(amp / 100.0) / 0.375) if amp > 0 else 255)
        vol = int(min(255, max(0, vol)))
        if pan_opt is not None: pan = pan_opt
        else: pan = (s['bal'] * 127 // 15) - 64 if not drum or s['bal'] != 7 else -128
        root = note_of(s['root'])
        rn = int(math.floor(root + 0.5)); fine = int(round((root - rn) * -100)) + 0
        fine = max(-100, min(100, fine))
        lo = max(0, min(127, int(math.ceil(note_of(s['lo']) - 0.01)))) if s['lo'] else 0
        hi = max(0, min(127, int(math.floor(note_of(s['hi']) + 0.01)))) if s['hi'] else 127
        while len(blob) % 32: blob.append(0)
        off = len(blob)
        blob += q.tobytes()
        hdrs.append(struct.pack('<IIIIHBbBBBBbBBBB3x', off, len(q) - 1, ls if looped else 0, le if looped else 0,
                                rate, max(0, min(127, rn)), fine, lo, hi, mode, vol, pan,
                                code_ms(attack), code_ms(decay), code_ms(release), min(255, sustain)))
    while len(blob) % 32: blob.append(0)
    return hdrs, bytes(blob)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('cfg'); ap.add_argument('out')
    ap.add_argument('--dir', default=None)
    ap.add_argument('--kb', type=int, default=32)
    ap.add_argument('--rate', type=int, default=22050)
    ap.add_argument('--samples', type=int, default=6, help='key-split samples kept per instrument')
    ap.add_argument('--name', default='')
    a = ap.parse_args()
    progs, drums, d = parse_cfg(a.cfg, a.dir)
    if not os.path.isabs(d): d = os.path.join(os.path.dirname(a.cfg), d)
    insts = [None] * 256
    def load(n, ent, drum):
        name, opts = ent
        p = find(d, name)
        if not p: print('missing', name, file=sys.stderr); return
        try: s = read_pat(p)
        except Exception as e: print('bad', name, e, file=sys.stderr); return
        amp = float(opts.get('amp', 100))
        pan = opts.get('pan')
        pan = None if pan is None else (0 if pan == 'center' else -64 if pan == 'left' else 63 if pan == 'right' else int(pan) - 64)
        insts[n] = convert(s, drum, amp, a.kb // (2 if drum else 1), a.rate, pan, a.samples)
    for n, e in progs.items():
        if 0 <= n < 128: load(n, e, False)
    for n, e in drums.items():
        if 0 <= n < 128: load(128 + n, e, True)
    # missing programs: the nearest one of the same family
    for n in range(128):
        if insts[n]: continue
        fam = range(n // 8 * 8, n // 8 * 8 + 8)
        cand = [m for m in sorted(fam, key=lambda m: abs(m - n)) if insts[m] and m < 128]
        if cand: insts[n] = insts[cand[0]]
        elif insts[0]: insts[n] = insts[0]
    # write
    dir_off = 32
    data = bytearray()
    entries = []
    pos = dir_off + 256 * 8
    seen = {}
    for n in range(256):
        if not insts[n]: entries.append((0, 0)); continue
        key = id(insts[n])
        if key in seen: entries.append(seen[key]); continue
        hdrs, blob = insts[n]
        rec = struct.pack('<HHI', len(hdrs), 0, len(blob)) + b''.join(hdrs) + blob
        entries.append((pos + len(data), len(rec)))
        seen[key] = entries[-1]
        data += rec
    name = (a.name or os.path.splitext(os.path.basename(a.cfg))[0]).encode()[:11]
    hdr = GB_MAGIC + struct.pack('<III', 256, dir_off, 0) + name.ljust(12, b'\0')
    with open(a.out, 'wb') as f:
        f.write(hdr)
        for o, s in entries: f.write(struct.pack('<II', o, s))
        f.write(data)
    have = sum(1 for e in entries[:128] if e[0]), sum(1 for e in entries[128:] if e[0])
    print('%s: %d bytes, %d programs, %d drum notes' % (a.out, os.path.getsize(a.out), have[0], have[1]))

if __name__ == '__main__':
    main()
