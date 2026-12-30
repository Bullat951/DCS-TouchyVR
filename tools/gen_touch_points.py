"""Front-panel and electrical-panel controls for touch.
usage: gen_touch_points.py <a10|f18|f16|jf17> connectors.json clickables.json clickabledata.lua layer/touch_points.inc lua/touch_map.lua rotation.json
(connectors.json from edm_connectors.py, clickables.json from dump_clickables.lua, rotation.json from edm_rotation.py)"""
import json, math, re, sys
JET = sys.argv.pop(1); HORNET, VIPER, THUNDER = JET == 'f18', JET == 'f16', JET == 'jf17'; NEW = VIPER or THUNDER; A10 = JET == 'a10'
c = json.load(open(sys.argv[1])); e = json.load(open(sys.argv[2])); rot = json.load(open(sys.argv[6])); src = open(sys.argv[3], encoding='utf8', errors='replace').read()
SKIP = ('PNT-LEV-CDU', 'PTR-CBP', 'PNT-MIRROR', 'BOARD-LADDER', 'CANOPY', 'PTR-ARM-SEAT',
        'PTR-FSCP', 'PTR-SEAT-ADJ', 'PTR-EMER-BRK') # left side
# never operated by touch
LOCKED = {'PTR-FIRE-LENG-PULL', 'PTR-FIRE-APU-PULL', 'PTR-FIRE-RENG-PULL', 'PTR-FIRE-EXTING-DISCH', 'PTR-EXT-STORES-JETT', 'PNT-TMB-CMSP-JTSN',
          'PTR-CNP-JETTARM', 'PTR-CNP-JETT-BTN', 'PTR-CANOPY-OPEN', 'PTR-ARM-DWNC-L', 'PTR-BTN-ARM-DWNC-L', 'PTR-DOWNLOCK-OVERRIDE'}
BTN, TUMB, LEV = 1, 2, 4
TOGGLE, HANDLE, CLICKS, LATER = set(), {}, {}, set()
NAMED = {'PNT-LEV-CMSP-BRT': 'CMSP Display Brightness', 'PNT-LEV-RWR-BRT': 'RWR Panel Brightness', 'PNT-LVR-RWR': 'RWR Scope Brightness',
         'PNT-ALT-LEVR-L': 'Altimeter Pressure', 'PNT-ALT-LEVR-R': 'Altimeter ELECT/PNEU'} # DCS gives these no or the same name
if HORNET:
    P = lambda *a: {'pnt_%s' % x for x in a}
    SKIP = tuple(P(497, 498, 499, 475, 477, 480, 482, 575, 260, 505, 506,           # mirrors, stick, pedals, air louvers
                   '07', 262))                                                      # do nothing in DCS
    LOCKED = P(11, 27, 30, 46,                                                      # fire lights and extinguisher
               50, 153, 155, 157, 159, 161, 235, 236, 258, 515,                     # jettison and auxiliary release
               42, 43, 229, 138, 139)                                               # canopy jettison, down lock override, spin recovery
    LATER = P(240, 295)                                                             # brake and wing fold handles: turn and pull in one
    TOGGLE = P(277)                                                                 # push on, push off
    HANDLE = {'pnt_226': 226}                                                       # the gear handle without its emergency pull
    CLICKS = {'pnt_124': 20, 'pnt_126': 20}                                         # degrees per click, one command each
    NAMED = {'pnt_11': 'Left Engine Fire Light', 'pnt_27': 'Right Engine Fire Light', 'pnt_30': 'APU Fire Light', 'pnt_226': 'Landing Gear Handle', 'pnt_213': 'Standby Attitude Cage Knob', 'pnt_291': 'Radar Altimeter Low Altitude / Test',
             'pnt_240': 'Emergency/Parking Brake Handle', 'pnt_295': 'Wing Fold Handle', 'pnt_140': 'HUD Symbology Reject, NORM/REJ 1/REJ 2'}

