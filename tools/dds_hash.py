# Fingerprints of DDS textures in folders and zips, the same way layer/perf.inc makes them:
# FNV-1a of the first mip level no larger than 64 pixels.   py dds_hash.py <out.tsv> <folder or zip>...
import sys, os, struct, zipfile
from concurrent.futures import ProcessPoolExecutor
BC8, BC16 = {70,71,72,79,80,81}, {73,74,75,76,77,78,82,83,84,94,95,96,97,98,99}
CC = {b'DXT1':8, b'DXT3':16, b'DXT5':16, b'DXT2':16, b'DXT4':16, b'ATI1':8, b'BC4U':8, b'BC4S':8, b'ATI2':16, b'BC5U':16, b'BC5S':16}
def fnv(b):
    h = 14695981039346656037
    for x in b: h = ((h ^ x) * 1099511628211) & 0xffffffffffffffff
    return h
def one(b):
    if len(b) < 128 or b[:4] != b'DDS ': return None
    h, w = struct.unpack_from('<II', b, 12); mips = max(1, struct.unpack_from('<I', b, 28)[0])
    cc = b[84:88]; at = 128; bc = True
    if cc == b'DX10':
        f = struct.unpack_from('<I', b, 128)[0]; at = 148
        if f in BC8: sz = 8
        elif f in BC16: sz = 16
        else: bc, sz = False, 4
    elif cc in CC: sz = CC[cc]
    else:
        bc = False; bits = struct.unpack_from('<I', b, 88)[0]; sz = bits // 8
        if sz not in (1, 2, 4): return None
    for m in range(mips):
        mw, mh = max(1, w >> m), max(1, h >> m)
        n = (mw + 3) // 4 * ((mh + 3) // 4) * sz if bc else mw * mh * sz
        if max(w >> m, h >> m) <= 64: return w, h, mips, fnv(b[at:at + n])
        at += n
    return w, h, mips, 0
def job(p):
    out = []
    try:
        if p.lower().endswith('.zip'):
            with zipfile.ZipFile(p) as z:
                for i in z.infolist():
                    if i.filename.lower().endswith('.dds'):
                        try: r = one(z.read(i))
                        except Exception: r = None
                        if r: out.append((*r, p, i.filename))
        else:
            with open(p, 'rb') as f: r = one(f.read())
            if r: out.append((*r, p, ''))
    except Exception as e: print('skipped', p, e, file=sys.stderr)
    return out
def main():
    files = []
    for a in sys.argv[2:]:
        if os.path.isfile(a): files.append(a)
        for d, _, fs in os.walk(a): files += [os.path.join(d, f) for f in fs if f.lower().endswith(('.dds', '.zip'))]
    files.sort(key=os.path.getsize, reverse=True); n = 0
    with ProcessPoolExecutor(max_workers=6) as ex, open(sys.argv[1], 'w', encoding='utf-8') as o:
        for r in ex.map(job, files):
            for w, h, m, k, p, i in r: o.write(f'{k:016x}\t{w}\t{h}\t{m}\t{p}\t{i}\n'); n += 1
    print(n, 'textures in', len(files), 'files')
if __name__ == '__main__': main()
