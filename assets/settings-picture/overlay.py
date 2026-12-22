# Guide lines and labels for the three-quarter render (anchors from model.py), on a canvas with room for labels.
import json, sys
a = json.load(open(sys.argv[1])); OX = 70; W, H = 1150, 900
C = '#c4e6ff'
def sh(p): return (p[0] + OX, p[1])
o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">' % (W, H, W, H),
     '<g fill="none" stroke="%s" stroke-linecap="round">' % C]
def line(p, q, w=1.6, op=0.6, dash=None):
    d = ' stroke-dasharray="%s"' % dash if dash else ''
    return '<line x1="%g" y1="%g" x2="%g" y2="%g" stroke-width="%g" stroke-opacity="%g"%s/>' % (p[0], p[1], q[0], q[1], w, op, d)
def text(x, y, s, size, anchor, op):
    return ('<text x="%g" y="%g" font-family="DejaVu Sans Mono" font-size="%g" fill="%s" stroke="none" fill-opacity="%g" '
            'text-anchor="%s">%s</text>' % (x, y, size, C, op, anchor, s))
def callout(p, elbow, end_x, label, sub):
    p = sh(p); elbow = (elbow[0] + OX, elbow[1]); end_x += OX
    s = '<circle cx="%g" cy="%g" r="5" stroke-width="2.2" stroke-opacity="0.95"/>' % p
    s += '<polyline points="%g,%g %g,%g %g,%g" stroke-width="1.8" stroke-opacity="0.65"/>' % (p[0], p[1], elbow[0], elbow[1], end_x, elbow[1])
    an = 'start' if end_x >= elbow[0] else 'end'
    dx = 10 if an == 'start' else -10
    return s + text(end_x + dx, elbow[1] + 9, label, 30, an, 0.95) + text(end_x + dx, elbow[1] + 36, sub, 18, an, 0.6)
for c in a['corners']:
    o.append(line(sh(c[0]), sh(c[2]), 1.6, 0.45, '8 8'))
for (p, q) in a['gaps']:
    o.append(line(sh(p), sh(q), 1.6, 0.6, '6 6'))
o.append(callout(a['glass'], (760, 250), 930, '720', 'LINES'))
o.append(callout(a['scan'], (780, 420), 930, '60', 'FRAMES'))
o.append(callout(a['buttons'], (900, 540), 960, 'A / B', 'LAYOUT'))
o.append(callout(a['corners'][0][1], (170, 330), 40, 'LANG', 'TEXT'))
x, y = 60 + OX, 820
o.append('<circle cx="%g" cy="%g" r="40" stroke-width="1.8" stroke-opacity="0.5"/><circle cx="%g" cy="%g" r="16" stroke-width="1.5" stroke-opacity="0.45"/>' % (x, y, x, y))
o.append(line((x - 56, y), (x + 56, y), 1.4, 0.45) + line((x, y - 56), (x, y + 56), 1.4, 0.45))
for i, w in enumerate((140, 100, 120)):
    o.append(line((880 + OX, 830 + i * 11), (880 + OX + w, 830 + i * 11), 4, 0.25, '5 4'))
    o.append(line((30 + OX, 180 + i * 11), (30 + OX + w * 0.8, 180 + i * 11), 4, 0.25, '5 4'))
o.append('</g></svg>')
open(sys.argv[2], 'w').write(''.join(o))
