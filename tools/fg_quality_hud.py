"""Screen-fixed HUD regression over an exact-time panning background."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path

import numpy as np
from fg_quality_manifest import validate_manifest, select_uniform_groups
from fg_quality_fixture import encoded

ROOT = Path(__file__).resolve().parents[1]


def coordinates(w, h):
    return np.meshgrid(np.arange(w, dtype=np.float32), np.arange(h, dtype=np.float32))


def hud(w, h):
    x, y = coordinates(w, h)
    x *= 512 / w
    y *= 256 / h
    # Rectangular strokes with fractional coverage, fixed prompt glyphs,
    # dark outline, dim ink, colored health meter, and translucent bars.
    alpha = np.zeros_like(x)
    color = np.zeros((*x.shape, 3), np.float32)

    def rect(cx, cy, rx, ry, ink, opacity=1):
        coverage = np.clip(np.minimum(rx - abs(x-cx), ry - abs(y-cy)) + .5, 0, 1) * opacity
        color[:] = color * (1-coverage[..., None]) + np.asarray(ink) * coverage[..., None]
        alpha[:] = alpha * (1-coverage) + coverage

    # Outline and low-opacity crosshair, off the exact image center.
    for rx, ry in ((10.5, 1.1), (1.1, 10.5)):
        rect(264.5, 129.5, rx+1, ry+1, (.03,.04,.07), .9)
        rect(264.5, 129.5, rx, ry, (.84,.84,.84), .75)
    rect(78, 28, 56, 9, (.06,.09,.12), .55)
    rect(78, 28, 52, 5, (.14,.72,.37), .8)
    rect(101, 28, 11, 5, (.2,.24,.27), .7)
    # A prompt assembled from thin strokes: multiple tones, widths and
    # antialiasing. The shapes are designed to distinguish ink from motion.
    for i in range(12):
        cx = 329 + 8 * i
        iy = 218 + (i % 2)*.5
        rect(cx, iy, 3.5, 6.5, (.025,.035,.055), .9)
        ink = (.94,.92,.86) if i < 4 else (.38,.47,.58) if i < 8 else (.78,.32,.12)
        rect(cx-2, iy, .85, 5.5, ink, .9 if i%3 else .58)
        rect(cx, iy-4, 2, .85, ink, .9 if i%3 else .58)
        rect(cx, iy+4, 2, .85, ink, .82)
        if i%2 == 0:
            rect(cx+2, iy, .85, 5.5, ink, .8)
    return color, alpha


def render(w, h, time, premult, alpha, pq):
    x, y = coordinates(w, h)
    # Exact motion in a continuous scene, with moving high-contrast repeated
    # background edges: a screen-fixed classifier must not mistake those for UI.
    u = (x - 8 * time*w/512) * 512/w
    y *= 256/h
    wave = .42+.16*np.sin(u*.17+y*.08)+.17*np.cos(u*.065-y*.18)+.10*np.sin(u*.39-y*.26)
    grid = (np.clip(.7-abs((u+.14*y)%21-10.5),0,.7)/.7)[...,None]
    scene = np.stack((wave,.15+.65*wave,.70-.5*wave),axis=-1)
    scene = np.clip(scene*(1-grid*.38)+grid*np.array([.08,.3,.05]),0,1)
    if pq:
        # Same physical linear scene and alpha blend, PQ encoding applied
        # after composition. 203-nit diffuse white; localized highlights.
        background = scene*203
        light = background*(1-alpha[...,None]) + premult*203
        p = np.power(np.clip(light/10000,0,1),2610/16384)
        return np.power((3424/4096+(2413/128)*p)/(1+(2392/128)*p),2523/32)
    return scene*(1-alpha[...,None])+premult


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def create(out,w,h,n,layout,control):
    out.mkdir(parents=True,exist_ok=False)
    target = out/'frames.raw'
    premult,alpha = hud(w,h)
    if control:
        premult.fill(0)
        alpha.fill(0)
    with target.open('wb') as f:
        for index in range(n):
            f.write(encoded(render(w,h,index,premult,alpha,layout=='RGB10A2'),layout).tobytes())
    with (out/'timestamps.csv').open('w',newline='',encoding='utf8') as f:
        writer=csv.writer(f)
        writer.writerow(('index','qpc'))
        writer.writerows((i,i*1000) for i in range(n))
    receipt={'schema':'nexus-fg-hud-analytic/1','width':w,'height':h,'frames':n,'layout':layout,
             'control':control,'frame_sha256':digest(target),'fixture_sha256':digest(Path(__file__))}
    (out/'source.json').write_text(json.dumps(receipt,indent=2),encoding='utf8')


def dilation(mask, radius):
    # Separable rectangular dilation without another image library.
    for axis in (0,1):
        a=mask if axis==0 else mask.T
        padded=np.pad(a,((radius+1,radius),(0,0)))
        total=np.cumsum(padded,axis=0,dtype=np.int32)
        a=(total[2*radius+1:]-total[:-(2*radius+1)])>0
        mask=a if axis==0 else a.T
    return mask


def score(source,case,factor):
    m=json.loads((source/'source.json').read_text(encoding='utf8'))
    w,h,n,layout=[m[k] for k in ('width','height','frames','layout')]
    assert m['frame_sha256']==digest(source/'frames.raw')
    assert m['fixture_sha256']==digest(Path(__file__))
    # Same packed, ordered source contract as the existing FG quality tool.
    dtype,shape=(np.uint8,(h,w,4)) if layout=='RGBA8' else (np.dtype('<u4'),(h,w))
    def frames(path):
        stride=int(np.prod(shape))*np.dtype(dtype).itemsize
        count,remainder=divmod(path.stat().st_size,stride)
        if remainder: raise ValueError('partial frame')
        return np.memmap(path,dtype=dtype,mode='r',shape=(count,*shape))
    def rgb(frame):
        if layout=='RGBA8': return frame[...,:3].astype(np.float32)/255
        return np.stack([(frame>>s)&1023 for s in (0,10,20)],axis=-1).astype(np.float32)/1023
    refs=frames(source/'frames.raw')
    pred=frames(case/'predictions.raw')
    with (case/'predictions.csv').open(newline='',encoding='utf-8-sig') as f:
        rows=list(csv.DictReader(f))
    assert len(refs)==n
    groups=validate_manifest(rows,n,factor,len(pred))
    groups,excluded=select_uniform_groups(groups,n,source/'timestamps.csv',0)
    assert not excluded
    _,alpha=hud(w,h)
    visible=alpha>.08
    edge=dilation(visible,2)^visible
    # The donor's expected displaced HUD position. This excludes the true
    # HUD and covers potential ghosts at either warped endpoint.
    roi=dilation(visible,int(np.ceil(8*factor*w/512))+2)&~dilation(visible,2)
    background=~(roi|visible|edge)
    metrics=[]
    for (left,right),items in groups:
        for target,i,row in items:
            a,b=rgb(refs[target]),rgb(pred[i])
            error=np.abs(b-a)
            abs_edge=np.mean(np.abs(np.diff(b-a,axis=1)),axis=-1)
            # Edge residual records displaced/blurred ink, while raw MAE
            # records altered fixed ink and background separately.
            def mae(mask): return float(error[mask].mean(dtype=np.float64))
            r={'left':left,'right':right,'target':target,'mse':float(np.mean(error**2,dtype=np.float64)),
               'hud_mae':mae(visible),'adjacent_mae':mae(edge),'ghost_region_mae':mae(roi),
               'background_mae':mae(background),'ghost_edge_residual':float(abs_edge[roi[:,:-1]].mean(dtype=np.float64)),
               'producer_ms':float(row['producer_ms']),'full_ms':float(row['full_ms'])}
            metrics.append(r)
    aggregate={k:float(np.mean([r[k] for r in metrics])) for k in metrics[0] if k not in ('left','right','target')}
    aggregate['psnr_db']=-10*math.log10(aggregate['mse']) if aggregate['mse'] else None
    # Report median post-first *group* timing, not repeated phase rows.
    later=[items[0][2] for _,items in groups[1:]]
    for k in ('producer_ms','full_ms'):
        aggregate['post_first_'+k+'_median']=float(np.median([float(r[k]) for r in later])) if later else None
    result={'schema':'nexus-fg-hud-score/1','source_sha256':m['frame_sha256'],'prediction_sha256':digest(case/'predictions.raw'),
            'manifest_sha256':digest(case/'predictions.csv'),'factor':factor,'frames':len(metrics),'control':m['control'],
            'roi_counts':{k:int(np.count_nonzero(v)) for k,v in [('hud',visible),('adjacent',edge),('ghost',roi),('background',background)]},
            'summary':aggregate,'rows':metrics}
    (case/'hud-score.json').write_text(json.dumps(result,indent=2,allow_nan=False),encoding='utf8')
    return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    sub=p.add_subparsers(dest='command',required=True)
    new=sub.add_parser('create')
    new.add_argument('--out',type=Path,required=True)
    new.add_argument('--width',type=int,default=1024)
    new.add_argument('--height',type=int,default=512)
    new.add_argument('--frames',type=int,default=19)
    new.add_argument('--layout',choices=('RGBA8','RGB10A2'),default='RGBA8')
    new.add_argument('--control',action='store_true')
    measure=sub.add_parser('score')
    measure.add_argument('--source',type=Path,required=True)
    measure.add_argument('--case',type=Path,required=True)
    measure.add_argument('--factor',type=int,required=True)
    args=p.parse_args()
    for name in ('out','source','case'):
        if hasattr(args,name):
            path=getattr(args,name).resolve()
            if not path.is_relative_to(ROOT/'tmp'):
                p.error('use project tmp')
            setattr(args,name,path)
    if args.command=='create':
        if min(args.width,args.height)<128 or args.frames<3: p.error('minimum 128x128 and 3 frames')
        create(args.out,args.width,args.height,args.frames,args.layout,args.control)
    else:
        print(json.dumps(score(args.source,args.case,args.factor)['summary'],indent=2))


if __name__=='__main__':
    main()
