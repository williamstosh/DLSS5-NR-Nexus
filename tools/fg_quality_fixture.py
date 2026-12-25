"""Deterministic analytic RGB frame sequences for algorithm-neutral FG regressions."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

import numpy as np

SCENES = ("bandlimited", "occlusion", "hud", "illumination")


def render(width, height, time, scene):
    x,y=np.meshgrid(np.arange(width,dtype=np.float64),np.arange(height,dtype=np.float64))
    shift=time*(3 if scene=="bandlimited" else 12)
    u=x-shift
    # Same continuous moving pattern as tests/frayxel_gpu.cpp, sampled at
    # native pixel centers and independent exact time coordinates.
    wave=.46+.19*np.sin(u*.16+y*.07)+.20*np.cos(u*.065-y*.18)+.12*np.sin(u*.39-y*.26)
    color=np.stack((wave,.2+.69*wave,.74-.5*wave),axis=-1)
    if scene in ("occlusion","hud"):
        # Opaque square occluder against independently moving background;
        # disocclusion reveals freshly sampled exact background, not a blend.
        cx=(width*.30+time*8)%(width*.60)+width*.10
        cy=height*.48
        coverage=np.clip(np.minimum(width*.13-np.abs(x-cx),height*.19-np.abs(y-cy))+.5,0,1)[...,None]
        stripe=.5+.25*np.sin((x-cx)*.4+(y-cy)*.3)
        front=np.stack((.1+.4*stripe,.25+.5*stripe,.8-.5*stripe),axis=-1)
        color=color*(1-coverage)+front*coverage
    if scene=="hud":
        # Screen-fixed thin high-contrast shapes and a translucent bar.
        hud=(x<width*.28)&(y<height*.12)
        line=((x.astype(int)//4+y.astype(int)//4)%2)==0
        overlay=np.where(line[...,None],np.array([.95,.95,.95]),np.array([.22,.22,.22]))
        color=np.where(hud[...,None],.35*color+.65*overlay,color)
        cross=((np.abs(x-width/2)<1)&(np.abs(y-height/2)<12))|((np.abs(y-height/2)<1)&(np.abs(x-width/2)<12))
        color=np.where(cross[...,None],.98,color)
    if scene=="illumination":
        # Known gradual exposure variation, same moving texture. It is an
        # analytic code-space stress case, not a physical HDR exposure model.
        gain=.70+.26*np.sin(time*.31)
        color=color*gain+.035
    return np.clip(color,0,1)


def encoded(color, layout):
    if layout=="RGBA8":
        out=np.empty((*color.shape[:2],4),dtype=np.uint8)
        out[...,:3]=np.floor(color*255+.5).astype(np.uint8)
        out[...,3]=255
    else:
        q=np.floor(color*1023+.5).astype("<u4")
        out=(q[...,0] | q[...,1]<<10 | q[...,2]<<20 | np.uint32(0xc0000000)).astype("<u4")
    return out


def generate(out,width,height,frames,layout,scene):
    out.mkdir(parents=True,exist_ok=False)
    frame_path=out/"frames.raw"
    h=hashlib.sha256()
    with frame_path.open("wb") as f:
        for i in range(frames):
            data=encoded(render(width,height,i,scene),layout).tobytes()
            f.write(data);h.update(data)
    # Equal synthetic clock ticks; do not confuse these with real present QPC.
    with (out/"timestamps.csv").open("w",encoding="utf8",newline="") as f:
        w=csv.writer(f);w.writerow(("index","qpc"))
        w.writerows((i,i*1000) for i in range(frames))
    receipt={"schema":"nexus-fg-analytic-sequence/1","synthetic":True,
             "scene":scene,"width":width,"height":height,"frames":frames,
             "layout":layout,"encoding":"srgb" if layout=="RGBA8" else "pq",
             "ticks_per_frame":1000,"frame_sha256":h.hexdigest(),
             "source_generator_sha256":hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
             "note":"Analytic exact-time code values, not captured native game or physical HDR exposure."}
    (out/"source.json").write_text(json.dumps(receipt,indent=2),encoding="utf8")
    return receipt


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--scene",choices=SCENES,required=True)
    p.add_argument("--width",type=int,default=512)
    p.add_argument("--height",type=int,default=256)
    p.add_argument("--frames",type=int,default=13)
    p.add_argument("--layout",choices=("RGBA8","RGB10A2"),default="RGBA8")
    a=p.parse_args()
    root=Path(__file__).resolve().parents[1]
    out=a.out.resolve()
    if not out.is_relative_to(root/"tmp"):
        p.error("output must be under project tmp")
    if min(a.width,a.height)<32 or a.frames<3:
        p.error("require at least 32x32, 3 frames")
    print(json.dumps(generate(out,a.width,a.height,a.frames,a.layout,a.scene),indent=2))


if __name__=="__main__":
    main()
