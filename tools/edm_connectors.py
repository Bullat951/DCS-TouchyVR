"""Read clickable control positions (connectors) from a DCS cockpit .EDM. Read-only.
usage: edm_connectors.py model.EDM out.json"""
import sys, struct, json, math
d = open(sys.argv[1], 'rb').read()
assert d[:3] == b'EDM' and struct.unpack_from('<H', d, 3)[0] == 10
n = struct.unpack_from('<I', d, 5)[0]
S = d[9:9 + n].decode('latin1').split('\0')
class R:
    def __init__(s, o): s.o = o
    def u(s): v = struct.unpack_from('<I', d, s.o)[0]; s.o += 4; return v
    def D(s, k): v = struct.unpack_from('<%dd' % k, d, s.o); s.o += 8 * k; return v
    def name(s):
        k = s.u()
        if k > 300: raise ValueError('name length')
        v = d[s.o:s.o + k]; s.o += k
        if any(c < 32 for c in v): raise ValueError('name')
        return v.decode('latin1')
    def t(s):
        i = s.u()
        if i >= len(S): raise ValueError('string index')
        return S[i]
    def props(s):
        k = s.u()
        if k > 64: raise ValueError('props')
        for _ in range(k):
            t, nm = s.t(), s.t()
            size = {'unsigned int': 4, 'float': 4, 'int': 4, 'osg::Vec2f': 8, 'osg::Vec3f': 12, 'osg::Vec4f': 16}
            z = next((v for q, v in size.items() if t == 'model::Property<%s>' % q), None)
            if z is None: raise ValueError('prop ' + t)
            s.o += z
    def base(s): nm = s.name(); s.u(); s.props(); return nm
    def count(s, lim=200000):
        k = s.u()
        if k > lim: raise ValueError('count')
        return k
def node(r):
    t = r.t()
    if not t.startswith('model::'): raise ValueError('type ' + t)
    t = t[7:]; nd = {'t': t, 'name': r.base()}
    def anim():
        nd['m'], nd['p'], nd['q1'], nd['q2'], nd['s'] = r.D(16), r.D(3), r.D(4), r.D(4), r.D(3)
        nd['pos'] = [(r.u(), [(r.D(1)[0], r.D(3)) for _ in range(r.count())]) for _ in range(r.count(500))]
        nd['rot'] = [(r.u(), [(r.D(1)[0], r.D(4)) for _ in range(r.count())]) for _ in range(r.count(500))]
        nd['scl'] = [(r.u(), [r.D(5) for _ in range(r.count())], [r.D(4) for _ in range(r.count())]) for _ in range(r.count(500))]
    if t == 'Node': pass
    elif t == 'TransformNode': nd['m'] = r.D(16)
    elif t in ('ArgAnimationNode', 'ArgRotationNode', 'ArgPositionNode', 'ArgScaleNode'): anim()
    elif t == 'ArgAnimatedBone': anim(); r.D(16)
    elif t == 'Bone': nd['m'] = r.D(16); r.D(16)
    elif t == 'ArgVisibilityNode': nd['vis'] = [(r.u(), [r.D(2) for _ in range(r.count())]) for _ in range(r.count(500))]
    elif t == 'BillboardNode': r.o += 154
    elif t == 'LodNode': k = r.count(20); r.o += 16 * k
    else: raise ValueError('node type ' + t)
    return nd
# node list: a count, that many nodes, then one parent index per node
types = {i for i, s in enumerate(S) if s.startswith('model::') and s.endswith(('Node', 'Bone'))}
print('strings', len(S), 'types', sorted(S[i] for i in types))
nodes = parents = None; best = (0, '')
root = 9 + n
import re
pat = re.compile(b'|'.join(re.escape(struct.pack('<I', i)) for i in types))
for m in pat.finditer(d, root):
    o = m.start() - 4; c = struct.unpack_from('<I', d, o)[0]
    if not 500 < c < 100000: continue
    r = R(o + 4); L = []
    try:
        for _ in range(c): L.append(node(r))
        # newer files repeat the count, older ones do not
        for skip in (0, 4):
            ps = struct.unpack_from('<%di' % c, d, r.o + skip)
            if all(-1 <= p < c for p in ps): nodes, parents = L, ps; end = r.o + skip + 4 * c; break
        if nodes: break
        best = max(best, (len(L), 'no parents at %d' % r.o))
    except (ValueError, struct.error) as e:
        if len(L) > best[0]: best = (len(L), '%s at %d of %d' % (e, r.o, c))
