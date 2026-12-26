#!/usr/bin/env python3
"""Makes an instrument bank for AUDIONT's FM synthesizer (drv/fmbank.h, FMBANK.BIN).

  mkfmbank.py OUT.BIN IN [IN ...]     later inputs replace instruments of earlier ones
  mkfmbank.py --text OUT.TXT IN ...   writes the result as a text bank instead
  mkfmbank.py --builtin OUT.TXT       the built-in instruments (drv/gmpatch.h) as text

Inputs:
  *.txt   AUDIONT text bank (below; tools/fmbank.txt is the built-in set)
  *.op2   DMX GENMIDI (Doom, Heretic, ...): 128 programs + drums 35 - 81, double voices
  *.wopl  WOPL (libADLMIDI / OPL3 Bank Editor): melodic bank 0 and percussion bank 0,
          2 and 4 operators
  *.ibk   Creative IBK (128 SBI instruments): programs, or drums with --drums
  *.sbi   one OPL instrument: give the place as FILE.SBI@N (N = program, or 128 + note)

Text bank: '#' starts a comment.
  name NAME
  prog N | drum NOTE      starts an instrument; then on the same line, any of
      alg=fm|add  fb=0-7  vib=CENTS  trem=0-255  layer=CENTS  tr=SEMITONES  noise=0-255
      flags=N (1 fast LFO, 2 slow LFO)  alg4=none|fmfm|amfm|fmam|amam|double
      conn2=fm|add  fb2=0-7  det2=CENTS  fixed=NOTE
  op w=0-7 m=0-30 dt=CENTS lv=0-127 a d s r=0-127 ks=0-15 vs=0-127
      operators 1 and 2 (and 3, 4 for alg4 != none), as in drv/gmpatch.h:
      w wave (0 sine 1 half-sine 2 abs-sine 3 pulse-sine 4 square 5 saw 6 triangle
      7 organ), m = frequency ratio x 2, lv level, a d r times (1 ms * 2^(x / 9.5)),
      s sustain level (127 = no decay), ks key scaling of the decay, vs velocity sense
  opl mode=1|2|3 n1=N n2=N fine=CENTS perc=NOTE r1=HEX22 [r2=HEX22]
      the OPL2 / OPL3 registers for a hardware FM synthesizer (written for banks made
      from OPL patches): mode 1 = 2 operators, 2 = OPL3 4 operators, 3 = two 2-operator
      voices; r1, r2 = 11 bytes per pair (modulator 20 40 60 80 E0, carrier 20 40 60 80
      E0, C0), n1 / n2 = semitones per pair, fine = cents of voice 2, perc = drum note
The driver reads %SystemRoot%\\System32\\drivers\\audiont\\fw\\FMBANK.BIN (registry FmBank)
when a program opens the MIDI device and no other has it open.
"""
import math, os, re, struct, sys

ALG4 = {'none': 0, 'fmfm': 1, 'amfm': 2, 'fmam': 3, 'amam': 4, 'double': 5}
ALG4N = {v: k for k, v in ALG4.items()}
OPKEYS = ['w', 'm', 'dt', 'lv', 'a', 'd', 's', 'r', 'ks', 'vs']

def new_inst():
    return dict(ops=[[0, 2, 0, 0, 0, 0, 127, 40, 0, 0] for _ in range(4)], alg=0, fb=0, vib=0, trem=0,
                layer=0, tr=0, noise=0, flags=0, alg4=0, conn2=0, fb2=0, det2=0, fixed=0, opl=None)

