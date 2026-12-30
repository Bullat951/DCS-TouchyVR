"""How far and which way a cockpit part turns for an animation argument, seen from the pilot's seat.
usage: edm_rotation.py model.EDM out.json conn.json name=arg ..."""
import sys, json, math, os
out, conn = sys.argv[2], json.load(open(sys.argv[3])); want = dict(a.split('=') for a in sys.argv[4:])
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'edm_connectors.py'), encoding='utf8').read().split("ci, ct = ")[0]
exec(compile(src, 'edm_connectors', 'exec'))
def m3(i, v):
    m = ID
    while i >= 0: m = mul(m, local(nodes[i], v)); i = parents[i]
    return [m[0:3], m[4:7], m[8:11]], m[12:15]
def inv(a):
    (p,q,r),(s,t,u),(v,w,x) = a; D = p*(t*x-u*w)-q*(s*x-u*v)+r*(s*w-t*v)
    return [[(t*x-u*w)/D,(r*w-q*x)/D,(q*u-r*t)/D],[(u*v-s*x)/D,(p*x-r*v)/D,(r*s-p*u)/D],[(s*w-t*v)/D,(q*v-p*w)/D,(p*t-q*s)/D]]
def m33(a, b): return [[sum(a[i][k]*b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
res = {}
for n, arg in want.items():
    arg = int(arg); c = conn[n]['pos']
    for i, nd in enumerate(nodes):
        for a, keys in nd.get('rot', []):
            if a != arg or len(keys) < 2: continue
            ks = sorted(k[0] for k in keys); total = 0; axis = None; steps = []; half = []
            for f0, f1 in zip(ks, ks[1:]):
                R = m33(inv(m3(i, {arg: f0})[0]), m3(i, {arg: f1})[0])
                ang = math.degrees(math.acos(max(-1, min(1, (R[0][0]+R[1][1]+R[2][2]-1)/2))))
                ax = (R[1][2]-R[2][1], R[2][0]-R[0][2], R[0][1]-R[1][0]); l = math.sqrt(sum(x*x for x in ax)) or 1
                ax = tuple(x/l for x in ax)
                cw = ang * (1 if ax[0] - 0.8*ax[1] > 0 else -1)   # axis pointing away from the pilot (forward, down) = clockwise
                if ang > 179: half.append(ang); continue        # a half turn fits both directions: take it from the other steps
                total += cw; axis = axis or [round(x, 2) for x in ax]; steps.append((round(f0,3), round(f1,3), round(cw)))
            if not axis and half:                      # exactly half a turn, both ways fit: taken as clockwise, like the other knobs
                a = [math.sqrt(max(0, (R[q][q] + 1) / 2)) for q in range(3)]; b = max(range(3), key=lambda q: a[q])
                a = [a[q] if q == b else math.copysign(a[q], R[b][q] + R[q][b]) for q in range(3)]
                if a[0] - 0.8*a[1] < 0: a = [-q for q in a]
                axis = [round(q, 2) for q in a]; total = 1e-9
            if not axis: continue
            total += math.copysign(sum(half), total)
            p = m3(i, {arg: ks[0]})[1]; d = 1000*math.dist(p, c)
            print('%-18s arg %d keys %.2f..%.2f clockwise %.0f deg axis %s, %.0f mm from the control %s' % (n, arg, ks[0], ks[-1], total, axis, d, steps[:12]))
            res.setdefault(n, []).append({'range': [ks[0], ks[-1]], 'cw': total, 'axis': axis, 'mm': d})
json.dump(res, open(out, 'w'))
