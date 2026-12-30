"""Draws the controllers of the game's Controls screen: runtime/controllers/{xbox,switch,dualsense,wheel}.png, built into
the game (CMakeLists.txt) and shown by runtime/buttons.cpp in place of the game's Sixaxis picture.

  python tools/controller_art.py [name...]     needs Pillow and a Chromium browser (Edge, Chrome, Brave...; BROWSER=<exe>)

Each picture is an SVG made here (no maker's logos), in the coordinates of the reference photo it was measured on, placed
in the game's picture: 512x256 with the pad within x 85..428, y 12..245; saved at twice that size. The points where the
Controls screen's lines start (callouts() in buttons.cpp) are printed: the centres of the sticks in that space.
"""
import glob
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image

OUT = Path(__file__).resolve().parents[1] / "runtime" / "controllers"
W, H, SCALE = 512, 256, 8   # drawn at 8x, saved at 2x


def curve(pts, close=True):
    """A smooth path through the points (centripetal-like Catmull-Rom as Beziers); a point (x, y, 0) is a corner."""
    n = len(pts)
    at = (lambda i: pts[i % n]) if close else (lambda i: pts[max(0, min(n - 1, i))])
    d = f"M{pts[0][0]:.1f},{pts[0][1]:.1f}"
    for i in range(n if close else n - 1):
        p0, p1, p2, p3 = at(i - 1), at(i), at(i + 1), at(i + 2)
        seg = max(1e-3, ((p2[0] - p1[0]) ** 2 + (p2[1] - p1[1]) ** 2) ** 0.5)

        def handle(a, b, c, sign):
            if len(b) > 2:
                return b[0], b[1]
            tx, ty = c[0] - a[0], c[1] - a[1]
            m = max(1e-3, (tx * tx + ty * ty) ** 0.5)
            return b[0] + sign * tx / m * seg / 3, b[1] + sign * ty / m * seg / 3
        c1, c2 = handle(p0, p1, p2, 1), handle(p1, p2, p3, -1)
        d += f"C{c1[0]:.1f},{c1[1]:.1f} {c2[0]:.1f},{c2[1]:.1f} {p2[0]:.1f},{p2[1]:.1f}"
    return d + ("Z" if close else "")


def mirror(left, cx):
    """The whole outline from its left half (top middle, anticlockwise, to bottom middle)."""
    return left + [(2 * cx - p[0], *p[1:]) for p in reversed(left) if abs(p[0] - cx) > 0.5]


def flip(cx, s):
    return f'{s}<g transform="translate({2 * cx},0) scale(-1,1)">{s}</g>'


def grad(name, stops, kind="linear", **kw):
    a = " ".join(f'{k}="{v}"' for k, v in kw.items()) or ('x1="0" y1="0" x2="0" y2="1"' if kind == "linear" else "")
    s = "".join(f'<stop offset="{o}" stop-color="{c}" stop-opacity="{op}"/>' for o, c, op in [(*x, 1)[:3] for x in stops])
    return f'<{kind}Gradient id="{name}" {a}>{s}</{kind}Gradient>'


def blur(name, r):
    return f'<filter id="{name}" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur stdDeviation="{r}"/></filter>'


def stick(x, y, r, well="#000", ring="#4a4e53", top="#5b6066", low="#17191b", grip=True):
    """An analogue stick seen from above: the well in the shell, the knurled rim, the dished cap."""
    u = r / 100
    ticks = "".join(f'<line x1="0" y1="{-66 * u}" x2="0" y2="{-73 * u}" transform="rotate({a})"/>' for a in range(0, 360, 6)) if grip else ""
    return f'''<g transform="translate({x},{y})">
<circle r="{r * 1.09}" fill="#fff" opacity=".10" cy="{2.5 * u}"/><circle r="{r * 1.05}" fill="{ring}"/>
<circle r="{r}" fill="{well}"/><circle r="{r * .97}" fill="url(#well)"/>
<ellipse cy="{12 * u}" rx="{78 * u}" ry="{80 * u}" fill="#000" opacity=".75" filter="url(#soft)"/>
<circle r="{76 * u}" fill="{low}"/><circle r="{76 * u}" fill="url(#rim)"/>
<g stroke="#000" stroke-opacity=".55" stroke-width="{2.6 * u}">{ticks}</g>
<circle r="{61 * u}" fill="{low}"/><circle r="{59 * u}" fill="url(#cap)"/>
<circle r="{59 * u}" fill="none" stroke="{top}" stroke-opacity=".75" stroke-width="{2.5 * u}"/>
<ellipse cy="{-30 * u}" rx="{38 * u}" ry="{17 * u}" fill="#fff" opacity=".07" filter="url(#soft)"/></g>'''