# ---------------------------------------------------------------- text
def parse_text(path, bank):
    cur, nop = None, 0
    for ln, line in enumerate(open(path, encoding='latin1'), 1):
        line = line.split('#')[0].strip()
        if not line: continue
        w = line.split()
        if w[0] == 'name': bank['name'] = w[1]; continue
        if w[0] in ('prog', 'drum'):
            n = int(w[1]) + (128 if w[0] == 'drum' else 0)
            cur, nop = new_inst(), 0
            bank['inst'][n] = cur
            for kv in w[2:]:
                k, v = kv.split('=')
                if k in ('alg', 'conn2'): cur[k] = 1 if v in ('add', '1') else 0
                elif k == 'alg4': cur[k] = ALG4[v] if v in ALG4 else int(v)
                else: cur[k] = int(v)
            continue
        if w[0] == 'opl':
            if cur is None: raise SystemExit('%s:%d: opl without an instrument' % (path, ln))
            o = dict(mode=1, r=[bytes(11), bytes(11)], n=[0, 0], fine=0, perc=0)
            for kv in w[1:]:
                k, v = kv.split('=')
                if k in ('r1', 'r2'): o['r'][int(k[1]) - 1] = bytes.fromhex(v)
                elif k in ('n1', 'n2'): o['n'][int(k[1]) - 1] = int(v)
                else: o[k] = int(v)
            cur['opl'] = o
            continue
        if w[0] == 'op':
            if cur is None or nop >= 4: raise SystemExit('%s:%d: op without an instrument' % (path, ln))
            for kv in w[1:]:
                k, v = kv.split('=')
                cur['ops'][nop][OPKEYS.index(k)] = int(v)
            nop += 1
            continue
        raise SystemExit('%s:%d: what is "%s"?' % (path, ln, w[0]))

def write_text(path, bank):
    with open(path, 'w', newline='\n') as f:
        f.write('# AUDIONT FM instrument bank (tools/mkfmbank.py)\nname %s\n' % bank.get('name', 'bank'))
        for n in sorted(bank['inst']):
            x = bank['inst'][n]
            head = ('prog %d' % n) if n < 128 else ('drum %d' % (n - 128))
            opts = ['alg=%s' % ('add' if x['alg'] else 'fm'), 'fb=%d' % x['fb']]
            for k in ('vib', 'trem', 'layer', 'tr', 'noise', 'flags'):
                if x[k]: opts.append('%s=%d' % (k, x[k]))
            if x['alg4']:
                opts.append('alg4=%s' % ALG4N[x['alg4']])
                if x['alg4'] == 5: opts += ['conn2=%s' % ('add' if x['conn2'] else 'fm'), 'fb2=%d' % x['fb2'], 'det2=%d' % x['det2']]
            if x['fixed']: opts.append('fixed=%d' % x['fixed'])
            f.write('%s %s\n' % (head, ' '.join(opts)))
            for o in x['ops'][:4 if x['alg4'] else 2]:
                f.write('  op ' + ' '.join('%s=%d' % (k, v) for k, v in zip(OPKEYS, o)) + '\n')
            o = x.get('opl')
            if o:
                f.write('  opl mode=%d n1=%d n2=%d fine=%d perc=%d r1=%s' % (o['mode'], o['n'][0], o['n'][1], o['fine'], o['perc'], o['r'][0].hex()))
                f.write((' r2=%s\n' % o['r'][1].hex()) if o['mode'] > 1 else '\n')

def builtin(root):
    """drv/gmpatch.h -> programs"""
    src = open(os.path.join(root, 'drv', 'gmpatch.h')).read()
    body = src[src.index('g_GmPatch[128]'):]
    bank = dict(name='builtin', inst={})
    n = 0
    for m in re.finditer(r'P\(OP\(([^)]*)\),\s*OP\(([^)]*)\),\s*([^)]*)\)', body):
        x = new_inst()
        x['ops'][0] = [int(v) for v in m.group(1).split(',')]
        x['ops'][1] = [int(v) for v in m.group(2).split(',')]
        g = [int(eval(v.replace('PF_FASTLFO', '1').replace('PF_SLOWLFO', '2'))) for v in m.group(3).split(',')]
        x['alg'], x['fb'], x['vib'], x['trem'], x['layer'], x['tr'], x['noise'], x['flags'] = g[:8]
        bank['inst'][n] = x
        n += 1
        if n == 128: break
    return bank

# ---------------------------------------------------------------- OPL -> AUDIONT
OPL_MULT = [0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15]
OPL_WAVE = [0, 1, 2, 3, 1, 2, 4, 4]          # OPL3 4..7: alternating / camel sine, square, derived square

def rate_code(ms):
    """time -> AUDIONT rate (1 ms * 2^(x / 9.5))"""
    if ms <= 1: return 0
    return max(0, min(127, round(9.5 * math.log2(ms))))

