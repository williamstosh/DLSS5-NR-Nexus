"""Offline held-out frame-generation quality, using real indexed native frames."""
import argparse
import csv
import hashlib
import json
import math
import os
import time
from pathlib import Path

import numpy as np
from scipy.ndimage import gaussian_filter
try:
    import cv2
except ImportError:
    cv2 = None
import torch
import lpips


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def raw_frames(path, width, height, layout):
    if layout == "RGBA8":
        dtype, shape = np.dtype("u1"), (height, width, 4)
    elif layout == "RGB10A2":
        dtype, shape = np.dtype("<u4"), (height, width)
    else:
        raise ValueError(layout)
    size = int(np.prod(shape)) * dtype.itemsize
    count, remainder = divmod(path.stat().st_size, size)
    if not count or remainder:
        raise ValueError(f"Invalid tightly-packed frame count: {path}")
    return np.memmap(path, dtype=dtype, mode="r", shape=(count, *shape))


def rgb(frame, layout):
    if layout == "RGBA8":
        return frame[..., :3].astype(np.float32) / 255
    return np.stack([(frame >> bit) & 1023 for bit in (0, 10, 20)], axis=-1).astype(np.float32) / 1023


def gaussian_reference(x):
    return gaussian_filter(x, sigma=(1.5, 1.5, 0), truncate=10/3)


def gaussian_fast(x):
    if cv2 is None:
        return gaussian_reference(x)
    return cv2.GaussianBlur(x, (11, 11), 1.5, 1.5, borderType=cv2.BORDER_REFLECT)


def psnr_ssim(a, b, blur=gaussian_fast):
    mse = float(np.mean((a - b) ** 2, dtype=np.float64))
    psnr = -10 * math.log10(mse) if mse else math.inf
    # Wang et al.: 11x11 Gaussian, sigma 1.5, K1=.01 K2=.03, valid windows.
    u, v = blur(a), blur(b)
    s1, s2 = np.maximum(blur(a*a)-u*u, 0), np.maximum(blur(b*b)-v*v, 0)
    cov = blur(a*b) - u*v
    score = (2*u*v + .0001) * (2*cov + .0009) / ((u*u + v*v + .0001)*(s1+s2+.0009))
    if min(a.shape[:2]) < 11:
        raise ValueError("SSIM requires >= 11x11")
    return psnr, float(np.clip(score[5:-5, 5:-5], -1, 1).mean(dtype=np.float64)), mse


def display_rgb(code, encoding):
    if encoding == "srgb":
        return code
    # ST2084 PQ to absolute linear nits; BT.2020 -> BT.709. Fixed 203-nit
    # reference, hue-preserving Reinhard luminance compression, then sRGB.
    pq = np.power(code, 1/78.84375)
    nits = 10000 * np.power(np.maximum(pq-.8359375, 0)/(18.8515625-18.6875*pq), 1/.1593017578125)
    mat = np.array([[1.660491,-.587641,-.07285],[-.12455,1.1329,-.008349],[-.018151,-.100579,1.11873]], dtype=np.float32)
    linear = np.maximum(nits @ mat.T, 0) / 203
    luminance = linear @ np.array([.2126,.7152,.0722], dtype=np.float32)
    mapped = np.clip(linear / (1 + luminance[..., None]), 0, 1)
    return np.where(mapped <= .0031308, 12.92*mapped, 1.055*np.power(mapped,1/2.4)-.055)


def perceptual(net, a, b, encoding, longest):
    def convert(x):
        t = torch.from_numpy(display_rgb(x, encoding)).permute(2,0,1).unsqueeze(0)
        if max(t.shape[-2:]) > longest:
            scale = longest / max(t.shape[-2:])
            size = tuple(round(v*scale) for v in t.shape[-2:])
            t = torch.nn.functional.interpolate(t, size=size, mode="bilinear", align_corners=False, antialias=True)
        return t*2-1
    with torch.inference_mode():
        return float(net(convert(a), convert(b)).item())