def common(soft):
    return (blur("soft", soft) + blur("wide", soft * 5) + blur("fine", soft * .35)
            + grad("well", [(0, "#000"), (.7, "#08090a"), (1, "#2b2e31")])
            + grad("rim", [(0, "#70767c"), (.35, "#3c4044"), (1, "#141618")])
            + grad("cap", [(0, "#1d1f22"), (.55, "#33373b"), (1, "#50555a")])
            + grad("btn", [(0, "#4d5257"), (.5, "#26292c"), (1, "#121416")]))


def xbox():
    cx = 225
    body = mirror([(225, 16), (166, 16), (150, 12.5), (134, 11.5), (115, 16), (95, 23), (76, 32), (62, 41), (55, 51), (48, 67), (35, 100),
                   (22, 137), (10, 177), (4, 205), (1, 230), (1, 256), (5, 276), (13, 291), (27, 304), (46, 311), (65, 300), (80, 283),
                   (95, 262), (108, 245), (120, 233), (133, 227.5), (150, 225.3), (225, 225)], cx)
    back = mirror([(225, 8.5), (166, 8.5, 0), (152, 1.5), (135, 0.5), (118, 3), (100, 8.5), (85, 16), (74, 22, 0), (67, 37, 0), (90, 60, 0), (225, 60)], cx)
    trigger = curve([(74, 22, 0), (85, 16), (100, 8.5), (118, 3), (135, .8), (152, 2), (163, 8.5, 0), (158, 15, 0), (150, 12.5), (134, 11.2), (115, 15.5), (95, 22.5), (69, 35, 0)])
    panel = mirror([(225, 16.5), (160, 16.5, 0), (149, 13.5), (150, 22), (160, 34), (170, 46), (180, 56), (194, 61.5), (225, 62)], cx)
    d = curve(body)
    face = ""
    for x, y, t, c in ((341.5, 54, "Y", "#f5c12e"), (310, 85.5, "X", "#2aa3ea"), (375, 85.5, "B", "#ee4a3f"), (341.5, 117, "A", "#86d14f")):
        face += f'''<circle cx="{x}" cy="{y + 1.5}" r="17" fill="#000" opacity=".6" filter="url(#fine)"/><circle cx="{x}" cy="{y}" r="16" fill="#050606"/>
<circle cx="{x}" cy="{y}" r="14.6" fill="url(#gloss)"/>
<text x="{x}" y="{y + 7.9}" font-family="Segoe UI" font-weight="700" font-size="22" text-anchor="middle" fill="{c}">{t}</text>
<path d="M{x - 12},{y - 4}A12.6 12.6 0 0 1 {x + 12},{y - 4}Q{x},{y - 9.5} {x - 12},{y - 4}Z" fill="#fff" opacity=".20"/>'''
    small = ""
    for x in (191.5, 258):
        small += f'<circle cx="{x}" cy="86" r="10" fill="#000" opacity=".55"/><circle cx="{x}" cy="85" r="9.2" fill="url(#btn)"/>'
    small += '''<g fill="none" stroke="#f2f2f2" stroke-width="1.5"><path d="M190,87.3H186.2V80.6H194V82.6"/><rect x="190.3" y="83.8" width="7.2" height="5.4"/>
<path d="M253,81.4H263.2M253,85H263.2M253,88.6H263.2" stroke-width="1.7"/></g>'''
    arm = "M157,125Q157,123.500 158.500,123.500H171Q172.500,123.500 172.500,125V149H197Q199,149 199,151V167Q199,169 197,169H174.500V193Q174.500,194.500 173,194.500H156Q154.500,194.500 154.500,193V169H131Q129.500,169 129.500,167V151Q129.500,149 131,149H154.500V125Z"
    svg = f'''<defs>{common(2)}{grad("body", [(0, "#4a4f54"), (.12, "#383c40"), (.5, "#2a2d30"), (1, "#17191b")])}
{grad("gloss", [(0, "#3a3d40"), (.5, "#0c0d0e"), (1, "#1b1d1f")])}{grad("bump", [(0, "#4b4f54"), (.4, "#1b1d1f"), (1, "#050606")])}
{grad("panel", [(0, "#4a4e53"), (.25, "#2c2f32"), (1, "#202224")])}{grad("dp", [(0, "#4a4e52"), (.5, "#1f2123"), (1, "#0d0e0f")])}
{grad("dish", [(0, "#0b0c0d"), (1, "#3d4145")])}<clipPath id="in"><path d="{d}"/></clipPath></defs>
<path d="{curve(back)}" fill="#0a0b0c"/>{flip(cx, f'<path d="{trigger}" fill="url(#bump)"/>')}
<path d="{d}" fill="url(#body)"/><g clip-path="url(#in)">
<path d="{curve(panel)}" fill="#000" opacity=".5" transform="translate(0,1.500)"/><path d="{curve(panel)}" fill="url(#panel)"/>
{flip(cx, '<ellipse cx="35" cy="265" rx="26" ry="60" fill="#5b6167" opacity=".34" filter="url(#wide)" transform="rotate(14 35 265)"/><path d="M108,245Q75,290 48,311" stroke="#000" stroke-width="14" fill="none" opacity=".55" filter="url(#soft)"/>')}
<path d="M120,233Q133,225.500 150,225.300H300Q317,225.500 330,233" stroke="#000" stroke-width="12" fill="none" opacity=".5" filter="url(#soft)"/>
<path d="{d}" fill="none" stroke="#a9b0b6" stroke-opacity=".5" stroke-width="2.200" filter="url(#fine)"/></g>
<circle cx="225" cy="39.500" r="18" fill="#08090a"/><circle cx="225" cy="39.500" r="16.600" fill="url(#btn)"/><circle cx="225" cy="39.500" r="16.800" fill="none" stroke="#f4f6f8" stroke-width="1.900"/>
<circle cx="164" cy="159.500" r="37" fill="url(#dish)"/><circle cx="164" cy="159.500" r="35.600" fill="#1b1d1f"/>
<g transform="translate(-0.300,.3)"><path d="{arm}" fill="#000" opacity=".8" transform="translate(0,3)" filter="url(#fine)"/><path d="{arm}" fill="url(#dp)" stroke="#5c6166" stroke-width=".8"/>
<circle cx="164.300" cy="159" r="8" fill="#000" opacity=".28" filter="url(#fine)"/></g>
{stick(108, 85.5, 29)}{stick(284.5, 154.5, 29)}{small}{face}'''
    return svg, (0, 0, 450, 312), [(108, 85.5), (284.5, 154.5)]