def opl_op(c20, c40, c60, c80, ce0, carrier):
    """the 5 OPL register bytes of an operator -> AUDIONT operator"""
    am, vib, egt, ksr = c20 >> 7 & 1, c20 >> 6 & 1, c20 >> 5 & 1, c20 >> 4 & 1
    mult = OPL_MULT[c20 & 15]
    ksl, tl = c40 >> 6, c40 & 63
    ar, dr = c60 >> 4, c60 & 15
    sl, rr = c80 >> 4, c80 & 15
    ws = OPL_WAVE[ce0 & 7]
    amp = 10 ** (-0.75 * tl / 20)
    lv = round(127 * amp)
    # attack: OPL rate 15 is instant; about 2.8 s at rate 1, halving per step
    a = 0 if ar >= 15 else (127 if ar == 0 else rate_code(2826 / 2 ** (ar - 1) / 4))
    # decay / release: to -96 dB in about 39 s at rate 1, halving per step; AUDIONT's
    # time is the time constant (about 1/7 of that)
    def dec(r): return 127 if r == 0 else rate_code(39280 / 2 ** (r - 1) / 7)
    s = 0 if sl == 15 else round(127 * 10 ** (-3 * sl / 20))
    d = dec(dr)
    if not egt:
        # no sustain phase: the release rate continues while the key is held
        s = 0
        d = min(d, dec(rr)) if sl else dec(rr)
    return [ws, int(mult * 2), 0, lv, a, d, min(127, s), dec(rr), 4 if ksr else 1, 100 if carrier else 40], am, vib

def opl_pair(regs, fbcnt, carrier2=True):
    """regs: (mod20, mod40, mod60, mod80, mode0, car20, car40, car60, car80, care0) -> ops, flags"""
    m, am1, vb1 = opl_op(regs[0], regs[1], regs[2], regs[3], regs[4], False)
    c, am2, vb2 = opl_op(regs[5], regs[6], regs[7], regs[8], regs[9], carrier2)
    cnt = fbcnt & 1
    if cnt: m[9] = 100                     # additive: the "modulator" is heard too
    return m, c, (fbcnt >> 1) & 7, cnt, am1 | am2, vb1 | vb2

def opl_inst(regs, fbcnt, regs2=None, fbcnt2=None, mode4=None, tr=0, fixed=0, det2=0, tr2=0):
    x = new_inst()
    # the registers themselves, for a hardware OPL
    x['opl'] = dict(mode=1 if regs2 is None else (3 if mode4 == 'pseudo' else 2),
                    r=[bytes(regs) + bytes([fbcnt & 0xFF]), bytes(regs2) + bytes([fbcnt2 & 0xFF]) if regs2 is not None else bytes(11)],
                    n=[tr, tr2 if regs2 is not None else 0], fine=det2 if (regs2 is not None and mode4 == 'pseudo') else 0, perc=fixed)
    m, c, fb, cnt, am, vb = opl_pair(regs, fbcnt)
    x['ops'][0], x['ops'][1], x['fb'], x['alg'] = m, c, fb, cnt
    if regs2 is not None:
        m2, c2, fb2, cnt2, am2, vb2 = opl_pair(regs2, fbcnt2)
        x['ops'][2], x['ops'][3] = m2, c2
        am |= am2; vb |= vb2
        if mode4 == 'pseudo':
            x['alg4'], x['conn2'], x['fb2'], x['det2'] = 5, cnt2, fb2, det2
        else:
            # true 4-op: the connection bits of the two pairs pick the algorithm
            x['alg4'] = {(0, 0): 1, (1, 0): 2, (0, 1): 3, (1, 1): 4}[(cnt, cnt2)]
            if cnt2 == 0 and cnt == 0: x['ops'][2][9] = 40
    x['vib'], x['trem'], x['tr'], x['fixed'] = 14 if vb else 0, 24 if am else 0, tr, fixed
    return x

# ---------------------------------------------------------------- OPL bank formats
def sbi_regs(b):
    """16 SBI bytes: mod/car 20, 40, 60, 80, e0, fb/cnt"""
    return (b[0], b[2], b[4], b[6], b[8], b[1], b[3], b[5], b[7], b[9]), b[10]

