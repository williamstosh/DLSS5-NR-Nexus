"""Prepare comparable native display ground truth from protected capture and physical scan receipts."""
import argparse,bisect,csv,hashlib,json
from pathlib import Path
import numpy as np

ROOT=Path(__file__).resolve().parents[1]

def local(path: Path) -> Path:
    path=path.resolve(strict=True)
    if not path.is_relative_to(ROOT/'tmp'):
        raise ValueError("Use owned project tmp for native frame evidence")
    return path

read=lambda p: json.loads(p.read_text(encoding='utf-8-sig'))

def filehash(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()

def memoryhash(array):
    return hashlib.sha256(memoryview(np.ascontiguousarray(array))).hexdigest()

def prepare(args):
    receipt=local(args.capture_receipt)
    game=receipt.parent
    guard=read(local(game/'guard-complete.json'))
    restore=read(local(game.parent/'verified.json'))
    plan=read(local(game.parent/'test-inputs.json'))
    if not (guard['verified'] and guard['owned_process_exited'] and guard['collectors_stopped']
            and restore['restored'] and restore['runner_result']==0):
        raise ValueError("Protected native capture is not verified terminal")
    settings=plan['settings']
    if any(settings.get(k)!=0 for k in ('NeuralUplift','NRIndependentFG','NRTemporalGuideEstimation')):
        raise ValueError("Reference capture is not isolated native color")
    rec=read(receipt)
    cap=read(local(game/'vfg-capture-receipt.json'))
    decode=local(args.decoded)
    obs=read(local(decode/'observations.json'))
    if (obs['pid']!=cap['pid'] or cap['pid']!=rec['owner']['pid'] or obs['etl_sha256']!=cap['etl_sha256']):
        raise ValueError("Native timing evidence identity mismatch")
    for name,value in obs['files'].items():
        if not name.startswith('game/') and filehash(local(decode/name))!=value:
            raise ValueError("Changed decoded timing evidence: "+name)
    events=[json.loads(l) for l in local(decode/'feature-events.ndjson').read_text(encoding='utf8').splitlines()]
    if not events or set(e['name'] for e in events)!={'Present'}:
        raise ValueError("Native-only fixture requires Present-only feature evidence")
    hz=rec['qpc_hz'];assert hz==cap['qpc_frequency']
    frames=read(local(decode/'frames.json'))
    f=sorted((z['screen'],z['native'],z['submit'],z['vidpn']) for z in frames if z.get('screen') and z['screen_basis']=='sync_dpc')
    assert len({i[3] for i in f})==1 and len(set(i[0] for i in f))==len(f), 'no unique physical frame chain'
    q=[i[0] for i in f]
    original_path=Path(rec['source_path']).resolve()
    data=local(Path(rec['csv']))
    if not original_path.is_relative_to(game) or not data.is_relative_to(game) or filehash(data)!=rec['csv_sha256']:
        raise ValueError("Native original identity")
    rows=[{k:int(v) for k,v in row.items()} for row in csv.DictReader(data.open(encoding='ascii'))]
    retained=None
    if args.retention:
        retention=read(local(args.retention))
        if (retention['full_original_path']!=str(original_path) or retention['full_original_sha256']!=rec['source_sha256']
            or retention['original_capture_receipt_sha256']!=filehash(receipt)):
            raise ValueError("Retention receipt does not identify this exact source")
        source=local(Path(retention['retained_path']))
        if filehash(source)!=retention['retained_sha256'] or source.stat().st_size!=retention['retained_bytes']:
            raise ValueError("Retained exact frames changed")
        retained={int(k['original_index']):(i,k['sha256']) for i,k in enumerate(retention['retained_frames'])}
        source_count=len(retained)
    else:
        source=local(original_path)
        if filehash(source)!=rec['source_sha256'] or source.stat().st_size!=rec['output_size']:
            raise ValueError("Full native source changed")
        source_count=rec['rows']
    chosen=[]
    for row in rows:
        z=row['last_present_qpc']; pos=bisect.bisect_left(q,z)
        ids=[i for i in (pos-1,pos) if 0<=i<len(q)]
        i=min(ids,key=lambda i:abs(q[i]-z))
        chosen.append(dict(source_index=row['index'],display_qpc=q[i],native_qpc=f[i][1],submit=f[i][2],physical_index=i,
          captured_qpc=z,skew_ms=(q[i]-z)*1000/hz,accumulated=row['accumulated'],decoded=True,
          match=abs(q[i]-z)*1000/hz<=args.max_skew_ms))
    # Native scan cadence is the timing reference. Keep the longest sequence with
    # no skipped actual game present, accumulated=1, and bounded 12% cadence
    # around nominal 120 Hz. A capture timestamp is only used to identify a
    # display, not as a proxy for physically sampled phase timing.
    segments=[]
    for expected_hz in args.nominal_hz:
        best=[];current=[]
        for c in chosen:
            if not c['match'] or c['accumulated']!=1:
                if len(current)>len(best):best=current
                current=[];continue
            if current:
                prev=current[-1];gap=(c['display_qpc']-prev['display_qpc'])*1000/hz
                if c['physical_index']!=prev['physical_index']+1 or c['source_index']!=prev['source_index']+1 or abs(gap-1000/expected_hz)>args.cadence_tolerance*1000/expected_hz:
                    if len(current)>len(best):best=current
                    current=[]
            current.append(c)
        if len(current)>len(best):best=current
        segments.append((expected_hz,best))
    rate,segment=max(segments,key=lambda item:len(item[1]))
    if len(segment)<args.min_frames:raise RuntimeError('No qualified contiguous reference sequence: '+repr([(r,len(z)) for r,z in segments]))
    # Keep at most 31 frames rather than duplicate the entire captured scene.
    segment=segment[:args.max_frames]
    w,h=rows[0]['roi_w'],rows[0]['roi_h']
    if any((z['roi_x'],z['roi_y'],z['roi_w'],z['roi_h'])!=(0,0,w,h) for z in rows):
        raise ValueError('Native input must be full, uniformly sized frames')
    fmt=rec['dxgi_format'];hdr=args.encoding=='pq'
    if ('sdr' in plan and hdr==plan['sdr']):raise ValueError('Source and requested encoding differ from the protected game profile')
    if fmt==10:
        src=np.memmap(source,mode='r',dtype='<f2',shape=(source_count,h,w,4))
    elif fmt==24:
        src=np.memmap(source,mode='r',dtype='<u4',shape=(source_count,h,w))
    elif fmt in (28,87):
        src=np.memmap(source,mode='r',dtype='u1',shape=(source_count,h,w,4))
    else:raise ValueError(fmt)
    # Rec.709/sRGB linear-primary to Rec.2020, normalized code-value reference.
    # Desktop Duplication scRGB is extended linear RGB/BT.709, 1.0=80 nits.
    M=np.array([[.6274038959,.3292830384,.0433130657],
                [.0690972894,.9195403951,.0113623156],
                [.0163914389,.0880133079,.8955952532]],np.float32)
    def pq(n):
        n=np.clip(n/125.0,0.,1.)
        a=np.power(n,np.float32(2610/16384))
        return np.power((np.float32(3424/4096)+np.float32(2413/128)*a)/(1+np.float32(2392/128)*a),np.float32(2523/32))
    def srgb(n):
        n=np.clip(n,0.,1.)
        return np.where(n<=.0031308,12.92*n,1.055*np.power(n,np.float32(1/2.4))-.055)
    if hdr and fmt not in (10,24):raise RuntimeError("HDR capture is not HDR-capable")
    if hdr and fmt==24 and rec['display_colorspace']!=12:raise RuntimeError("Unproven PQ transfer")
    if not hdr and fmt==10 and not rec.get('sdr_white_level',0):raise RuntimeError("SDR-on-HDR capture requires measured system SDR white level")
    if not hdr and fmt==24:raise RuntimeError("SDR source in PQ needs explicit color conversion")
    out=args.out.resolve()
    if not out.is_relative_to(ROOT/'tmp'):raise ValueError('Output must remain in project tmp')
    out.mkdir(parents=True,exist_ok=False)
    target=out/'frames.raw';pix=[]
    # Convert in strips to limit transient RAM, retain the exact source hash and
    # destination hash for every physical reference.
    with target.open('xb') as f:
        for c in segment:
            i=c['source_index']
            if retained is not None and i not in retained:raise ValueError('Required original frame was not retained')
            z=src[i if retained is None else retained[i][0]]
            c['original_frame_sha256']=memoryhash(z)
            if retained is not None and retained[i][1]!=c['original_frame_sha256']:
                raise ValueError('Retained source pixel identity mismatch')
            frame=np.empty((h,w),dtype='<u4') if hdr else np.empty((h,w,4),dtype='u1')
            min_rgb=float('inf');max_rgb=float('-inf');out_of_range=0;total=0
            if fmt==24:
                frame[:,:]=z
            elif fmt==10:
                for y in range(0,h,60):
                    sl=slice(y,min(y+60,h))
                    v=z[sl,:,:3].astype(np.float32)
                    if not np.isfinite(v).all():raise RuntimeError('invalid HDR data')
                    min_rgb=min(min_rgb,float(v.min()));max_rgb=max(max_rgb,float(v.max()))
                    if hdr:
                        color=v@M.T;out_of_range+=int(((color<0)|(color>125)).sum());total+=color.size
                        p=np.rint(pq(color)*1023).clip(0,1023).astype(np.uint32)
                        frame[sl]=p[:,:,0]|p[:,:,1]<<10|p[:,:,2]<<20|np.uint32(3<<30)
                    else:
                        color=v/np.float32(rec['sdr_white_level']/1000.)
                        out_of_range+=int(((color<0)|(color>1)).sum());total+=color.size
                        frame[sl,:,:3]=np.rint(srgb(color)*255).clip(0,255).astype(np.uint8)
                        frame[sl,:,3]=255
            else:
                frame[:]=z if fmt==28 else z[:,:,[2,1,0,3]]
            c['converted_frame_sha256']=memoryhash(frame)
            if total:c.update(original_scrgb_min=min_rgb,original_scrgb_max=max_rgb,clipped_channels=out_of_range,channels=total)
            frame.tofile(f)
            pix.append(c)
    assert len({c['original_frame_sha256'] for c in pix})==len(pix)==len({c['converted_frame_sha256'] for c in pix}),'duplicate references'
    with (out/'timestamps.csv').open('x',encoding='ascii',newline='') as f:
        wr=csv.writer(f);wr.writerow(['index','qpc']);wr.writerows((i,z['display_qpc']) for i,z in enumerate(pix))
    (out/'frames.raw.timestamps-ns.txt').write_text(''.join(str(((z['display_qpc']-pix[0]['display_qpc'])*1000000000//hz)+1)+'\n' for z in pix),encoding='ascii')
    m=dict(scene=args.scene,width=w,height=h,format='RGB10A2' if hdr else 'RGBA8',encoding='pq' if hdr else 'srgb',
           raw_path=str(target),frames=len(pix),source_sha256=filehash(target),raw_original_path=str(original_path),retained_original_path=str(source) if retained is not None else None,
           raw_original_sha256=rec['source_sha256'],qpc_hz=hz,native_rate=rate,present_only=True,
           original_capture_dxgi_format=fmt,desktop_colorspace=rec['display_colorspace'],desktop_bpc=rec['display_bpc'],
           sdr_white_level=rec.get('sdr_white_level'),source_selection={'all_candidates':[(v,len(z)) for v,z in segments],'frames':pix,
           'raw_first':pix[0]['source_index'],'raw_last':pix[-1]['source_index'],'all_captured':len(rows),
           'match':f'unique game SyncDPC nearest DXGI LastPresentTime within {args.max_skew_ms}ms; consecutive native indices; AccumulatedFrames=1; physical cadence within {args.cadence_tolerance:.0%}'},
           native_decode_sha256=filehash(decode/'observations.json'),capture_seal=restore['seal'],
           conversion=('native scRGB D3D11 FP16 linear RGB709 1=80nits to BT2020 ST2084, quantized to nearest 10bit; negative or >10,000nit components clipped' if fmt==10 and hdr else
                       'native scRGB D3D11 FP16 linear RGB709 normalized by measured Windows SDR white level, sRGB 8-bit; out-of-range channels counted' if fmt==10 else
                       'native PQ10 unchanged' if hdr else 'native 8-bit RGB unchanged except exact BGRA reorder'),
           note='Raw display frames are originals; no NR, independent guides or FG. Identical converted frames are used as both source/base and held-out reference.')
    (out/'source.json').write_text(json.dumps(m,indent=2),encoding='utf8')
    print(json.dumps({k:m[k] for k in ('scene','format','encoding','native_rate','frames','source_sha256','raw_path','conversion')},ensure_ascii=False))



def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--capture-receipt',type=Path,required=True)
    parser.add_argument('--decoded',type=Path,required=True)
    parser.add_argument('--retention',type=Path,help='Optional exact original-frame retention receipt')
    parser.add_argument('--scene',required=True)
    parser.add_argument('--encoding',choices=('pq','srgb'),required=True)
    parser.add_argument('--out',type=Path,required=True)
    parser.add_argument('--nominal-hz',type=int,nargs='+',default=[120,60])
    parser.add_argument('--min-frames',type=int,default=13)
    parser.add_argument('--max-frames',type=int,default=31)
    parser.add_argument('--max-skew-ms',type=float,default=3.5)
    parser.add_argument('--cadence-tolerance',type=float,default=.12)
    args=parser.parse_args()
    if (not 3<=args.min_frames<=args.max_frames or not all(30<=v<=360 for v in args.nominal_hz)
        or not 0<args.max_skew_ms<10 or not 0<args.cadence_tolerance<.5):
        parser.error('Invalid native sequence limits')
    prepare(args)

if __name__=='__main__':
    main()
