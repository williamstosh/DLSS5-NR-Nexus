"""Export the official Apache-2.0 Depth Anything V2 Small anchor to ONNX."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--weights", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--validation-directory", type=Path)
    parser.add_argument("--height", type=int, default=294)
    parser.add_argument("--width", type=int, default=518)
    args = parser.parse_args()
    if min(args.height, args.width) <= 0 or args.height % 14 or args.width % 14:
        parser.error("Input dimensions must be positive multiples of the model patch size 14")
    weights = args.weights.resolve(strict=True)
    weight_sha = hashlib.sha256(weights.read_bytes()).hexdigest()
    if weight_sha != "715fade13be8f229f8a70cc02066f656f2423a59effd0579197bbf57860e1378":
        parser.error("Use the official Depth Anything V2 Small weight identified by the dependency manifest")
    sys.path.insert(0, str(args.source.resolve(strict=True)))
    import torch
    import onnx
    from depth_anything_v2.dpt import DepthAnythingV2

    torch.set_num_threads(4)
    torch.manual_seed(17)
    model = DepthAnythingV2(encoder="vits", features=64, out_channels=[48, 96, 192, 384])
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))
    model.eval()
    image = torch.randn(1, 3, args.height, args.width)
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    with torch.inference_mode():
        reference = model(image)
        torch.onnx.export(model, (image,), output, input_names=["image"], output_names=["inverse_depth"],
                          opset_version=17, dynamo=False, do_constant_folding=True)
    if args.validation_directory:
        args.validation_directory.mkdir(parents=True, exist_ok=True)
        image.numpy().astype("<f4").tofile(args.validation_directory / "input.f32")
        reference.numpy().astype("<f4").tofile(args.validation_directory / "reference.f32")
    graph = onnx.load(str(output), load_external_data=True)
    onnx.checker.check_model(graph)
    metadata = {
        "model": "Depth Anything V2 Small", "license": "Apache-2.0",
        "weights_sha256": weight_sha, "torch": torch.__version__, "onnx": onnx.__version__,
        "opset": 17, "shape": [1, 3, args.height, args.width], "layout": "NCHW",
        "input_domain": "aspect-preserving RGB, ImageNet mean/std after color-managed SDR proxy",
        "mean": [0.485, 0.456, 0.406], "std": [0.229, 0.224, 0.225],
        "depth_domain": "relative inverse depth; larger is nearer; not game-world camera depth",
        "reference_shape": list(reference.shape), "reference_finite": bool(torch.isfinite(reference).all()),
        "reference_min": float(reference.min()), "reference_max": float(reference.max()),
        "onnx_sha256": hashlib.sha256(output.read_bytes()).hexdigest(),
        "evidence": "STATIC export structure; production GPU inference and visual quality not evaluated",
    }
    output.with_suffix(".json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(metadata))


if __name__ == "__main__":
    main()