if VIPER:
    P = lambda *a: {n for n in e if n.endswith(tuple('-%s' % x for x in a))}
    SKIP = tuple(P(796, 786))                                                       # hide the stick, seat height
    LOCKED = P(353, 355, 371, 104,                                                  # emergency, ground and chaff/flare jettison, weapon release
               361, 380, 381, 785, 600, 606)                                        # down lock release, alternate gear, ejection seat, canopy
    TOGGLE = P(401, 97)                                                                 # push on, push off
    NAMED = {'PTR-SAI-LVR-CAGE-P-66': 'Standby Attitude Cage Knob', 'PTR-EHSI-LVR-CRS-44': 'EHSI Course / Brightness Knob', 'PTR-EHSI-LVR-HDG-45': 'EHSI Heading Knob',
             'PTR-CDCP-TMB-FMODE-158': 'Fuel Quantity Selector', 'PTR-SNSR-TMB-RDR-674': 'Clock Winding and Setting Knob', 'PTR-CLCP-TMB-ALT-104': 'ALT REL Button'}
if THUNDER:
    P = lambda *a: {'PNT_%s' % x for x in a}
    SKIP = tuple(P(960, 961, 962, 970, 971, 965, 967))                              # mirrors, stick, flood light direction
    LOCKED = P(506, 507, 508, 843,                                                  # ground and emergency jettison, fire warning light
               502, 503, 733, 972)                                                  # gear override, drag chute, ejection seat
    LATER = P(841)                                                                  # emergency brake handle

def inside(n, f, u):
    if VIPER: return u < 0 and (f > 0.405 or (c[n]['pos'][2] > 0.3 and f > 0.305 and u < -0.55) or n == 'PTR-ELEC-TMB-MPWR-510')
    if THUNDER: return u < 0 and (f > 0.405 or (c[n]['pos'][2] > 0.28 and f > 0.275 and u < -0.6))
    if HORNET: return (f > 0.53 and u > -0.68) or (f > 0.61 and u > -0.8) or n in ('pnt_239', 'pnt_402', 'pnt_403', 'pnt_404')
    return (f > 0.55 and u > -0.68) or n.startswith('PTR-EPP')
def moving(n): # how the control's grip moves over its range, if it moves
    if A10: return c[n]['travel']
    a = str(HANDLE.get(n, e[n]['arg'][0])); m = c[n]['moves'].get(a)
    return {'from': m[0], 'to': m[1]} if m and math.dist(*m) > 0.0015 else None

def behaviour(n):
    x, t = e[n], moving(n)
    if n in LOCKED: return 'X', None
    if n in LATER: return 'R', None
    if n in TOGGLE: return 'B', (x['action'][0], 1, 0)
    k, act, val, lim = x['class'], x['action'], x['arg_value'], x['arg_lim']
    stop = x.get('stop_action') or [0, 0]
    lim = [l[0] if isinstance(l[0], list) else l for l in lim]
    if n == 'PTR-CDCP-TMB-FMODE-158': k, act, val, lim = k[1:], act[1:2], val[1:2], lim[1:2] # without its momentary test
    if n in HANDLE: k, act, val, lim = k[:2], act[:2], val[:2], lim[:2]
    if LEV in k:
        if n not in rot: return 'R', None
        i, t = k.index(LEV), rot[n][0]; per = (t['range'][1] - t['range'][0]) / abs(t['cw'])  # arg units per degree
        return ('P' if BTN in k else 'K'), dict(arg=x['arg'][i], cmd=act[i], per=per, lo=lim[i][0], hi=lim[i][1], rel=bool(x['relative'][i]), pull=act[k.index(BTN)] if BTN in k else None)
    if n == 'PTR-ANTI-SKID': # held by its own magnet: one command sets it, the other clears it
        return 'S', [(0, stop[0], None), (1, act[0], None)]
    if all(q == BTN for q in k) and len(set(val)) == 1:
        return 'B', (act[0], val[0], stop[0])
    if not t and n not in rot: return 'R', None
    pos = {}
    for q, a, v, l in zip(k, act, val, lim):
        if q == TUMB:
            s = abs(v); p = l[0]
            while p <= l[1] + 1e-6: pos.setdefault(round(p, 5 if NEW else 3), (a, None)); p += s
    for q, a, v, l in zip(k, act, val, lim):
        if q == BTN: pos[round(v, 3)] = (a, a)         # springs back to 0 when let go
    if all(q == BTN for q in k): pos.setdefault(0, (act[0], None))
    return ('S' if t else 'T'), [(v, a, sp) for v, (a, sp) in sorted(pos.items())]

