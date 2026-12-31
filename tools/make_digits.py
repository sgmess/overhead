#!/usr/bin/env python3
"""Build main/ui/digits.c, the outlines of the split-flap clock's digits,
from Barlow Condensed Bold (SIL Open Font License 1.1,
https://github.com/jpt/barlow).

    python3 tools/make_digits.py BarlowCondensed-Bold.ttf

The outlines, not images of them: flap.c fills them at the size each screen
needs. Curves are flattened to lines closer than TOL to them.
"""
import math
import os
import struct
import sys

TOL = 0.5  # font units, 1000 to the em: a digit 330 pixels high has 700
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'main', 'ui', 'digits.c')

d = open(sys.argv[1], 'rb').read()
u16 = lambda o: struct.unpack_from('>H', d, o)[0]
i16 = lambda o: struct.unpack_from('>h', d, o)[0]
u32 = lambda o: struct.unpack_from('>I', d, o)[0]
tab = {d[12 + 16 * i:16 + 16 * i].decode(): u32(12 + 16 * i + 8) for i in range(u16(4))}
assert u16(tab['head'] + 18) == 1000, 'units per em'
cap = i16(tab['OS/2'] + 88)


def glyph_id(ch):
    base = tab['cmap']
    for i in range(u16(base + 2)):
        t = base + u32(base + 4 + 8 * i + 4)
        if u16(t) != 4:
            continue
        n = u16(t + 6) // 2
        for s in range(n):
            end, start = u16(t + 14 + 2 * s), u16(t + 16 + 2 * n + 2 * s)
            if start <= ch <= end:
                delta, ro = u16(t + 16 + 4 * n + 2 * s), t + 16 + 6 * n + 2 * s
                if not u16(ro):
                    return (ch + delta) & 0xffff
                return (u16(ro + u16(ro) + 2 * (ch - start)) + delta) & 0xffff
    raise SystemExit('no glyph for %c' % ch)


def contours(g):
    loca = tab['loca']
    at = u32(loca + 4 * g) if u16(tab['head'] + 50) else 2 * u16(loca + 2 * g)
    p = tab['glyf'] + at
    n = i16(p)
    assert n > 0, 'a composite glyph'
    ends = [u16(p + 10 + 2 * i) for i in range(n)]
    p += 10 + 2 * n
    p += 2 + u16(p)
    flags = []
    while len(flags) <= ends[-1]:
        f = d[p]
        p += 1
        flags.append(f)
        if f & 8:
            flags += [f] * d[p]
            p += 1
    axes = []
    for short, same in ((2, 16), (4, 32)):
        v, vals = 0, []
        for f in flags:
            if f & short:
                v += d[p] if f & same else -d[p]
                p += 1
            elif not f & same:
                v += i16(p)
                p += 2
            vals.append(v)
        axes.append(vals)
    pts = list(zip(axes[0], axes[1], [f & 1 for f in flags]))
    start = 0
    for e in ends:
        yield pts[start:e + 1]
        start = e + 1


def flatten(pts):
    # A point between each two off the curve, starting from one on it
    full = []
    for i, a in enumerate(pts):
        b = pts[(i + 1) % len(pts)]
        full.append(a)
        if not a[2] and not b[2]:
            full.append(((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, 1))
    k = next(i for i, q in enumerate(full) if q[2])
    full = full[k:] + full[:k] + [full[k]]
    out, i = [full[0][:2]], 0
    while i < len(full) - 1:
        if full[i + 1][2]:
            out.append(full[i + 1][:2])
            i += 1
            continue
        (x0, y0, _), (x1, y1, _), (x2, y2, _) = full[i:i + 3]
        n = max(1, math.ceil(math.sqrt(math.hypot(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2) / 4 / TOL)))
        for j in range(1, n + 1):
            t = j / n
            out.append(((1 - t) ** 2 * x0 + 2 * t * (1 - t) * x1 + t * t * x2,
                        (1 - t) ** 2 * y0 + 2 * t * (1 - t) * y1 + t * t * y2))
        i += 2
    out = [(round(x), round(y)) for x, y in out]
    return [q for i, q in enumerate(out[:-1]) if q != out[i + 1]]


hhea_n = u16(tab['hhea'] + 34)
s = ['// Made by tools/make_digits.py: do not edit. The digits of Barlow Condensed',
     '// Bold, Copyright 2017 The Barlow Project Authors',
     '// (https://github.com/jpt/barlow), under the SIL Open Font License 1.1:',
     '// main/third_party/Barlow-OFL.txt.', '', '#include "flap.h"', '',
     'const int DIGIT_CAP = %d;' % cap, '']
rows = []
for c in range(10):
    g = glyph_id(48 + c)
    adv = u16(tab['hmtx'] + 4 * min(g, hhea_n - 1))
    pts, ends = [], []
    for con in contours(g):
        pts += flatten(con)
        ends.append(len(pts))
    s.append('static const int16_t P%d[][2] = {' % c)
    line = '   '
    for j, q in enumerate(pts):
        item = ' {%d, %d},' % q
        if len(line) + len(item) > 116:
            s.append(line)
            line = '   '
        line += item
    s += [line, '};', 'static const uint16_t E%d[] = {%s};' % (c, ', '.join(map(str, ends)))]
    rows.append('    {P%d, E%d, %d, %d},' % (c, c, len(ends), adv))
s += ['', 'const digit_t DIGITS[10] = {'] + rows + ['};', '']
open(OUT, 'w').write('\n'.join(s))
print('cap height', cap, 'bytes', os.path.getsize(OUT))
