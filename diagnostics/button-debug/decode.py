#!/usr/bin/env python3
# Decode the VoodooI2CHID diagnostic ring from ioreg-hid-diag.plist
import plistlib, sys, struct
p = plistlib.load(open(sys.argv[1], 'rb'))
def find(o):
    if isinstance(o, dict):
        if 'diag-ring' in o: return o
        for v in o.values():
            r = find(v)
            if r: return r
    if isinstance(o, list):
        for v in o:
            r = find(v)
            if r: return r
d = find(p)
ring, head = d['diag-ring'], d['diag-head']
print('total reads', d['diag-total'], 'zero-length', d['diag-zero'], 'head', head)
N, S = 256, 40
start = max(0, head - N)
prev_btn = None
for i in range(start, head):
    e = ring[(i % N) * S:(i % N) * S + S]
    ms, rs = struct.unpack_from('<IH', e, 0)
    line = e[6]
    raw = e[8:8 + max(0, min(rs, 32))]
    rid = raw[2] if len(raw) > 2 else None
    desc = ''
    if rs == 0:
        desc = 'ZERO-LENGTH'
    elif rid == 8 and len(raw) >= 12:
        flags, x, y, scan, cc, btn = raw[3], *struct.unpack_from('<HHH', raw, 4), raw[10], raw[11]
        desc = f'PTP tip={flags&1} conf={(flags>>1)&1} id={(flags>>2)&7} x={x} y={y} scan={scan} cc={cc} BTN={btn:#04x}'
        if btn != prev_btn:
            desc += '   <== button change'
            prev_btn = btn
    elif rid == 1 and len(raw) >= 7:
        desc = f'MOUSE btn={raw[3]:#04x} dx={struct.unpack_from("b", raw, 4)[0]} dy={struct.unpack_from("b", raw, 5)[0]}'
    else:
        desc = f'report id={rid}'
    print(f'{i:6d} t={ms:10d}ms len={rs:3d} lineLow={line} {desc}   raw={raw.hex()}')