def switch():
    cx = 420
    body = mirror([(420, 171), (330, 172), (250, 177), (180, 187), (130, 198), (100, 208), (83, 222), (72, 240), (62, 270), (52, 320), (42, 370),
                   (28, 440), (16, 520), (7, 590), (4, 640), (10, 670), (22, 692), (42, 710), (65, 718.5), (88, 719), (110, 711), (130, 693), (150, 662),
                   (170, 625), (190, 585), (203, 565), (218, 552), (240, 547), (300, 547), (420, 547)], cx)
    back = mirror([(420, 150), (300, 151), (280, 148), (262, 141), (245, 139), (210, 142), (170, 150), (140, 161), (115, 180), (96, 210, 0), (140, 260, 0), (420, 260)], cx)
    trigger = curve([(96, 210, 0), (115, 180), (140, 161), (170, 150), (210, 142), (245, 139), (262, 141), (284, 150), (292, 155, 0), (240, 160), (185, 170), (140, 186)])
    d = curve(body)
    face = ""
    for x, y, t in ((642, 257, "X"), (577, 314, "Y"), (707, 314, "A"), (642, 371, "B")):
        face += f'''<circle cx="{x}" cy="{y + 4}" r="33" fill="#000" opacity=".6" filter="url(#fine)"/><circle cx="{x}" cy="{y}" r="31.500" fill="#0a0b0c"/>
<circle cx="{x}" cy="{y}" r="29" fill="url(#face)"/><circle cx="{x}" cy="{y}" r="28.300" fill="none" stroke="url(#edge)" stroke-width="1.800"/>
<text x="{x}" y="{y + 11}" font-family="Segoe UI" font-weight="600" font-size="31" text-anchor="middle" fill="#e4e7ea">{t}</text>'''
    small = ""
    for x, y, r in ((317, 249, 20), (523, 249, 20), (480, 314, 20)):
        small += f'<circle cx="{x}" cy="{y}" r="{r + 2.5}" fill="#0a0b0c"/><circle cx="{x}" cy="{y}" r="{r}" fill="url(#face)"/><circle cx="{x}" cy="{y}" r="{r - .8}" fill="none" stroke="url(#edge)" stroke-width="1.400"/>'
    small += '''<circle cx="480" cy="314" r="26.500" fill="none" stroke="#121416" stroke-width="2"/>
<g stroke="#e4e7ea" stroke-width="3.600" fill="none"><path d="M307,249H327M513,249H533M523,239V259"/></g>
<path d="M480,303L491,313H488V323H472V313H469Z" fill="#e4e7ea"/><rect x="477.500" y="316" width="5" height="7" fill="#26292c"/>
<rect x="343" y="297" width="35" height="34" rx="7" fill="#0a0b0c"/><rect x="345.500" y="299.500" width="30" height="29" rx="5" fill="url(#face)"/><circle cx="360.500" cy="314" r="9" fill="#17191b" stroke="#6c7278" stroke-width="1.500"/>'''

    def cross(x, y, a, w, r):
        return (f"M{x - w},{y - a + r}Q{x - w},{y - a} {x - w + r},{y - a}H{x + w - r}Q{x + w},{y - a} {x + w},{y - a + r}V{y - w}H{x + a - r}Q{x + a},{y - w} {x + a},{y - w + r}"
                f"V{y + w - r}Q{x + a},{y + w} {x + a - r},{y + w}H{x + w}V{y + a - r}Q{x + w},{y + a} {x + w - r},{y + a}H{x - w + r}Q{x - w},{y + a} {x - w},{y + a - r}"
                f"V{y + w}H{x - a + r}Q{x - a},{y + w} {x - a},{y + w - r}V{y - w + r}Q{x - a},{y - w} {x - a + r},{y - w}H{x - w}Z")
    grip = '''<path d="M40,300L205,549L160,760H-20V300Z" fill="url(#grip)"/><path d="M40,300L205,549L160,760H-20V300Z" fill="url(#dots)"/>
<path d="M52,331L205,549" stroke="#000" stroke-opacity=".6" stroke-width="5"/><path d="M50,334L202,551" stroke="#aeb5bb" stroke-opacity=".55" stroke-width="2"/>
<path d="M214,556Q185,592 165,640T112,712" stroke="#000" stroke-width="34" fill="none" opacity=".5" filter="url(#soft)"/>
<ellipse cx="62" cy="560" rx="26" ry="120" fill="#9aa1a8" opacity=".25" filter="url(#wide)" transform="rotate(9 62 560)"/>'''
    svg = f'''<defs>{common(4)}{grad("body", [(0, "#8b9197"), (.1, "#6a7076"), (.35, "#4b5055"), (.62, "#34383c"), (1, "#25282b")], gradientUnits="userSpaceOnUse", x1=0, y1=171, x2=0, y2=560)}
{grad("face", [(0, "#6a6f75"), (.45, "#3f4347"), (1, "#25282b")])}{grad("edge", [(0, "#b6bcc2"), (.5, "#555a5f"), (1, "#2a2d30")])}
{grad("bump", [(0, "#5e6368"), (.45, "#34383b"), (1, "#141618")])}{grad("grip", [(0, "#4b5055"), (.5, "#3b3f43"), (1, "#2a2d30")], gradientUnits="userSpaceOnUse", x1=0, y1=330, x2=0, y2=720)}
{grad("dp", [(0, "#5a5f64"), (.5, "#34383b"), (1, "#26292c")])}<pattern id="dots" width="6" height="6" patternUnits="userSpaceOnUse"><circle cx="1.500" cy="1.500" r="1.100" fill="#000" opacity=".22"/><circle cx="4.500" cy="4.500" r="1.100" fill="#fff" opacity=".06"/></pattern>
<clipPath id="in"><path d="{d}"/></clipPath></defs>
<path d="{curve(back)}" fill="#33373a"/><path d="M300,153H540" stroke="#7b8187" stroke-width="3"/>{flip(cx, f'<path d="{trigger}" fill="url(#bump)"/><path d="M130,176Q175,150 245,143" stroke="#fff" stroke-opacity=".25" stroke-width="3" fill="none" filter="url(#fine)"/>')}
<path d="{d}" fill="url(#body)"/><g clip-path="url(#in)">
<g fill="none" stroke="#1b1d1f" stroke-opacity=".28" stroke-width="2.500"><path d="M170,200V225H230V195M205,190V240M260,205H300M540,205H590M610,195V225H670M480,275Q440,290 440,330T470,380M395,430H445M420,405V455M560,470L600,500"/><circle cx="290" cy="205" r="9"/><circle cx="550" cy="205" r="9"/><circle cx="420" cy="430" r="13"/><circle cx="292" cy="428" r="92"/></g>
<path d="M215,535H625" stroke="#000" stroke-opacity=".5" stroke-width="5"/><path d="M225,541H615" stroke="#9ba2a8" stroke-opacity=".45" stroke-width="2"/>
{flip(cx, grip)}<path d="{d}" fill="none" stroke="#c3c9ce" stroke-opacity=".5" stroke-width="5" filter="url(#fine)"/></g>
<path d="{cross(291, 430, 66, 24, 8)}" fill="#08090a"/><path d="{cross(291, 430, 60, 18.5, 5)}" fill="url(#dp)" stroke="#73797f" stroke-width="1.500"/>
<g fill="#d5d9dd"><path d="M291,383L297,393H285ZM291,477L297,467H285ZM244,430L254,424V436ZM338,430L328,424V436Z"/></g><circle cx="291" cy="430" r="13" fill="#000" opacity=".25" filter="url(#fine)"/>
{stick(190, 313, 66, ring="#5d6267")}{stick(531, 425, 66, ring="#5d6267")}{small}{face}'''
    return svg, (4, 139, 836, 719), [(190, 313), (531, 425)]


