"""Summarises a GazeRadio performance recording: python read_perf.py <perf-*.csv>
What limited the frame rate, how full memory was, and what shrinking textures could save."""
import csv, statistics as st, sys
from collections import defaultdict

path = sys.argv[1]
def num(v):
    try: return float(v)
    except ValueError: return 0.0
rows = [r for r in csv.DictReader(open(path, encoding='utf-8')) if r.get('look') not in (None, '')]
tex = list(csv.DictReader(open(path.replace('.csv', '-textures.csv'), encoding='utf-8')))
for r in rows:
    for k in r:
        if k not in ('time', 'top1', 'top2', 'top3', 'gpu_limits'): r[k] = num(r[k])
    r['busiest'] = num((r['top1'] or '0:0').split(':')[-1])
fly = [r for r in rows if r['frames'] >= 5]
if not fly: sys.exit('No frames recorded.')
med = lambda rs, k: st.median(r[k] for r in rs)
def line(name, rs):
    if rs: print(f"{name:<22}{len(rs):>5}s {st.mean(r['frames'] for r in rs):>5.0f} {med(rs,'avg_ms'):>6.1f} {med(rs,'p95_ms'):>6.1f} {med(rs,'wait_ms'):>6.1f} {med(rs,'busiest'):>5.0f} {med(rs,'gpu_pct'):>5.0f}"
                 f" {med(rs,'dcs_vram_mb')/1024:>6.1f}/{med(rs,'dcs_vram_budget_mb')/1024:<5.1f}{med(rs,'dcs_shared_mb')/1024:>6.1f} {med(rs,'ram_free_mb')/1024:>6.1f} {med(rs,'own_ms'):>6.2f}")
print('                       time   fps    avg    p95   wait  cpu%  gpu%   DCS VRAM/budget  shared RAMfree  ours ms   (medians; cpu% = busiest thread)')
line('all', fly)
for i in range(0, len(fly), 300): line(fly[i]['time'], fly[i:i + 300])
order = sorted(fly, key=lambda r: r['avg_ms']); q = max(1, len(order) // 5)
line('smoothest fifth', order[:q]); line('slowest fifth', order[-q:])
down = [r for r in fly if r['look'] < -10 and r['agl'] > 100]; up = [r for r in fly if r['look'] > 5 and r['agl'] > 100]
line('looking down', down); line('looking at sky', up)
slow = order[-q:]
def part(f): return 100 * sum(map(bool, map(f, slow))) / len(slow)
print('\nIn the slowest fifth:')
print(f"  GPU at 95% or more                    {part(lambda r: r['gpu_pct'] >= 95):.0f}% of the time")
print(f"  one CPU thread at 90% or more         {part(lambda r: r['busiest'] >= 90):.0f}%")
print(f"  DCS over its video memory budget      {part(lambda r: r['dcs_vram_mb'] > r['dcs_vram_budget_mb'] * .98):.0f}%")
print(f"  under 2 GB of RAM free                {part(lambda r: r['ram_free_mb'] < 2048):.0f}%")
if 'to_gpu_mb' in rows[0]:
    fast = order[:q]
    print(f"  data sent to the card, MB/s           {med(slow,'to_gpu_mb'):.0f} (smoothest fifth: {med(fast,'to_gpu_mb'):.0f})")
    print(f"  shrinker, most at once: {max(r['slim_live'] for r in rows):.0f} textures halved, {max(r['slim_saved_mb'] for r in rows)/1024:.1f} GB less")
spikes = [r for r in fly if r['max_ms'] > 100]
print(f"  seconds with a hitch over 100 ms (whole flight): {len(spikes)}, of which {sum(r['tex_new_mb'] > 20 for r in spikes)} while loading over 20 MB of textures")

# the textures that were alive when they took the most memory
live, total, peak, at = {}, 0, 0, -1
for i, e in enumerate(tex):
    if e['op'] == '-':
        total -= int(live.pop(e['id'], {'bytes': 0})['bytes']); continue
    live[e['id']] = e; total += int(e['bytes'])
    if total > peak: peak, at = total, i
if at < 0: sys.exit('\nNo textures recorded.')
alive = {}
for e in tex[:at + 1]:
    if e['op'] == '-': alive.pop(e['id'], None)
    else: alive[e['id']] = e
snap = tex[at]['t'], peak
GB = 1 << 30
def shrinkable(e): return e['bind'] == '8' and int(e['mips']) > 1 and int(e['samples']) == 1
groups = defaultdict(lambda: [0, 0, 0])
for e in alive.values():
    n = max(int(e['width']), int(e['height']))
    kind = ('picture' if shrinkable(e) else 'other') + (', filled at once' if e['init'] == '1' else ', filled later')
    g = groups[(kind, '4096+' if n >= 4096 else str(1 << (n.bit_length() - 1)))]
    g[0] += 1; g[1] += int(e['bytes'])
    if shrinkable(e): g[2] += int(e['bytes']) * 0.75
print(f"\nTextures alive at the peak ({float(snap[0]) / 60:.0f} min): {snap[1] / GB:.2f} GB in {len(alive)}")
print('kind                      size    count     GB   saved if halved')
for (k, s), (c, b, sv) in sorted(groups.items(), key=lambda x: -x[1][1])[:16]: print(f"{k:<25}{s:>6}{c:>8}{b / GB:>8.2f}{sv / GB:>8.2f}")
r = rows[-1]; print(f"Views: {r['views_all']:.0f} take every level, {r['views_full']:.0f} name them all, {r['views_part']:.0f} take some")