if not nodes: print('node list not found; best', best); sys.exit(1)
from collections import Counter
print('nodes', len(nodes), Counter(x['t'] for x in nodes))
# row-vector 4x4 (osg): world = local * parent
def mul(a, b): return tuple(sum(a[i * 4 + k] * b[k * 4 + j] for k in range(4)) for i in range(4) for j in range(4))
def T(p): return (1,0,0,0, 0,1,0,0, 0,0,1,0, p[0],p[1],p[2],1)
def Q(q):
    x, y, z, w = q
    return (1-2*(y*y+z*z), 2*(x*y+z*w), 2*(x*z-y*w), 0, 2*(x*y-z*w), 1-2*(x*x+z*z), 2*(y*z+x*w), 0, 2*(x*z+y*w), 2*(y*z-x*w), 1-2*(x*x+y*y), 0, 0,0,0,1)
def at(keys, v): # interpolated key value
    keys = sorted(keys, key=lambda k: k[0])
    if v <= keys[0][0]: return keys[0][1]
    for (f0, a), (f1, b) in zip(keys, keys[1:]):
        if v <= f1:
            t = (v - f0) / (f1 - f0) if f1 > f0 else 1
            if len(a) == 4 and sum(x * y for x, y in zip(a, b)) < 0: b = [-x for x in b]
            c = [x + (y - x) * t for x, y in zip(a, b)]
            if len(a) == 4: l = math.sqrt(sum(x * x for x in c)); c = [x / l for x in c]
            return c
    return keys[-1][1]
ID = T((0, 0, 0))
def local(nd, v=None): # v: {arg: value}, rest is 0
    if nd['t'] in ('TransformNode', 'Bone'): return nd['m']
    if 'p' not in nd: return ID
    v = v or {}; s = nd['s']
    m = (s[0],0,0,0, 0,s[1],0,0, 0,0,s[2],0, 0,0,0,1)
    for a, k in nd['rot']:
        if k: m = mul(m, Q(at(k, v.get(a, 0))))
    m = mul(m, Q(nd['q1'])); p = list(nd['p'])
    for a, k in nd['pos']:
        if k: p = [x + y for x, y in zip(p, at(k, v.get(a, 0)))]
    return mul(mul(m, T(p)), nd['m'])
W = {}
def world(i):
    if i < 0: return ID
    if i not in W: W[i] = mul(local(nodes[i]), world(parents[i]))
    return W[i]
def posed(i, v):
    m = ID
    while i >= 0: m = mul(m, local(nodes[i], v)); i = parents[i]
    return m[12:15]
def travel(i): # tip position at each end of its nearest moving part
    j = i
    while j >= 0:
        for k in ('rot', 'pos'):
            for a, keys in nodes[j].get(k, []):
                f = [x[0] for x in keys]
                if len(f) > 1: return {'arg': a, 'from': [round(x, 5) for x in posed(i, {a: min(f)})], 'to': [round(x, 5) for x in posed(i, {a: max(f)})], 'range': [min(f), max(f)]}
        j = parents[j]
def moves(i): # the same for every argument that moves it
    out, j = {}, i
    while j >= 0:
        for k in ('rot', 'pos'):
            for a, keys in nodes[j].get(k, []):
                f = [x[0] for x in keys]
                if len(f) > 1: out.setdefault(a, [[round(x, 5) for x in posed(i, {a: q(f)})] for q in (min, max)])
        j = parents[j]
    return out
def args(i):
    s = []
    while i >= 0:
        s += [a for k in ('rot', 'pos') for a, _ in nodes[i].get(k, [])]; i = parents[i]
    return sorted(set(s))
ci, ct = S.index('CONNECTORS'), S.index('model::Connector'); out = {}
for m in re.finditer(re.escape(struct.pack('<I', ci)), d[end:]):
    r = R(end + m.start() + 4)
    try:
        c = r.count()
        if not c or struct.unpack_from('<I', d, r.o)[0] != ct: continue
        for _ in range(c):
            if r.u() != ct: raise ValueError('connector type')
            nm = r.base(); p = r.u(); r.props()
            w = world(p); out[nm] = {'pos': [round(v, 5) for v in w[12:15]], 'axes': [round(v, 4) for v in w[0:3] + w[4:7] + w[8:11]], 'args': args(p), 'travel': travel(p), 'moves': moves(p)}
        break
    except (ValueError, struct.error, IndexError) as e: print('connector parse stopped:', e, len(out)); out = {}
print('connectors', len(out)); json.dump(out, open(sys.argv[2], 'w'))
