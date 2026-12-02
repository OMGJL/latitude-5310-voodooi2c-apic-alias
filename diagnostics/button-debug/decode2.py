#!/usr/bin/env python3
# Decode mtdiag-ring (VoodooI2CMultitouchHIDEventDriver) from an mt-N.plist snapshot
import plistlib, sys, struct
FATE = {0:'?',1:'IGNORE_ALL',2:'AFTER_TYPING',3:'NOT_READY',4:'FORWARDED',5:'HELD',6:'SUPPRESSED_REPEAT'}
p = plistlib.load(open(sys.argv[1], 'rb'))
def find(o):
    if isinstance(o, dict):
        if 'mtdiag-ring' in o: return o
        for v in o.values():
            r = find(v)
            if r: return r
    if isinstance(o, list):
        for v in o:
            r = find(v)
            if r: return r
d = find(p)
ring, head = d['mtdiag-ring'], d['mtdiag-head']
print('head', head)
prev = None
for i in range(max(0, head - 1024), head):
    e = ring[(i % 1024) * 16:(i % 1024) * 16 + 16]
    ms = struct.unpack_from('<I', e)[0]
    rid, cc, curcc, rcb, crb, fate, btn, sec, tip, rca, cra, tm = e[4:16]
    mark = ''
    if btn != prev:
        mark = '   <== buttons %s -> %s' % (prev, btn); prev = btn
    if fate != 4: mark += '   !! ' + FATE.get(fate, str(fate))
    print(f'{i:6d} t={ms}ms id={rid} ccElem={cc} curCC={curcc} rc/cr before={rcb}/{crb} after={rca}/{cra} fate={FATE.get(fate,fate)} btn={btn} sec={sec} tips={tm&0x1f:05b} valid0-2={(tm>>5):03b}{mark}')
