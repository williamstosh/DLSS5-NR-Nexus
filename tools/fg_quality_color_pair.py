"""Encode the same analytic linear scene to SDR/PQ and score in common space."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

import numpy as np

import fg_quality_fixture as fixture
from fg_quality_manifest import validate_manifest, select_uniform_groups

WHITE_NITS = 203.0
TO_709 = np.array([[1.660491, -.587641, -.07285],
                   [-.12455, 1.1329, -.008349],
                   [-.018151, -.100579, 1.11873]])
TO_2020 = np.linalg.inv(TO_709)


def srgb(linear):
    linear = np.clip(linear, 0, 1)
    return np.where(linear <= .0031308, 12.92*linear,
                    1.055*np.power(linear, 1/2.4)-.055)


def encode(linear, encoding):
    if encoding == "srgb":
        return srgb(linear)
    p = np.power(np.maximum(linear @ TO_2020.T, 0)*WHITE_NITS/10000, .1593017578125)
    return np.power((.8359375+18.8515625*p)/(1+18.6875*p), 78.84375)


def decode(code, encoding):
    if encoding == "srgb":
        return np.where(code <= .04045, code/12.92,
                        np.power((code+.055)/1.055, 2.4))
    p = np.power(code.astype(np.float64), 1/78.84375)
    nits = 10000*np.power(np.maximum(p-.8359375, 0)/(18.8515625-18.6875*p), 1/.1593017578125)
    return (nits @ TO_709.T)/WHITE_NITS


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def generate(out, scene, width, height, frames, encoding):
    out.mkdir(parents=True, exist_ok=False)
    layout = "RGBA8" if encoding == "srgb" else "RGB10A2"
    raw = out/"frames.raw"
    ideal = hashlib.sha256()
    with raw.open("xb") as f:
        for t in range(frames):
            linear = fixture.render(width, height, t, scene)
            ideal.update(linear.astype("<f4").tobytes())
            f.write(fixture.encoded(encode(linear, encoding), layout).tobytes())
    with (out/"timestamps.csv").open("x", encoding="utf8", newline="") as f:
        w = csv.writer(f)
        w.writerow(("index", "qpc"))
        w.writerows((i, i*1000) for i in range(frames))
    # Nominal equal 120 Hz native source clock of the analytic fixture.
    (out/"frames.raw.timestamps-ns.txt").write_text(
        "\n".join(str(1+round(i*1e9/120)) for i in range(frames))+"\n", encoding="ascii")
    manifest = dict(schema="nexus-fg-color-pair/1", synthetic=True, scene=scene,
                    width=width, height=height, frames=frames, encoding=encoding,
                    layout=layout, format=layout, white_nits=WHITE_NITS,
                    ideal_linear_sha256=ideal.hexdigest(), source_sha256=sha(raw),
                    fixture_sha256=sha(Path(fixture.__file__)),
                    conversion_sha256=sha(Path(__file__)))
    (out/"source.json").write_text(json.dumps(manifest, indent=2), encoding="utf8")
    return manifest


def score(source, predictions, csv_path, factor):
    import math
    import fg_quality as q
    q.torch.set_num_threads(min(q.torch.get_num_threads(), 8))
    if q.cv2 is not None:
        q.cv2.setNumThreads(2)
    meta = json.loads((source/"source.json").read_text(encoding="utf8"))
    assert meta["source_sha256"] == sha(source/"frames.raw")
    width, height, count = (meta[key] for key in ("width", "height", "frames"))
    encoding, layout = (meta[key] for key in ("encoding", "layout"))
    refs = q.raw_frames(source/"frames.raw", width, height, layout)
    preds = q.raw_frames(predictions, width, height, layout)
    rows = list(csv.DictReader(csv_path.open(encoding="utf-8-sig", newline="")))
    if len(refs) != count:
        raise ValueError("source frame count differs from manifest")
    all_groups=validate_manifest(rows,count,factor,len(preds))
    groups,excluded=select_uniform_groups(all_groups,count,source/"timestamps.csv",.15)
    # Score-only code edits must not invalidate an unchanged prepared source.
    # Reproduce the precise linear truth and encoded source bytes instead.
    ideal = []
    h, encoded_hash = hashlib.sha256(), hashlib.sha256()
    for i in range(count):
        linear=fixture.render(width,height,i,meta["scene"])
        im=linear.astype("<f4")
        ideal.append(im)
        h.update(im.tobytes())
        encoded_hash.update(fixture.encoded(encode(linear,encoding),layout).tobytes())
    if h.hexdigest()!=meta["ideal_linear_sha256"] or encoded_hash.hexdigest()!=meta["source_sha256"]:
        raise ValueError("source truth/encoding cannot be reproduced")
    actual = [decode(q.rgb(frame, layout), encoding).astype(np.float32) for frame in refs]
    quantization_mse = float(np.mean([np.mean((a-b)**2, dtype=np.float64)
                                     for a,b in zip(actual, ideal)]))
    net = q.lpips.LPIPS(net="alex", version="0.1").eval()
    weights = {"alexnet_imagenet":Path(q.torch.hub.get_dir())/"checkpoints/alexnet-owt-7be5be79.pth",
               "lpips_calibration":Path(q.lpips.__file__).parent/"weights/v0.1/alex.pth"}
    hashes = {k:sha(v) for k,v in weights.items()}
    assert hashes == {"alexnet_imagenet":"7be5be791159472b1fbf3c69796f7cb30dca7ad8466c2df70058c37116cdee02",
                      "lpips_calibration":"df73285e35b22355a2df87cdb6b70b343713b667eddbda73e1977e0c860835c0"}
    output = []
    outside = 0
    for (l,r), items in groups:
        prev_a,prev_b = ideal[l],actual[l]
        for t,i,rec in items:
            a,b = ideal[t],decode(q.rgb(preds[i],layout),encoding).astype(np.float32)
            outside += int(np.count_nonzero((b<0)|(b>1)))
            p,s,m = q.psnr_ssim(a,b)
            result = dict(rec, left=l,right=r,target=t,phase_index=t-l,
                          psnr_db=p if math.isfinite(p) else None, mse=m,ssim=s,
                          lpips=q.perceptual(net,srgb(a).astype(np.float32),srgb(b).astype(np.float32),"srgb",512),
                          temporal_delta_mae=float(np.abs((b-prev_b)-(a-prev_a)).mean(dtype=np.float64)))
            output.append(result)
            prev_a,prev_b=a,b
        output[-1]["temporal_right_delta_mae"]=float(np.abs((actual[r]-prev_b)-(ideal[r]-prev_a)).mean(dtype=np.float64))
    return dict(schema="nexus-fg-color-pair-score/1", encoding=encoding, factor=factor,
                source_frames=count, expected_complete_groups=len(all_groups),
                excluded_nonuniform_groups=excluded,
                common_space="linear BT.709 / 203 nit; unclamped linear PSNR/SSIM/time, shared sRGB LPIPS",
                source_manifest_sha256=sha(source/"source.json"),
                ideal_linear_sha256=h.hexdigest(), source_sha256=meta["source_sha256"],
                predictions_sha256=sha(predictions), csv_sha256=sha(csv_path),
                weight_sha256=hashes, source_quantization_psnr=-10*math.log10(quantization_mse),
                prediction_channels_outside_common_gamut=outside, rows=output, summary=q.summary(output))


def main():
    p=argparse.ArgumentParser(description=__doc__)
    sub=p.add_subparsers(dest="command", required=True)
    g=sub.add_parser("prepare")
    g.add_argument("--out", type=Path, required=True)
    g.add_argument("--scene", choices=fixture.SCENES, default="occlusion")
    g.add_argument("--width", type=int, default=512)
    g.add_argument("--height", type=int, default=256)
    g.add_argument("--frames", type=int, default=13)
    g.add_argument("--encoding", choices=("srgb","pq"), required=True)
    s=sub.add_parser("score")
    s.add_argument("--source", type=Path, required=True)
    s.add_argument("--predictions", type=Path, required=True)
    s.add_argument("--csv", type=Path, required=True)
    s.add_argument("--out", type=Path, required=True)
    s.add_argument("--factor",type=int,required=True)
    a=p.parse_args()
    root=Path(__file__).resolve().parents[1]
    if not a.out.resolve().is_relative_to(root/"tmp"):
        p.error("output must be under project tmp")
    if a.command=="prepare":
        if min(a.width,a.height)<32 or a.frames<3:
            p.error("require at least 32x32, 3 frames")
        print(json.dumps(generate(a.out,a.scene,a.width,a.height,a.frames,a.encoding),indent=2))
    else:
        result=score(a.source,a.predictions,a.csv,a.factor)
        with a.out.open("x",encoding="utf8") as f:
            json.dump(result,f,indent=2,allow_nan=False)
        print(json.dumps(result["summary"],indent=2))


if __name__=="__main__":
    main()