def dualsense():
    cx = 948
    body = mirror([(948, 28), (800, 32), (620, 43), (490, 58), (360, 78), (255, 102), (212, 132), (185, 170), (160, 230), (130, 310), (95, 420), (65, 560),
                   (40, 720), (24, 880), (20, 980), (30, 1080), (55, 1145), (95, 1192), (165, 1232), (220, 1248), (270, 1250), (303, 1230), (325, 1180), (350, 1090),
                   (378, 1000), (415, 920), (455, 860), (490, 831), (530, 817), (620, 819), (948, 820)], cx)
    trigger = curve([(245, 112, 0), (248, 72), (300, 38), (360, 22), (420, 18), (482, 24), (494, 60, 0), (494, 75, 0), (360, 95, 0)])
    dark = mirror([(948, 300, 0), (608, 300, 0), (609, 370), (592, 428), (525, 508), (462, 588), (410, 685), (340, 815), (285, 940), (240, 1070), (205, 1180), (182, 1290, 0), (948, 1290, 0)], cx)
    pad = mirror([(948, 20, 0), (640, 24, 0), (592, 62), (582, 100), (590, 160), (610, 270), (630, 350), (660, 402), (712, 431), (800, 434), (948, 434)], cx)
    glow = mirror([(948, 20, 0), (640, 14, 0), (577, 58), (563, 100), (570, 160), (592, 275), (612, 358), (644, 420), (700, 451), (800, 455), (948, 455)], cx)
    d = curve(body)
    petal = '<path d="M-52,-105Q-52,-157 0,-157T52,-105V-78Q52,-66 8,-28Q0,-21 -8,-28Q-52,-66 -52,-78Z" fill="{}" {}/>'
    dp = ""
    for a in (0, 90, 180, 270):
        dp += (f'<g transform="translate(369,368) rotate({a})">' + petal.format("#55595f", 'opacity=".55" filter="url(#fine)" transform="translate(0,6)"') + petal.format("#8f949a", "")
               + f'<g transform="scale(.93) translate(0,-7)">{petal.format("url(#white)", "")}</g><path d="M0,-134L14,-112H-14Z" fill="#6d7278"/></g>')
    sym = {"t": '<path d="M0,-33L31,21H-31Z"/>', "s": '<rect x="-24" y="-24" width="48" height="48"/>', "o": '<circle r="29"/>', "x": '<path d="M-25,-25L25,25M25,-25L-25,25"/>'}
    face = ""
    for x, y, t in ((1526, 232, "t"), (1388, 371, "s"), (1664, 371, "o"), (1526, 508, "x")):
        face += f'''<g transform="translate({x},{y})"><circle r="68" cy="7" fill="#3c4046" opacity=".55" filter="url(#fine)"/><circle r="66" fill="#85898f"/><circle r="61" fill="url(#clear)"/>
<path d="M-46,-24A52 52 0 0 1 46,-24Q0,-52 -46,-24Z" fill="#fff" opacity=".85" filter="url(#fine)"/><g fill="none" stroke="#5a5f66" stroke-width="7" stroke-linejoin="round">{sym[t]}</g></g>'''
    pills = ""
    for x, a in ((514, -9), (1382, 9)):
        pills += f'<g transform="translate({x},167) rotate({a})"><rect x="-29" y="-45" width="58" height="92" rx="27" fill="#6f747a"/><rect x="-25" y="-43" width="50" height="86" rx="25" fill="url(#white)"/></g>'
    pills += '<g stroke="#5a5f66" stroke-width="7" stroke-linecap="round"><path d="M492,103L498,110M507,94V106M523,101L517,108M1380,93H1398M1380,102H1398M1380,111H1398"/></g>'
    svg = f'''<defs>{common(9)}{grad("white", [(0, "#ffffff"), (.5, "#eceef1"), (1, "#cfd3d8")])}{grad("clear", [(0, "#f6f8fa"), (.6, "#d3d7dc"), (1, "#b4b9bf")])}
{grad("body", [(0, "#ffffff"), (.25, "#eef0f3"), (.7, "#d8dce1"), (1, "#a9aeb5")])}{grad("dark", [(0, "#2d3034"), (.35, "#1d1f22"), (1, "#0f1011")], gradientUnits="userSpaceOnUse", x1=0, y1=400, x2=0, y2=1240)}
{grad("pad", [(0, "#ffffff"), (.7, "#eceef1"), (1, "#d5d9de")])}{grad("trig", [(0, "#5b6066"), (.4, "#2b2e32"), (1, "#101113")])}{grad("led", [(0, "#3f6fff"), (.6, "#2a55f0"), (1, "#4f86ff")])}
<clipPath id="in"><path d="{d}"/></clipPath></defs>
{flip(cx, f'<path d="{trigger}" fill="url(#trig)"/><path d="M262,72Q350,34 478,36" stroke="#fff" stroke-opacity=".28" stroke-width="7" fill="none" filter="url(#fine)"/>')}
<path d="{d}" fill="url(#body)"/><g clip-path="url(#in)">
{flip(cx, '<path d="M255,102Q170,150 95,420T20,980Q30,1190 220,1250" stroke="#6f757d" stroke-width="46" fill="none" opacity=".55" filter="url(#wide)"/>')}
<path d="{curve(dark)}" fill="#33373b" transform="translate(0,-9)"/><path d="{curve(dark)}" fill="url(#dark)"/>
{flip(cx, '<path d="M378,985Q318,1110 268,1262L340,1262L400,985Z" fill="#c9cdd2"/><path d="M590,440Q470,585 410,695T285,950T205,1190" stroke="#7f858c" stroke-opacity=".5" stroke-width="7" fill="none" filter="url(#fine)"/>')}
<path d="M480,840Q530,812 620,819H1276Q1366,812 1416,840" stroke="#000" stroke-width="34" fill="none" opacity=".6" filter="url(#soft)"/>
<path d="{curve(glow)}" fill="#3d6bff" opacity=".6" filter="url(#soft)"/><path d="{curve(glow)}" fill="url(#led)"/><path d="{curve(pad)}" fill="#8f959c"/><path d="{curve(pad)}" fill="url(#pad)" transform="translate(0,-5)"/>
<path d="{d}" fill="none" stroke="#7c828a" stroke-width="9"/></g>
<g fill="#000">{"".join(f'<circle cx="{x}" cy="487" r="9"/>' for x in (880, 914, 948, 982, 1016))}{"".join(f'<circle cx="{x}" cy="516" r="9"/>' for x in (897, 931, 965, 999))}</g>
<ellipse cx="948" cy="612" rx="58" ry="44" fill="#050506"/><ellipse cx="948" cy="609" rx="54" ry="40" fill="url(#btn)"/><path d="M948,588L972,609H965V629H931V609H924Z" fill="#a7adb4"/>
<rect x="904" y="711" width="88" height="28" rx="14" fill="#050506"/><rect x="907" y="712" width="82" height="22" rx="11" fill="#5a5f65"/><circle cx="948" cy="771" r="9" fill="#050506"/>
{flip(cx, f'<circle cx="650" cy="629" r="160" fill="#000" opacity=".35"/><circle cx="650" cy="629" r="157" fill="#202326"/>')}
{stick(650, 629, 122, ring="#3f4347")}{stick(1246, 629, 122, ring="#3f4347")}{dp}{pills}{face}'''
    return svg, (18, 16, 1878, 1252), [(650, 629), (1246, 629)]