def compute(args, net):
    refs = raw_frames(args.source, args.width, args.height, args.layout)
    preds = raw_frames(args.predictions, args.width, args.height, args.layout)
    rows = list(csv.DictReader(args.csv.open(encoding="utf-8-sig", newline="")))
    if len(rows) != len(preds):
        raise ValueError("prediction manifest/raw length mismatch")
    groups = {}
    for i, row in enumerate(rows):
        left,right,target = (int(row[k]) for k in ("left","right","target"))
        if not (0<=left<target<right<len(refs)):
            raise ValueError(row)
        groups.setdefault((left,right), []).append((target,i,row))
    out = []
    times = None
    excluded = []
    if args.timestamps:
        entries = list(csv.DictReader(args.timestamps.open(encoding="utf-8-sig", newline="")))
        times = {int(row["index"]):int(row["qpc"]) for row in entries}
        if len(times) != len(entries) or set(times) != set(range(len(refs))):
            raise ValueError("timestamp indices must exactly identify every source frame")
        deltas=np.diff([times[i] for i in range(len(refs))])
        if np.any(deltas <= 0):
            raise ValueError("timestamps not strictly increasing")
        median=float(np.median(deltas))
    for (left,right), items in sorted(groups.items()):
        items.sort()
        if [t for t,_,_ in items] != list(range(left+1,right)):
            raise ValueError(f"missing/duplicate holdout within {(left,right)}")
        if times is not None:
            intervals=np.diff([times[i] for i in range(left,right+1)])
            # Require actual adjacent native samples; reject dropped or uneven
            # intervals rather than assigning a manufactured middle time.
            expected=(times[right]-times[left])/(right-left)
            if (np.max(np.abs(intervals-median)) > args.interval_tolerance*median
                or max(abs((times[i]-times[left])-(i-left)*expected) for i in range(left+1,right)) > args.interval_tolerance*median):
                excluded.append({"left":left,"right":right,"intervals_qpc":[int(x) for x in intervals]})
                continue
        prev_a = prev_b = rgb(refs[left], args.layout)
        group = []
        for target,i,row in items:
            a,b = rgb(refs[target], args.layout),rgb(preds[i], args.layout)
            p,s,m = psnr_ssim(a,b)
            rec = {**row,"left":left,"right":right,"target":target,"phase_index":target-left,
                "psnr_db":p if math.isfinite(p) else None,"identical":not m,
                "ssim":s,"mse":m,"lpips":perceptual(net,a,b,args.encoding,args.lpips_size),
                "temporal_delta_mae":float(np.abs((b-prev_b)-(a-prev_a)).mean(dtype=np.float64))}
            group.append(rec)
            prev_a,prev_b=a,b
        end=rgb(refs[right],args.layout)
        # Include transition from final generated frame to exact real right endpoint.
        group[-1]["temporal_right_delta_mae"] = float(np.abs((end-prev_b)-(end-prev_a)).mean(dtype=np.float64))
        out.extend(group)
    if not out:
        raise ValueError("no valid comparable groups")
    return out, excluded


def summary(rows):
    keys=["mse","ssim","lpips","temporal_delta_mae"]
    def aggregate(seq):
        vals={k:float(np.mean([r[k] for r in seq])) for k in keys}
        vals["psnr_db_from_pooled_mse"]=-10*math.log10(vals["mse"]) if vals["mse"] else None
        end=[r["temporal_right_delta_mae"] for r in seq if "temporal_right_delta_mae" in r]
        if end:
            vals["temporal_delta_mae_all_edges"] = (sum(r["temporal_delta_mae"] for r in seq)+sum(end))/(len(seq)+len(end))
        for key in ("full_ms","producer_ms","local_vram_bytes"):
            data = [float(r[key]) for r in seq if r.get(key)]
            if data:
                vals[f"mean_reported_{key}_per_prediction_row"] = float(np.mean(data))
                vals[f"p95_reported_{key}_per_prediction_row"] = float(np.quantile(data,.95))
        return vals
    vals=aggregate(rows)
    groups={}
    for r in rows:
        groups.setdefault((r["left"],r["right"]),[]).append(r)
    if len(groups)>=2:
        rng=np.random.default_rng(20261225)
        chunks=list(groups.values())
        boot=[aggregate([r for i in rng.integers(len(chunks),size=len(chunks)) for r in chunks[i]]) for _ in range(1000)]
        vals["bootstrap_95_group_resample"]={k:[float(x) for x in np.quantile([b[k] for b in boot],[.025,.975])] for k in ("ssim","lpips","temporal_delta_mae") }
        if vals["psnr_db_from_pooled_mse"] is not None and all(b["psnr_db_from_pooled_mse"] is not None for b in boot):
            vals["bootstrap_95_group_resample"]["psnr_db_from_pooled_mse"]=[float(x) for x in np.quantile([b["psnr_db_from_pooled_mse"] for b in boot],[.025,.975])]
    vals["frames"]=len(rows)
    vals["groups"]=len(groups)
    return vals


def manifest_keys(rows):
    return [[int(r["left"]),int(r["right"]),int(r["target"]),str(r["phase"])] for r in rows]