rows, seen = [], set()
for m in re.finditer(r'^[ \t]*elements\["([^"]+)"\]\s*=\s*(.*)$', src, re.M):
    n, rest = m.groups()
    if n in seen or n not in c or n not in e: continue
    seen.add(n)
    f, u, r = c[n]['pos']
    if (n.startswith(SKIP) if A10 else n in SKIP) or 'CDU' in n or not inside(n, f, u): continue
    h = e[n].get('hint') or ''
    label = h.strip() or re.sub(r'^(PNT|PTR)-(BTN-|TMB-|LVR-|LEV-)?', '', n).replace('-', ' ')
    if VIPER: label = label.replace('Priority Function Button, ', '').replace('RWR Indicator Control', 'RWR').replace('Rocker Switch, ', '')
    if not A10:
        label = re.split(r' - |,? \((?:LMB|RMB|MW)', label)[0].strip()
        if len(label) > 44: label = label.rsplit(', ', 1)[0]
    label = re.split(r'\. | \(Hold', label)[0].strip()[:44]
    if label.count('(') < label.count(')'): label = label.rstrip(')')
    if '-MFD-L' in n or '-MFCD-L' in n: label = 'Left MFCD ' + label
    if '-MFD-R' in n or '-MFCD-R' in n: label = 'Right MFCD ' + label
    label = NAMED.get(n, label)
    kind, b = behaviour(n)
    d = (0, 0, 0)
    if kind == 'S':
        t = moving(n); a, z = t['from'], t['to']; v = (z[2] - a[2], z[1] - a[1], -(z[0] - a[0])); l = math.sqrt(sum(q * q for q in v)); d = tuple(q / l for q in v)
    if kind in 'TKP':                              # turning this way about the axis raises the argument
        a = rot[n][0]['axis']; d = (a[2], a[1], -a[0])
    rows.append((n, label, kind, b, (r, u, -f), d))
with open(sys.argv[4], 'w', encoding='utf8') as o:
    o.write('// Generated by tools/gen_touch_points.py: name, label, position (x right, y up, z back, metres), kind, flip direction or turning axis\n'
            '// kinds: B push, S pinch and move, T selector and K knob: pinch and twist, P knob that also pulls, R not operated, X locked out\n')
    for n, l, k, b, p, d in rows:
        o.write('    {"%s", L"%s", {%s}, \'%s\', {%s}},\n' % (n, l.replace('\\', '/').replace('"', "'"), ', '.join('%.5ff' % q for q in p), k, ', '.join('%.3ff' % q for q in d)))
with open(sys.argv[5], 'w', encoding='utf8') as o:
    o.write('-- Generated by tools/gen_touch_points.py. Only controls listed here can be operated by touch.\n'
            '-- push:   dev, arg, cmd, value, stop command (toggle: each push flips it between 0 and value)\n-- switch: dev, arg, pos = { { value, cmd, spring command or nil }, ... } from lowest to highest\n'
            '-- knob:   dev, arg, cmd, per (arg units per degree), lo, hi, rel (command takes the change), pull command, click (degrees per click: +1 or -1 each)\nreturn {\n')
    for n, l, k, b, p, d in rows:
        x = e[n]
        if n in TOGGLE: o.write("['%s']={dev=%d,arg=%d,cmd=%d,value=1,toggle=true},\n" % (n, x['device'], x['arg'][0], b[0]))
        elif k == 'B': o.write("['%s']={dev=%d,arg=%d,cmd=%d,value=%g,stop=%d},\n" % (n, x['device'], x['arg'][0], *b))
        if k in 'KP': o.write("['%s']={dev=%d,arg=%d,cmd=%d,per=%.7f,lo=%g,hi=%g%s%s%s,knob=true},\n" % (n, x['device'], b['arg'], b['cmd'], b['per'], b['lo'], b['hi'], ',rel=true' if b['rel'] else '', ',pull=%d' % b['pull'] if b['pull'] else '', ',click=%d' % CLICKS[n] if n in CLICKS else ''))
        if k in 'ST': o.write("['%s']={dev=%d,arg=%d,pos={%s}},\n" % (n, x['device'], x['arg'][0], ','.join('{%g,%d%s}' % (v, a, ',%d' % s if s else '') for v, a, s in b)))
    o.write('}\n')
from collections import Counter
print(Counter(x[2] for x in rows)); print('later:', [x[0] for x in rows if x[2] == 'R'])
for x in rows:
    if x[2] in 'STKP': print(x[2],'  %-24s %s  flips %s' % (x[0], x[3], tuple(round(q, 1) for q in x[5])))
