#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Draws PKPal's three icons: leaf (the default, a smiling leaf), flower (a smiling flower) and bouquet (the leaf in a bunch of flowers),
each by day and by night. Our own drawing. Writes SVG files into docs/assets/icons, the default as docs/assets/pkpal-icon.svg, the
launcher's pictures into launcher/app/assets/icons and the Android app's icon layers into its res folder. Needs ImageMagick with librsvg:  python3 tools/art/draw_icons.py"""
import math, os, subprocess

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..")
PINK=("#ffd6e6","#ff9fc6","#ffe9a8","#ffc65c"); LILAC=("#ece0ff","#c3a6ff","#fff0b8","#ffd06a"); BLUE=("#dcf1ff","#94cfff","#fff3c0","#ffd36b"); PEACH=("#ffe6cf","#ffb98a","#fff6cf","#ffdc7a"); CREAM=("#ffffff","#f3e9ff","#ffe59a","#ffc24f"); MINT=("#dcfbe9","#94e3bd","#fff3c0","#ffd36b")
defs, uid = [], [0]
def grad(a,b,kind='r'):
    uid[0]+=1;i=f'g{uid[0]}'
    defs.append(f'<radialGradient id="{i}" cx=".42" cy=".34" r=".78"><stop offset="0" stop-color="{a}"/><stop offset="1" stop-color="{b}"/></radialGradient>' if kind=='r' else f'<linearGradient id="{i}" x1="0" y1="0" x2="{1 if kind=="d" else 0}" y2="1"><stop offset="0" stop-color="{a}"/><stop offset="1" stop-color="{b}"/></linearGradient>')
    return f'url(#{i})'
def petals(cx,cy,r,rot,f,extra=0,n=5):
    o=''
    for i in range(n):
        a=math.radians(rot+i*360/n); o+=f'<circle cx="{cx+math.cos(a)*r*.56:.1f}" cy="{cy+math.sin(a)*r*.56:.1f}" r="{r*.45+extra:.1f}" fill="{f}"/>'
    return o+f'<circle cx="{cx}" cy="{cy}" r="{r*.5+extra:.1f}" fill="{f}"/>'
def flower(cx,cy,r,c,rot=-90,edge=7,face=False):
    o=f'<g filter="url(#sh)">{petals(cx,cy,r,rot,"#fff",edge)}</g>'
    for i in range(5):
        a=math.radians(rot+i*72); x,y=cx+math.cos(a)*r*.56,cy+math.sin(a)*r*.56
        o+=f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{r*.45:.1f}" fill="{grad(c[0],c[1])}"/>'
    o+=f'<circle cx="{cx}" cy="{cy}" r="{r*(.47 if face else .32):.1f}" fill="{grad(c[2],c[3])}"/>'
    if face: o+=smile(cx,cy,r*.47)
    else: o+=f'<circle cx="{cx-r*.09:.1f}" cy="{cy-r*.1:.1f}" r="{r*.07:.1f}" fill="#fff" opacity=".8"/>'
    return o
def smile(x,y,r,ink="#7a5a4a"):
    return (f'<ellipse cx="{x-r*.42:.1f}" cy="{y-r*.08:.1f}" rx="{r*.1:.1f}" ry="{r*.15:.1f}" fill="{ink}"/><ellipse cx="{x+r*.42:.1f}" cy="{y-r*.08:.1f}" rx="{r*.1:.1f}" ry="{r*.15:.1f}" fill="{ink}"/>'
      f'<path d="M{x-r*.2:.1f} {y+r*.14:.1f}Q{x} {y+r*.42:.1f} {x+r*.2:.1f} {y+r*.14:.1f}" fill="none" stroke="{ink}" stroke-width="{r*.1:.1f}" stroke-linecap="round"/><circle cx="{x-r*.66:.1f}" cy="{y+r*.2:.1f}" r="{r*.15:.1f}" fill="#ff9fb8" opacity=".75"/><circle cx="{x+r*.66:.1f}" cy="{y+r*.2:.1f}" r="{r*.15:.1f}" fill="#ff9fb8" opacity=".75"/>')
def leaf(x,y,l,ang,a="#d9f8c9",b="#8fdc9a",edge=8,vein="#ffffff",v0=.08):
    p=f"M0 0C{l*.12:.1f} {-l*.46:.1f} {l*.72:.1f} {-l*.5:.1f} {l} 0C{l*.72:.1f} {l*.5:.1f} {l*.12:.1f} {l*.46:.1f} 0 0Z"
    return f'<g transform="translate({x} {y}) rotate({ang})"><path d="{p}" fill="#fff" stroke="#fff" stroke-width="{edge*2}" stroke-linejoin="round" filter="url(#sh)"/><path d="{p}" fill="{grad(a,b,"d")}"/><path d="M{l*v0:.1f} 0Q{l*(v0+.8)/2:.1f} {-l*.03:.1f} {l*.84:.1f} 0" stroke="{vein}" stroke-width="{l*.05:.1f}" stroke-linecap="round" fill="none" opacity=".9"/></g>'
def bg(day):
    a=["#bfe3ff","#ffe3f1","#fff3dc"] if day else ["#4a4690","#7a66b8","#c08fc4"]
    uid[0]+=1; defs.append(f'<linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{a[0]}"/><stop offset=".58" stop-color="{a[1]}"/><stop offset="1" stop-color="{a[2]}"/></linearGradient>')
    o='<rect width="512" height="512" fill="url(#bg)"/>'
    if day: o+='<circle cx="400" cy="106" r="92" fill="#fff" opacity=".35"/><circle cx="400" cy="106" r="62" fill="#fff0b3"/>'+cloud(18,84,1.0)
    else: o+='<circle cx="400" cy="106" r="92" fill="#fff" opacity=".12"/><circle cx="400" cy="106" r="58" fill="#fff3cf"/>'+''.join(f'<circle cx="{x}" cy="{y}" r="{r}" fill="#fff" opacity=".85"/>' for x,y,r in ((70,70,5),(140,120,4),(210,52,5),(296,40,4),(56,180,4),(470,220,5)))
    return o
def cloud(x,y,k): return f'<g fill="#fff" opacity=".92" transform="translate({x} {y}) scale({k})"><circle cx="40" cy="42" r="30"/><circle cx="82" cy="28" r="40"/><circle cx="122" cy="44" r="28"/><rect x="12" y="40" width="138" height="32" rx="16"/></g>'
def hill(day):
    a=(("#d6f5c4","#a9e3a0"),("#c4efc0","#8fd79c")) if day else (("#8fc9b4","#5fa598"),("#79b9a8","#4d9189"))
    return f'<path d="M-10 420C90 350 210 372 300 398S450 372 522 392V522H-10Z" fill="{grad(*a[0],"l")}"/><path d="M-10 462C110 418 230 440 330 456S470 436 522 446V522H-10Z" fill="{grad(*a[1],"l")}"/>'
def anywhere(x,y,r): return x,y,r
def in_circle(x,y,r):
    """For Android: a small flower gets smaller and moves toward the middle until a round icon shows all of it."""
    r*=.8; d=math.hypot(x-256,y-256); k=min(1,(247-r*1.01-7)/d)
    return round(256+(x-256)*k,1),round(256+(y-256)*k,1),r
def bouquet(place=anywhere):
    o=leaf(128,404,350,-52)
    for x,y,r,c,t in ((112,392,74,PINK,-80),(214,436,58,CREAM,-60),(306,424,72,LILAC,-95),(400,386,78,PEACH,-75),(60,470,50,BLUE,-90),(458,458,54,PINK,-60),(364,474,44,BLUE,-70),(150,480,42,LILAC,-90)): o+=flower(*place(x,y,r),c,t)
    return o
def smiling_flower(place=anywhere):
    return f'<path d="M256 300V486" stroke="#fff" stroke-width="40" stroke-linecap="round"/><path d="M256 300V486" stroke="#8fdc9a" stroke-width="24" stroke-linecap="round"/>'+leaf(258,462,150,-28)+leaf(254,462,150,-152)+flower(256,226,178,PINK,edge=11,face=True)+flower(*place(74,446,48),LILAC)+flower(*place(440,448,52),CREAM)
def smiling_leaf(place=anywhere):
    o=leaf(116,432,420,-50,edge=11,v0=.62)
    o+=f'<g transform="rotate(0 250 276)">{smile(236,282,104,"#4f7a5c")}</g>'
    for x,y,r,c,t in ((110,424,70,PINK,-80),(398,404,78,LILAC,-75),(318,456,52,CREAM,-60),(214,470,44,PEACH,-90)): o+=flower(*place(x,y,r),c,t)
    return o

ICONS = {"leaf": smiling_leaf, "flower": smiling_flower, "bouquet": bouquet}
DEFAULT = "leaf"
SHADOW = ('<filter id="sh" x="-20%" y="-20%" width="140%" height="150%"><feDropShadow dx="0" dy="6" stdDeviation="7" '
          'flood-color="#7a5a9a" flood-opacity=".28"/></filter>')


def svg(draw, day, corner=118):
    """The whole icon; corner 0 gives a full square, for systems that cut the shape themselves."""
    defs.clear()
    uid[0] = 0
    body = bg(day) + hill(day) + draw()
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512"><title>PKPal</title><defs>{"".join(defs)}{SHADOW}'
            f'<clipPath id="c"><rect width="512" height="512" rx="{corner}"/></clipPath></defs><g clip-path="url(#c)">{body}</g></svg>\n')


# --- Android: an adaptive icon is 108 units wide, a launcher shows the middle 72 in a shape of its own and only the middle 66 are safe.
# The 512 of the drawing are those 72, so a layer is the drawing with 128 more on every side.
ANDROID = os.path.join(ROOT, "game-build/android/app/src/main/res")


def layer(body):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="-128 -128 768 768" width="432" height="432"><defs>{"".join(defs)}{SHADOW}</defs>{body}</svg>\n')


def android_background():
    """Sky, sun, cloud and hill to the edges, one for all icons; the sun and the cloud sit nearer the middle than on the square icon."""
    defs.clear()
    uid[0] = 0
    bg(True)   # its sky gradient
    return layer('<rect x="-128" y="-128" width="768" height="768" fill="url(#bg)"/><circle cx="372" cy="112" r="86" fill="#fff" opacity=".35"/>'
                 '<circle cx="372" cy="112" r="58" fill="#fff0b3"/>' + cloud(48, 116, .9) +
                 f'<g transform="translate(-141 0) scale(1.55 1)">{hill(True)}</g><rect x="-128" y="520" width="768" height="120" fill="#8fd79c"/>')


def android_foreground(draw):
    defs.clear()
    uid[0] = 0
    return layer(draw(in_circle))


def mono(name):
    """The icon in one colour for themed icons, as path data in the 512 drawing: (clip or None, path) pairs, holes by the even-odd rule."""
    n = lambda *v: " ".join(f"{x:.1f}" for x in v)
    def disc(x, y, rx, ry=None):
        ry = ry or rx
        return f"M{n(x-rx, y)}A{n(rx, ry)} 0 1 1 {n(x+rx, y)}A{n(rx, ry)} 0 1 1 {n(x-rx, y)}Z"
    def face(x, y, r):
        eyes = "".join(disc(x+s*r*.42, y-r*.08, r*.13, r*.19) for s in (-1, 1))
        return eyes + f"M{n(x-r*.3, y+r*.18)}Q{n(x, y+r*.38, x+r*.3, y+r*.18)}Q{n(x, y+r*.78, x-r*.3, y+r*.18)}Z"
    def blossom(x, y, r, rot=-90, grow=0, back=False):   # the outline of petals(): five arcs that meet at .76 r
        dist, size = r*.56, r*.45+grow
        meet = dist*math.cos(math.pi/5)+math.sqrt(size**2-(dist*math.sin(math.pi/5))**2)
        at = [(x+meet*math.cos(a), y+meet*math.sin(a)) for a in (math.radians(rot-36+72*i) for i in range(6))]
        if back: at.reverse()
        return f"M{n(*at[0])}" + "".join(f"A{n(size, size)} 0 0 {0 if back else 1} {n(*p)}" for p in at[1:]) + "Z"
    def blade(x, y, l, ang, v0, v1):   # leaf() with its vein cut out
        ca, sa = math.cos(math.radians(ang)), math.sin(math.radians(ang))
        t = lambda *v: n(*(c for i in range(0, len(v), 2) for c in (x+l*(v[i]*ca-v[i+1]*sa), y+l*(v[i]*sa+v[i+1]*ca))))
        w = .028
        return (f"M{t(0,0)}C{t(.12,-.46,.72,-.5,1,0)}C{t(.72,.5,.12,.46,0,0)}Z"
                f"M{t(v0,-w)}L{t(v1,-w)}A{n(l*w,l*w)} 0 0 1 {t(v1,w)}L{t(v0,w)}A{n(l*w,l*w)} 0 0 1 {t(v0,-w)}Z")
    if name == "leaf": return [(None, blade(116, 432, 420, -50, .66, .84) + face(236, 282, 112))]
    if name == "flower": return [(None, blossom(256, 256, 210) + disc(256, 256, 116)), (None, disc(256, 256, 98) + face(256, 256, 98))]
    x, y, r = 338, 366, 112
    around = "M-128 -128H640V640H-128Z" + blossom(x, y, r, grow=20, back=True)   # everything but the flower and a gap around it
    return [(around, blade(116, 432, 420, -50, .16, .84)), (None, blossom(x, y, r) + disc(x, y, r*.34))]


def android():
    def put(path, text):
        with open(os.path.join(ANDROID, path), "w") as out: out.write(text)
    def webp(name, text):
        subprocess.run(["magick", "-background", "none", "svg:-", "-strip", "-quality", "90", "-define", "webp:method=6",
                        os.path.join(ANDROID, "drawable-nodpi", name + ".webp")], input=text.encode(), check=True)
    note = '<?xml version="1.0" encoding="utf-8"?>\n<!-- Made by tools/art/draw_icons.py: '
    ns = 'xmlns:android="http://schemas.android.com/apk/res/android"'
    webp("ui_ic_launcher_bg", android_background())
    k = 72/512*.84
    for name, draw in ICONS.items():
        webp(f"ui_ic_launcher_fg_{name}", android_foreground(draw))
        shapes = "".join(
            f'        <group>\n' + (f'            <clip-path android:pathData="{clip}" />\n' if clip else "") +
            f'            <path android:pathData="{path}" android:fillColor="#FFFFFFFF" android:fillType="evenOdd" />\n        </group>\n' for clip, path in mono(name))
        put(f"drawable/ui_ic_launcher_mono_{name}.xml", note + f'the {name} icon in one colour, for themed icons. -->\n'
            f'<vector {ns} android:width="108dp" android:height="108dp" android:viewportWidth="108" android:viewportHeight="108">\n'
            f'    <group android:translateX="{54-256*k:.3f}" android:translateY="{54-256*k:.3f}" android:scaleX="{k:.5f}" android:scaleY="{k:.5f}">\n{shapes}    </group>\n</vector>\n')
        put("mipmap-anydpi/ui_ic_launcher" + ("" if name == DEFAULT else f"_{name}") + ".xml", note + f'the {name} app icon. -->\n<adaptive-icon {ns}>\n'
            f'    <background android:drawable="@drawable/ui_ic_launcher_bg" />\n    <foreground android:drawable="@drawable/ui_ic_launcher_fg_{name}" />\n'
            f'    <monochrome android:drawable="@drawable/ui_ic_launcher_mono_{name}" />\n</adaptive-icon>\n')


def main():
    vector, raster = os.path.join(ROOT, "docs/assets/icons"), os.path.join(ROOT, "launcher/app/assets/icons")
    for folder in (vector, raster):
        os.makedirs(folder, exist_ok=True)
    for name, draw in ICONS.items():
        for day in (True, False):
            with open(os.path.join(vector, f"{name}-{'day' if day else 'night'}.svg"), "w") as out:
                out.write(svg(draw, day))
        subprocess.run(["magick", "-background", "none", "-density", "144", os.path.join(vector, f"{name}-day.svg"), "-resize", "256x256", "-depth", "8", "-strip",
                        "-define", "png:exclude-chunks=date,time", os.path.join(raster, f"{name}-256.png")], check=True)
    # the icon of PKPal.exe
    subprocess.run(["magick", "-background", "none", "-density", "144", os.path.join(vector, f"{DEFAULT}-day.svg"), "-strip",
                    "-define", "icon:auto-resize=256,128,64,48,32,16", os.path.join(raster, f"{DEFAULT}.ico")], check=True)
    with open(os.path.join(ROOT, "docs/assets/pkpal-icon.svg"), "w") as out:
        out.write(svg(ICONS[DEFAULT], True))
    android()


if __name__ == "__main__":
    main()