def reuse_identical(prior, input_identity, current_rows, settings):
    """Only reuse pixel quality when complete raw inputs and ordered phases match."""
    if any(prior.get(k)!=v for k,v in settings.items()):
        raise ValueError("reused report metric settings differ")
    if any(prior.get("input_sha256",{}).get(k)!=input_identity.get(k)
           for k in ("source","predictions","timestamps")):
        raise ValueError("reused report image/timestamp identity differs")
    if prior.get("manifest_keys")!=manifest_keys(current_rows):
        raise ValueError("reused report complete ordered phase indices differ")
    pixel_keys=("phase_index","psnr_db","identical","ssim","mse","lpips",
                "temporal_delta_mae","temporal_right_delta_mae")
    lookup={tuple(k):r for k,r in zip(manifest_keys(current_rows),current_rows)}
    rows=[]
    for old in prior["rows"]:
        k=(int(old["left"]),int(old["right"]),int(old["target"]),str(old["phase"]))
        row={**lookup[k],"left":k[0],"right":k[1],"target":k[2]}
        row.update({name:old[name] for name in pixel_keys if name in old})
        rows.append(row)
    return rows, prior["excluded_nonuniform_groups"]


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source",type=Path,required=True)
    p.add_argument("--predictions",type=Path,required=True)
    p.add_argument("--csv",type=Path,required=True)
    p.add_argument("--width",type=int,required=True);p.add_argument("--height",type=int,required=True)
    p.add_argument("--layout",choices=["RGBA8","RGB10A2"],required=True)
    p.add_argument("--encoding",choices=["srgb","pq"],required=True)
    p.add_argument("--timestamps",type=Path,help="CSV index,qpc for exact native real frames")
    p.add_argument("--interval-tolerance",type=float,default=.15)
    p.add_argument("--lpips-size",type=int,default=512)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--reuse-report",type=Path,help="reuse only a report with identical complete input/output bytes and ordered phases")
    p.add_argument("--scene",required=True);p.add_argument("--variant",required=True)
    a=p.parse_args()
    started=time.perf_counter()
    torch.set_num_threads(min(torch.get_num_threads(),int(os.environ.get("NEXUS_FG_METRIC_THREADS","8"))))
    if cv2 is not None:
        cv2.setNumThreads(2)
    net=None if a.reuse_report else lpips.LPIPS(net="alex",version="0.1").eval()
    weights={
      "alexnet_imagenet":Path(torch.hub.get_dir())/"checkpoints/alexnet-owt-7be5be79.pth",
      "lpips_calibration":Path(lpips.__file__).parent/"weights/v0.1/alex.pth"}
    weight_hashes={k:sha256(v) for k,v in weights.items()}
    expected={"alexnet_imagenet":"7be5be791159472b1fbf3c69796f7cb30dca7ad8466c2df70058c37116cdee02",
              "lpips_calibration":"df73285e35b22355a2df87cdb6b70b343713b667eddbda73e1977e0c860835c0"}
    if weight_hashes != expected:
        raise ValueError("LPIPS weight identity differs from calibrated reference")
    identities={k:sha256(getattr(a,k)) for k in ["source","predictions","csv","timestamps"] if getattr(a,k)}
    settings={"width":a.width,"height":a.height,"layout":a.layout,"encoding":a.encoding,
       "lpips_max_dimension":a.lpips_size,"weights_sha256":weight_hashes,
       "ssim_backend":f"OpenCV {cv2.__version__}" if cv2 is not None else "SciPy Gaussian",
       "torch_version":torch.__version__,"lpips_model":"AlexNet/LPIPS v0.1 calibrated",
       "interval_tolerance":a.interval_tolerance,"timestamps_verified":bool(a.timestamps)}
    with a.csv.open(encoding="utf-8-sig",newline="") as f:
        manifest=list(csv.DictReader(f))
    if a.reuse_report:
        prior=json.loads(a.reuse_report.read_text(encoding="utf8"))
        rows,excluded=reuse_identical(prior,identities,manifest,settings)
        reuse={"report_sha256":sha256(a.reuse_report),"variant":prior["variant"],
               "reason":"exact raw source, prediction, timestamp SHA and ordered phases; independent current timings"}
    else:
        rows,excluded=compute(a,net)
        reuse=None
    result={"scene":a.scene,"variant":a.variant,**settings,
      "input_sha256":identities,"manifest_keys":manifest_keys(manifest),
      "pixel_metrics_reuse":reuse,"excluded_nonuniform_groups":excluded,
      "scoring_seconds":time.perf_counter()-started,"cpu_torch_threads":torch.get_num_threads(),
      "summary":summary(rows),"per_phase":{str(i):summary([r for r in rows if r["phase_index"]==i]) for i in sorted({r["phase_index"] for r in rows})},"rows":rows}
    a.out.write_text(json.dumps(result, indent=2, allow_nan=False),encoding="utf8")
    print(json.dumps(result["summary"],indent=2))
if __name__=="__main__":
    main()