def wheel():
    """A leather rim on a drilled aluminium three-spoke centre, with shift paddles and a pedal set (512x256 space)."""
    c = "translate(195,104)"
    stitches = "".join(f'<line x1="0" y1="-71.800" x2="1.400" y2="-74" transform="rotate({a})"/>' for a in range(0, 360, 4))
    plate = '''M-66,-13Q-40,-20 -26,-20Q0,-34 26,-20Q40,-20 66,-13L69,2Q46,2 30,14Q21,24 15,69L-15,69Q-21,24 -30,14Q-46,2 -69,2Z'''
    holes = "".join(f'<circle cx="{s * x}" cy="{y}" r="{r}"/>' for s in (-1, 1) for x, y, r in ((57, -6, 3.2), (47, -8, 3.2))) + "".join(f'<circle cx="0" cy="{y}" r="{r}"/>' for y, r in ((38, 4.5), (50, 4), (60, 3)))
    btn = "".join(f'<circle cx="{s * 34}" cy="{y}" r="4.200" fill="#0b0c0d"/><circle cx="{s * 34}" cy="{y - .3}" r="3.300" fill="url(#{f})"/>' for s, y, f in ((-1, -11, "red"), (1, -11, "red"), (-1, 1, "btn"), (1, 1, "btn")))
    pedals = ""
    for x, w in ((300, 22), (327, 22), (354, 22)):
        pedals += f'''<rect x="{x + w / 2 - 3}" y="150" width="6" height="42" fill="url(#steel)"/><rect x="{x}" y="176" width="{w}" height="50" rx="4" fill="#3a3e42"/>
<rect x="{x + .8}" y="176.500" width="{w - 1.6}" height="47.500" rx="3.500" fill="url(#steel)"/><g fill="#1a1c1e">{"".join(f'<circle cx="{x + w * f}" cy="{y}" r="2"/>' for y in (184, 193, 202, 211) for f in (.28, .72))}</g>'''
    svg = f'''<defs>{common(1.6)}{grad("steel", [(0, "#f1f3f5"), (.35, "#b9bfc5"), (.55, "#d9dde0"), (1, "#7b8188")])}{grad("red", [(0, "#ff7a6b"), (.5, "#d22b22"), (1, "#7e120d")])}
{grad("leather", [(0, "#5d6267"), (.3, "#2c2f32"), (.7, "#191b1d"), (1, "#0a0b0c")])}{grad("base", [(0, "#3a3e42"), (1, "#131517")])}</defs>
<path d="M288,228L293,156Q294,150 300,150H376Q382,150 383,156L388,228Q388,240 376,240H300Q288,240 288,228Z" fill="url(#base)" stroke="#5e6368" stroke-width="1"/>{pedals}
<g transform="{c}"><path d="M-62,-32Q-82,-26 -78,4L-60,2V-26ZM62,-32Q82,-26 78,4L60,2V-26Z" fill="url(#steel)" stroke="#4a4e53"/>
<path d="{plate}" fill="#000" opacity=".5" filter="url(#fine)" transform="translate(0,2.500)"/><path d="{plate}" fill="url(#steel)" stroke="#5e6469" stroke-width=".9"/><g fill="#24272a" stroke="#f5f6f7" stroke-width=".6">{holes}</g>
<circle r="80" fill="none" stroke="#050606" stroke-width="19.500"/><circle r="80" fill="none" stroke="url(#leather)" stroke-width="18"/>
<path d="M-70,-42A82 82 0 0 1 70,-42" fill="none" stroke="#fff" stroke-opacity=".32" stroke-width="4.500" filter="url(#fine)"/><path d="M-62,51A80 80 0 0 0 62,51" fill="none" stroke="#fff" stroke-opacity=".10" stroke-width="3" filter="url(#fine)"/>
<g stroke="#c9ced3" stroke-opacity=".55" stroke-width=".7">{stitches}</g><rect x="-4" y="-89.300" width="8" height="18.600" rx="1" fill="#d22b22"/>
{btn}<circle r="19" fill="#0a0b0c"/><circle r="17.600" fill="url(#btn)"/><circle r="17" fill="none" stroke="#8a9097" stroke-opacity=".7" stroke-width=".9"/><circle r="10" fill="none" stroke="#6b7177" stroke-opacity=".5" stroke-width=".8"/></g>'''
    return svg, None, [(195, 184), (338, 226)]