def parse_sbi(path, n, bank):
    b = open(path, 'rb').read()
    if b[:4] != b'SBI\x1a': raise SystemExit('%s: not an SBI file' % path)
    r, fb = sbi_regs(b[36:52])
    bank['inst'][n] = opl_inst(r, fb)

def parse_ibk(path, bank, drums):
    b = open(path, 'rb').read()
    if b[:4] != b'IBK\x1a': raise SystemExit('%s: not an IBK file' % path)
    for i in range(128):
        r, fb = sbi_regs(b[4 + i * 16:4 + i * 16 + 16])
        if not any(r): continue
        if drums:
            if 35 <= i <= 81: bank['inst'][128 + i] = opl_inst(r, fb)
        else:
            bank['inst'][i] = opl_inst(r, fb)

def parse_op2(path, bank):
    b = open(path, 'rb').read()
    if b[:8] != b'#OPL_II#': raise SystemExit('%s: not a DMX GENMIDI file' % path)
    for i in range(175):
        e = b[8 + i * 36:8 + i * 36 + 36]
        flags, finetune, note = struct.unpack_from('<HBB', e, 0)
        def voice(o):
            v = e[o:o + 16]
            # mod: 20 60 80 e0 ksl(40 hi) tl ; fb ; car: 20 60 80 e0 ksl tl ; pad ; offset
            regs = (v[0], v[4] | v[5], v[1], v[2], v[3], v[7], v[11] | v[12], v[8], v[9], v[10])
            return regs, v[6], struct.unpack_from('<h', v, 14)[0]
        r1, fb1, off1 = voice(4)
        r2, fb2, off2 = voice(20)
        fixed = note if flags & 1 else 0
        double = bool(flags & 4)
        det = round((finetune - 128) * 100 / 64) if double else 0
        x = opl_inst(r1, fb1, r2 if double else None, fb2, 'pseudo', tr=off1, fixed=fixed, det2=det, tr2=off2)
        if i < 128: bank['inst'][i] = x
        else: bank['inst'][128 + 35 + i - 128] = x

def parse_wopl(path, bank):
    b = open(path, 'rb').read()
    if not b.startswith(b'WOPL3-BANK\0'): raise SystemExit('%s: not a WOPL file' % path)
    ver = struct.unpack_from('<H', b, 11)[0]
    nmel, nperc = struct.unpack_from('>HH', b, 13)
    off = 19
    if ver >= 2: off += 34 * nmel + 34 * nperc       # bank names
    isize = 62 if ver < 3 else 66
    def inst(o):
        e = b[o:o + isize]
        noff1, noff2 = struct.unpack_from('>hh', e, 32)
        vel, det2, perc = e[36], struct.unpack_from('b', e, 37)[0], e[38]
        flags, fb1, fb2 = e[39], e[40], e[41]
        ops = []
        for k in range(4):
            q = e[42 + k * 5:47 + k * 5]           # 20 40 60 80 e0 (carrier first in each pair)
            ops.append(q)
        if flags & 4: return None                  # blank
        # WOPL stores carrier then modulator for each pair
        r1 = (ops[1][0], ops[1][1], ops[1][2], ops[1][3], ops[1][4], ops[0][0], ops[0][1], ops[0][2], ops[0][3], ops[0][4])
        r2 = (ops[3][0], ops[3][1], ops[3][2], ops[3][3], ops[3][4], ops[2][0], ops[2][1], ops[2][2], ops[2][3], ops[2][4])
        if flags & 1:                              # 4 operators
            return opl_inst(r1, fb1, r2, fb2, 'pseudo' if flags & 2 else 'true', tr=noff1, fixed=perc, det2=det2, tr2=noff2)
        return opl_inst(r1, fb1, tr=noff1, fixed=perc)
    for i in range(128):
        x = inst(off + i * isize)
        if x: bank['inst'][i] = x
    off += 128 * nmel * isize
    for i in range(128):
        x = inst(off + i * isize)
        if x and 27 <= i <= 87: bank['inst'][128 + i] = x

