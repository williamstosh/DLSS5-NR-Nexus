"""Score native held-out game prompts from a prepared annotated PQ reference sequence."""
import argparse,csv,json,hashlib
from pathlib import Path
import numpy as np
from PIL import Image
ROOT=Path(__file__).resolve().parents[1]
from fg_quality_manifest import validate_manifest,select_uniform_groups
from fg_quality_hud import dilation

def digest(path):
 with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def score(source,case,factor):
 m=json.loads((source/'source.json').read_text())
 if m['layout']!='pq' or digest(source/'frames.raw')!=m['converted_sha256']:
  raise ValueError('Source layout or packed PQ reference identity changed')
 w,h,n=m['width'],m['height'],m['num_frames'];fmt='<u4'
 if w<=0 or h<=0 or n<=factor or len(m['roi'])!=n:
  raise ValueError('Reference dimensions, count or ROI count invalid')
 for r in m['roi']:
  x,y,rw,rh=r[:4]
  if not (x>=0 and y>=0 and rw>0 and rh>0 and x+rw<=w and y+rh<=h):
   raise ValueError('HUD ROI outside reference dimensions')
 def load(p):
  size=p.stat().st_size
  if size%(w*h*4): raise ValueError('Partial reference/prediction image')
  return np.memmap(p,mode='r',dtype=fmt,shape=(size//(w*h*4),h,w))
 def rgb(im):return np.stack([(im>>s)&1023 for s in (0,10,20)],axis=-1).astype(np.float32)/1023
 ref=load(source/'frames.raw');pred=load(case/'predictions.raw')
 if len(ref)!=n: raise ValueError('Source frame count mismatch')
 with (case/'predictions.csv').open(encoding='utf-8-sig',newline='') as f:
  groups=validate_manifest(list(csv.DictReader(f)),n,factor,len(pred))
 groups,excluded=select_uniform_groups(groups,n,source/'timestamps.csv',.20)
 if excluded: raise ValueError('Select a contiguous, uniform reference interval first')
 central=(source/'ink-mask.npy').exists()
 if central:
  stable=np.load(source/'ink-mask.npy',allow_pickle=False)
  if (stable.dtype!=bool or stable.shape!=(m['roi'][0][3],m['roi'][0][2]) or
      any(r[:4]!=m['roi'][0][:4] for r in m['roi']) or
      digest(source/'ink-mask.npy')!=m['ink_sha256'] or not stable.any()):
   raise ValueError('Stable screen-space ink annotation changed or is not fixed')
 def rect(mask,r,offset=0):
  x,y,w0,h0=r;mask[max(0,y-offset):min(h,y+h0+offset),max(0,x-offset):min(w,x+w0+offset)]=True
 rows=[];sheet=Image.new('RGB',(4*320,160*len(groups)))
 for group_i,((left,right),items) in enumerate(groups):
  for k,(target,i,row) in enumerate(items):
   a,b=rgb(ref[target]),rgb(pred[i]);e=np.abs(a-b)
   x,y,rw,rh=m['roi'][target][:4]
   if central:
    ink_mask=np.zeros((h,w),bool);ink_mask[y:y+rh,x:x+rw]=stable
    area=np.zeros_like(ink_mask);rect(area,(x,y,rw,rh))
    halo=dilation(ink_mask,16)&~dilation(ink_mask,2)
   else:
    ink_mask=np.zeros((h,w),bool);rect(ink_mask,(x,y,rw,rh))
    area=ink_mask.copy()
    halo=np.zeros_like(ink_mask)
    rect(halo,m['roi'][left][:4],20);rect(halo,m['roi'][right][:4],20);rect(halo,(x,y,rw,rh),20)
    halo&=~ink_mask
   world=np.ones((h,w),bool)
   for j in (left,target,right):
    box=np.zeros((h,w),bool);rect(box,m['roi'][j][:4],100);world&=~box
   expanded=dilation(ink_mask,36)&~dilation(ink_mask,1)
   amin,bmin=a.min(axis=-1),b.min(axis=-1)
   achroma=a.max(axis=-1)-amin;bchroma=b.max(axis=-1)-bmin
   ref_white=(amin>.46)&(achroma<.045);pred_white=(bmin>.46)&(bchroma<.045)
   false_white=expanded&pred_white&~ref_white
   excess=float(np.maximum(bmin[false_white]-amin[false_white],0).sum(dtype=np.float64))/max(1,int(ink_mask.sum()))
   mse=float(np.mean(e**2,dtype=np.float64))
   d=dict(left=left,right=right,target=target,phase=float(row['phase']),false_white_px=int(false_white.sum()),excess_white=excess,
          ink_mae=float(e[ink_mask].mean(dtype=np.float64)),roi_mae=float(e[area].mean(dtype=np.float64)),
          halo_mae=float(e[halo].mean(dtype=np.float64)),world_mae=float(e[world].mean(dtype=np.float64)),
          psnr=float(-10*np.log10(mse)) if mse else None,mse=mse,producer_ms=float(row['producer_ms']),full_ms=float(row['full_ms']))
   rows.append(d)
   if k==0:
    # Preserve bounded exact-score crop visualization, no raw predictions needed for review.
    def tonemap(code):
     a=np.power(np.clip(code,0,1),32/2523)
     light=125*np.power(np.maximum(a-3424/4096,0)/(2413/128-(2392/128)*a),16384/2610)
     matrix=np.array([[1.660491,-.587641,-.072850],[-.124550,1.132900,-.008349],[-.018151,-.100579,1.118730]],np.float32)
     x=np.clip((light@matrix.T)/2.5,0,1)
     return np.rint(np.where(x<=.0031308,12.92*x,1.055*x**(1/2.4)-.055)*255).astype('u1')
    bx=max(0,x-30);by=max(0,y-30);br=min(w,x+rw+30);bb=min(h,y+rh+30)
    for j,z in enumerate((rgb(ref[left,by:bb,bx:br]),a[by:bb,bx:br],b[by:bb,bx:br],rgb(ref[right,by:bb,bx:br]))):
     im=Image.fromarray(tonemap(z));im.thumbnail((320,160));sheet.paste(im,(320*j,160*group_i))
 sheet.save(case/'prompt-crops.jpg',quality=94)
 keys=['ink_mae','roi_mae','halo_mae','world_mae','false_white_px','excess_white']
 summary={k:float(np.mean([r[k] for r in rows])) for k in keys}
 pooled_mse=float(np.mean([r['mse'] for r in rows]))
 summary['psnr']=float(-10*np.log10(pooled_mse)) if pooled_mse else None
 summary['gpu_steady_ms']=float(np.median([float(group[0][2]['producer_ms']) for _,group in groups[1:]])) if len(groups)>1 else None
 summary['groups']=len(groups)
 result=dict(source_sha256=m['converted_sha256'],prediction_sha256=digest(case/'predictions.raw'),
       predictions_manifest_sha256=digest(case/'predictions.csv'),factor=factor,summary=summary,rows=rows)
 (case/'native-prompt-score.json').write_text(json.dumps(result,indent=2,allow_nan=False))
 print(json.dumps(summary))
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source',type=Path,required=True)
    parser.add_argument('--case',type=Path,required=True)
    parser.add_argument('--factor',type=int,choices=range(2,7),required=True)
    args=parser.parse_args()
    source,case=(p.resolve(strict=True) for p in (args.source,args.case))
    if any(not p.is_relative_to(ROOT/'tmp') for p in (source,case)):
        parser.error('Use project tmp')
    score(source,case,args.factor)


if __name__=='__main__':
    main()