def browser():
    if os.environ.get("BROWSER"):
        return os.environ["BROWSER"]
    for g in ("C:/Program Files*/Microsoft/Edge*/**/msedge.exe", "C:/Program Files*/Google/Chrome/Application/chrome.exe", "C:/Program Files*/BraveSoftware/**/brave.exe"):
        if f := glob.glob(g, recursive=True):
            return f[0]
    sys.exit("no Chromium browser found: set BROWSER")


def render(name):
    svg, box, points = {"xbox": xbox, "switch": switch, "dualsense": dualsense, "wheel": wheel}[name]()
    k, x, y = 1.0, 0.0, 0.0
    if box:   # fitted into the place of the game's pad
        k = min(343 / (box[2] - box[0]), 233 / (box[3] - box[1]))
        x, y = 256.5 - k * (box[0] + box[2]) / 2, 128.5 - k * (box[1] + box[3]) / 2
    print(name, [(round(px * k + x, 1), round(py * k + y, 1)) for px, py in points])
    page = (f'<html><body style="margin:0;background:transparent"><svg xmlns="http://www.w3.org/2000/svg" width="{W * SCALE}" height="{H * SCALE}" '
            f'viewBox="0 0 {W} {H}" style="display:block"><g transform="translate({x:.3f},{y:.3f}) scale({k:.5f})">{svg}</g></svg></body></html>')
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
        html, png = Path(t) / "a.html", Path(t) / "a.png"
        html.write_text(page, encoding="utf-8")
        subprocess.run([browser(), "--headless", "--disable-gpu", "--hide-scrollbars", f"--user-data-dir={t}/profile", "--force-device-scale-factor=1",
                        "--default-background-color=00000000", f"--window-size={W * SCALE},{H * SCALE}", f"--screenshot={png}", html.as_uri()],
                       check=True, capture_output=True, timeout=60)
        # (premultiplied while it shrinks, so the edges take no colour from the transparent part)
        im = Image.open(png).convert("RGBA").convert("RGBa").resize((W * 2, H * 2), Image.BOX).convert("RGBA")
    OUT.mkdir(exist_ok=True)
    im.save(OUT / f"{name}.png", optimize=True)


for n in sys.argv[1:] or ("xbox", "switch", "dualsense", "wheel"):
    render(n)