# ---------------------------------------------------------------- binary
def parse_bin(path, bank):
    b = open(path, 'rb').read()
    if b[:8] != b'AUDFM01\0': raise SystemExit('%s: not an AUDIONT FM bank' % path)
    count, size = struct.unpack_from('<II', b, 8)
    bank['name'] = b[20:32].split(b'\0')[0].decode('latin1') or bank.get('name')
    for n in range(min(count, 256)):
        r = b[32 + n * size:32 + n * size + 56]
        if len(r) < 56 or not r[40]: continue
        x = new_inst()
        for k in range(4):
            o = list(r[k * 10:k * 10 + 10])
            o[2] = o[2] - 256 if o[2] > 127 else o[2]
            x['ops'][k] = o
        (_, x['alg'], x['fb'], x['vib'], x['trem'], x['layer'], x['tr'], x['noise'], x['flags'], x['alg4'],
         x['conn2'], x['fb2'], x['det2'], x['fixed']) = struct.unpack_from('<BBBBBBbBBBBBbB', r, 40)
        q = b[32 + n * size + 56:32 + n * size + 88] if size >= 88 else b''
        if len(q) == 32 and q[0]:
            x['opl'] = dict(mode=q[0], r=[q[1:12], q[12:23]], n=list(struct.unpack_from('<bb', q, 23)),
                            fine=struct.unpack_from('<b', q, 25)[0], perc=q[26])
        bank['inst'][n] = x
def write_bin(path, bank):
    recs = bytearray()
    for n in range(256):
        x = bank['inst'].get(n)
        if not x: recs += bytes(88); continue
        r = bytearray()
        for o in x['ops']:
            vals = [max(0, min(255, v)) if i != 2 else (v & 0xFF) for i, v in enumerate(o)]
            r += bytes(vals)
        r += struct.pack('<BBBBBBbBBBBBbBxx', 1, x['alg'], x['fb'], min(255, x['vib']), min(255, x['trem']),
                         min(255, x['layer']), max(-128, min(127, x['tr'])), x['noise'], x['flags'], x['alg4'],
                         x['conn2'], x['fb2'], max(-128, min(127, x['det2'])), x['fixed'])
        assert len(r) == 56
        o = x.get('opl')
        if o:
            r += bytes([o['mode']]) + bytes(o['r'][0])[:11].ljust(11, b'\0') + bytes(o['r'][1])[:11].ljust(11, b'\0')
            r += struct.pack('<bbbB5x', max(-128, min(127, o['n'][0])), max(-128, min(127, o['n'][1])),
                             max(-128, min(127, o['fine'])), o['perc'] & 0x7F)
        else:
            r += bytes(32)
        assert len(r) == 88
        recs += r
    name = bank.get('name', 'bank').encode()[:11]
    with open(path, 'wb') as f:
        f.write(b'AUDFM01\0' + struct.pack('<III', 256, 88, 0) + name.ljust(12, b'\0'))
        f.write(recs)

def main():
    a = sys.argv[1:]
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    if not a or a[0] in ('-h', '--help'): print(__doc__); return
    if a[0] == '--builtin':
        write_text(a[1], builtin(root)); print('wrote', a[1]); return
    text = a[0] == '--text'
    if text: a = a[1:]
    out, ins = a[0], a[1:]
    bank = dict(name=os.path.splitext(os.path.basename(out))[0], inst={})
    drums = False
    for p in ins:
        if p == '--drums': drums = True; continue
        if '@' in p:
            f, n = p.rsplit('@', 1); parse_sbi(f, int(n), bank); continue
        ext = os.path.splitext(p)[1].lower()
        if ext == '.txt': parse_text(p, bank)
        elif ext == '.bin': parse_bin(p, bank)
        elif ext == '.op2': parse_op2(p, bank)
        elif ext == '.wopl': parse_wopl(p, bank)
        elif ext == '.ibk': parse_ibk(p, bank, drums)
        elif ext == '.sbi': raise SystemExit('%s: give the place, e.g. %s@0' % (p, p))
        else: raise SystemExit('%s: unknown format' % p)
        drums = False
    if text: write_text(out, bank)
    else: write_bin(out, bank)
    n4 = sum(1 for x in bank['inst'].values() if x['alg4'])
    print('%s: %d instruments (%d with 4 operators)' % (out, len(bank['inst']), n4))

if __name__ == '__main__':
    main()
