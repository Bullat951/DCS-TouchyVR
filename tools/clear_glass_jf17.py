"""Makes a JF-17 cockpit livery with clean glass from your own installed DCS files, which are only read.
The stock pictures have a cockpit reflection painted onto the canopy, a pilot and smears onto the displays, and a ghost image onto the HUD glass.
usage: clear_glass_jf17.py "<DCS World>/Mods/aircraft/JF-17" "<Saved Games>/DCS/Liveries" [red,green,blue the HUD glass lets through]"""
import os, struct, sys

NAME = 'Clear glass, purple HUD'
src = os.path.join(sys.argv[1], 'Cockpit', 'Shapes', 'Textures', 'jf17_cpt_')
out = os.path.join(sys.argv[2], 'JF-17-CPT', NAME)
TINT = tuple(int(x) for x in sys.argv[3].split(',')) if len(sys.argv) > 3 else (228, 205, 247)

def colour(c):                                             # one 4x4 block in one colour, DXT
    v = (c[0] * 31 + 127) // 255 << 11 | (c[1] * 63 + 127) // 255 << 5 | (c[2] * 31 + 127) // 255
    return struct.pack('<HHI', v, v, 0)
def alpha(a): return bytes((a, a)) + bytes(6)

def repaint(name, paint):
    """paint(x, y) gets the middle of a block in pixels of the full picture and returns None (keep it) or (colour or None, alpha or None)"""
    b = bytearray(open(src + name + '.dds', 'rb').read())
    h, w = struct.unpack_from('<II', b, 12); mips = struct.unpack_from('<I', b, 28)[0]; kind = bytes(b[84:88])
    if b[:4] != b'DDS ' or kind not in (b'DXT1', b'DXT5'): sys.exit(name + ' is not stored as expected. DCS may have changed it; nothing was written.')
    size, at, done = (8 if kind == b'DXT1' else 16), 128, 0
    for m in range(mips):
        for by in range((max(1, h >> m) + 3) // 4):
            for bx in range((max(1, w >> m) + 3) // 4):
                p = paint(min(w - 1, (bx * 4 + 2) << m), min(h - 1, (by * 4 + 2) << m))
                if p:
                    if p[0] is not None: b[at + size - 8:at + size] = colour(p[0])
                    if p[1] is not None and size == 16: b[at:at + 8] = alpha(p[1])
                    done += m == 0
                at += size
    if at > len(b): sys.exit(name + ' is shorter than expected; nothing was written.')
    return bytes(b), done

SCREENS = [(68, 68, 592, 764), (796, 68, 1320, 764), (68, 1092, 592, 1788)]     # on the display panel
def on_screen(x, y): return any(a <= x < c and b <= y < d for a, b, c, d in SCREENS)
def lens(x, y): return ((x - 955) ** 2 + (y - 433) ** 2) ** .5 / 292            # 1 at the rim of the HUD projector's lens
def lamp(x, y): return 1090 <= x < 1550 and 940 <= y < 1400                     # the green lamp cover in the picture of all small glasses
def hud_glass(x, y): return y >= (44 if x < 284 else 64)                        # below the strips for the edges
def second(x, y): return x >= 304 and y >= 208                                 # its other face: tinted once, not twice

files = {
    'glass_canopy_cln_1': lambda x, y: ((0, 0, 0), 2),
    'glass_canopy_cln_2': lambda x, y: ((0, 0, 0), 2),
    'glass_misc': lambda x, y: None if lamp(x, y) else ((0, 0, 0), 3),
    'glass_misc_roughmet': lambda x, y: None if lamp(x, y) else ((255, 40, 0), 20),
    'mfcd': lambda x, y: ((6, 6, 8), None) if on_screen(x, y) else None,
    'mfcd_roughmet': lambda x, y: ((190, 40, 0), None) if on_screen(x, y) else None,
    'mfcd_glow': lambda x, y: ((8, 8, 16), None),
    'glass_hud': lambda x, y: ((28, 12, 42), 0 if second(x, y) else 8) if hud_glass(x, y) else None,
    'glass_hud_color': lambda x, y: ((255, 255, 255) if second(x, y) else TINT, None) if hud_glass(x, y) else None,
    'hud_1': lambda x, y: ((33, 16, 58), None) if lens(x, y) < 1.01 else None,
}
USE = [('Canopy_Outter', 0, 'glass_canopy_cln_1'), ('Canopy_Inter', 0, 'glass_canopy_cln_2'),
       ('Misc', 0, 'glass_misc'), ('Misc', 13, 'glass_misc_roughmet'), ('Front_MFCD', 0, 'mfcd'), ('Front_MFCD', 13, 'mfcd_roughmet'),
       ('MFCD_Screen_L', 0, 'mfcd_glow'), ('MFCD_Screen_C', 0, 'mfcd_glow'), ('MFCD_Screen_R', 0, 'mfcd_glow'),
       ('HUD', 0, 'glass_hud'), ('HUD', 14, 'glass_hud_color'), ('HUD_Edge', 0, 'glass_hud'), ('HUD_Edge', 14, 'glass_hud_color'), ('Front_HUD_1', 0, 'hud_1')]
made = {n: repaint(n, p) for n, p in files.items()}        # everything first, so that a surprise leaves nothing half done
os.makedirs(out, exist_ok=True)
for n, (b, done) in made.items():
    with open(os.path.join(out, 'clear_jf17_' + n + '.dds'), 'wb') as f: f.write(b)
    print('%-22s %6d blocks repainted' % (n, done))
with open(os.path.join(out, 'description.lua'), 'w', encoding='utf-8') as f:
    f.write('-- Made by DCS-TouchyVR, tools/clear_glass_jf17.py\nlivery = {\n\t{"jf17-mirror", 0, "mirrors", true};\n')
    for m, s, n in USE: f.write('\t{"%s", %d, "clear_jf17_%s", false};\n' % (m, s, n))
    f.write('}\nname = "%s"\n' % NAME)
print('Made', out)
