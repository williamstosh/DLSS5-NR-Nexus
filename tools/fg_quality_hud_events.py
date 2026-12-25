"""Exact-time prompt regression: fixed and moving icons, event visibility, independent world motion."""
import argparse,csv,json,sys
from pathlib import Path
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
import fg_quality_hud as base
from fg_quality_fixture import encoded
from fg_quality_manifest import validate_manifest,select_uniform_groups

W,H,N=1024,512,19
def layer(t):
    x,y=base.coordinates(W,H)
    alpha=np.zeros_like(x); premult=np.zeros((*x.shape,3),np.float32)
    labels=[]
    def make(cx,cy,kind,opacity,ink):
        dx=x-cx; dy=y-cy
        dist=np.sqrt(dx*dx+dy*dy)
        # Ring and two short strokes resemble a generic interaction button; antialiased outline.
        ring=np.clip(1.45-abs(dist-13.0),0,1)
        outline=np.clip(3.0-abs(dist-13.0),0,1)
        glyph=np.clip(1.7-np.minimum(abs(dx+0.40*dy),abs(dx-0.40*dy)),0,1)*np.clip(6.5-abs(dy),0,1)
        cross=np.clip(1.7-abs(dy-1.5),0,1)*np.clip(3.5-abs(dx),0,1)
        a=(outline*.85)*opacity
        c=np.asarray((.015,.025,.04),np.float32)
        rgb=a[...,None]*c
        b=np.maximum(ring,np.maximum(glyph,cross))*opacity
        rgb=rgb*(1-b[...,None])+b[...,None]*np.asarray(ink,np.float32)
        a=a*(1-b)+b
        premult[:]=premult*(1-a[...,None])+rgb
        alpha[:]=alpha*(1-a)+a
        labels.append((kind,a.copy()))
    make(330,200,'fixed',.90,(.97,.96,.91))
    make(580+2.0*t,260-.7*t,'moving',.83,(.94,.94,.91))
    make(740-2.3*t,132+1.15*t,'moving',.68,(.9,.73,.33))
    if 4.5<=t<12.5:
        make(800,370,'event',.90,(.95,.97,.98))
    if t>=9.5:
        make(600+1.7*t,400,'event',.76,(.93,.93,.93))
    return premult,alpha,labels

def create(out,layout):
    out.mkdir(parents=True,exist_ok=False)
    with (out/'frames.raw').open('wb') as f:
        for idx in range(N):
            rgb,a,_=layer(idx)
            f.write(encoded(base.render(W,H,idx,rgb,a,layout=='RGB10A2'),layout).tobytes())
    with (out/'timestamps.csv').open('w',newline='') as f:
        c=csv.writer(f);c.writerow(['index','qpc']);c.writerows((i,1000*i) for i in range(N))
    m=dict(width=W,height=H,frames=N,layout=layout,frame_sha256=base.digest(out/'frames.raw'),fixture_sha256=base.digest(Path(__file__)))
    (out/'source.json').write_text(json.dumps(m,indent=2))

def score(source,case,factor):
    m=json.loads((source/'source.json').read_text())
    if (m['frame_sha256']!=base.digest(source/'frames.raw') or
            m['fixture_sha256']!=base.digest(Path(__file__))):
        raise ValueError('Source fixture identity changed')
    layout=m['layout']; w,h,n=m['width'],m['height'],m['frames']
    dtype,shape=(np.uint8,(h,w,4)) if layout=='RGBA8' else ('<u4',(h,w))
    def load(path):
        if path.stat().st_size%(w*h*4): raise ValueError('Partial source/prediction image')
        return np.memmap(path,dtype=dtype,mode='r',shape=(path.stat().st_size//(w*h*4),*shape))
    def rgb(im):
        if layout=='RGBA8':return im[...,:3].astype(np.float32)/255
        return np.stack([(im>>s)&1023 for s in (0,10,20)],axis=-1).astype(np.float32)/1023
    refs=load(source/'frames.raw');pred=load(case/'predictions.raw')
    if len(refs)!=n: raise ValueError('Source frame count mismatch')
    with (case/'predictions.csv').open(encoding='utf-8-sig',newline='') as f: rows=list(csv.DictReader(f))
    groups=validate_manifest(rows,n,factor,len(pred))
    groups,excluded=select_uniform_groups(groups,n,source/'timestamps.csv',0)
    if excluded: raise ValueError('Uniform analytic references cannot contain excluded groups')
    masks=[layer(t)[2] for t in range(n)]
    def mask(t,k):
        value=np.zeros((h,w),bool)
        for k2,a in masks[t]:
            if k==k2:value|=a>.08
        return value
    results=[]
    for (left,right),items in groups:
        for target,i,row in items:
            ref=rgb(refs[target]);p=rgb(pred[i]);err=np.abs(p-ref)
            mse=float(np.mean(err**2,dtype=np.float64))
            r=dict(left=left,right=right,target=target,mse=mse,psnr=float(-10*np.log10(mse)) if mse else None)
            all_hud=np.zeros((h,w),bool)
            for k in ('fixed','moving','event'):
                visible=mask(target,k); endpoints=mask(left,k)|mask(right,k)
                zone=base.dilation(visible|endpoints,3)
                ghost=base.dilation(endpoints|visible,8)&~base.dilation(visible,1)
                all_hud|=base.dilation(endpoints|visible,3+factor*16)
                def mean(q):return float(err[q].mean(dtype=np.float64)) if q.any() else None
                r.update({k+'_mae':mean(visible),k+'_region_mae':mean(zone),k+'_ghost_mae':mean(ghost)})
            r['world_mae']=float(err[~all_hud].mean(dtype=np.float64))
            results.append(r)
    summary={
        k:float(np.mean([r[k] for r in results if r[k] is not None])) if any(r[k] is not None for r in results) else None
        for k in results[0] if k not in ('left','right','target','psnr')
    }
    summary['psnr']=float(-10*np.log10(summary['mse'])) if summary['mse'] else None
    summary['steady_gpu_ms']=float(np.median([float(items[0][2]['producer_ms']) for _,items in groups[1:]]))
    result={'source_sha256':m['frame_sha256'],'prediction_sha256':base.digest(case/'predictions.raw'),'predictions_manifest_sha256':base.digest(case/'predictions.csv'),'factor':factor,'summary':summary,'rows':results}
    (case/'prompt-score.json').write_text(json.dumps(result,indent=2,allow_nan=False))
    print(json.dumps(summary))
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest='command',required=True)
    new=sub.add_parser('create')
    new.add_argument('--out',type=Path,required=True)
    new.add_argument('--layout',choices=('RGBA8','RGB10A2'),default='RGBA8')
    measure=sub.add_parser('score')
    measure.add_argument('--source',type=Path,required=True)
    measure.add_argument('--case',type=Path,required=True)
    measure.add_argument('--factor',type=int,choices=range(2,7),required=True)
    args=parser.parse_args()
    for name in ('out','source','case'):
        if hasattr(args,name):
            path=getattr(args,name).resolve()
            if not path.is_relative_to(ROOT/'tmp'):
                parser.error('Use project tmp')
            setattr(args,name,path)
    if args.command=='create':
        create(args.out,args.layout)
    else:
        score(args.source,args.case,args.factor)


if __name__=='__main__':
    main()
