# Copyright (C) 2026. SPDX-License-Identifier: MIT
"""Compile only the live Scene Feed passes used by Nexus, with the upstream FXC driver."""

import argparse
import importlib.util
from pathlib import Path
import tempfile


def compose_source(text: str, refinement: str) -> str:
    # Keep the unmodified MFG Unlocker source as the single owner of compose.
    # MFG Unlock 2.1.1 changes only the fine search and the subpixel result.
    start = text.index("// The same on the luma: the block's FLOW_BLOCK")
    end = text.index("// motionkeep.3: how far the last camera", start)
    old = "const float2 motion = float2(whole) + float2(Between(next.x, finest, next.y), Between(next.z, finest, next.w));"
    if text.count(old) != 1:
        raise ValueError("Review upstream FlowCS before applying MFG Unlock 2.1.1's refinement")
    text = text[:start] + refinement + "\n" + text[end:]
    return text.replace(old, "const float2 between = float2(Between(next.x, finest, next.y), Between(next.z, finest, next.w));\n"
                             "    const float2 motion = Refined(origin, float2(whole) + between + JitterStep());")


def movers_source(text: str) -> str:
    # Use the upstream marker and coordinate decoder on the actual output
    # pixel. A sparse game vector can be smaller than the mover's analysis tile.
    signature = "bool Wrote(int2 texel, out float2 motion)"
    first = text.index(signature)
    last = text.index("[numthreads(8, 8, 1)]\nvoid MoverPrepareCS", first)
    lookup = text[first:last]
    write = "if (moving > 0.5 * same && abs(motion.x) < float(full.x) && abs(motion.y) < float(full.y))"
    if lookup.count("Middle(texel)") != 1 or text.count(write) != 1:
        raise ValueError("Review upstream MoverApplyCS and sparse-vector lookup")
    pixel = lookup.replace(signature, "bool WrotePixel(uint2 pixel, out float2 motion)").replace("Middle(texel)", "pixel")
    wrapper = signature + "\n{\n    return WrotePixel(Middle(texel), motion);\n}\n\n"
    text = text[:first] + pixel + wrapper + text[last:]
    return text.replace(write, "float2 gameMotion;\n        " + write[:-1]
                        + "\n            && !WrotePixel(uint2(pixel), gameMotion))")


def build(source: Path, refinement: Path, fxc: Path, out: Path) -> None:
    spec = importlib.util.spec_from_file_location("scene_feed_fxc", source / "build_shaders.py")
    driver = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(driver)
    driver.PROGRAMS = {name: driver.PROGRAMS[name] for name in ("compose", "movers", "layers")}
    out.mkdir(parents=True, exist_ok=True)
    # build() resolves its shader inputs beside __file__. Use a private module
    # and a temporary source directory so neither vendor tree is modified.
    with tempfile.TemporaryDirectory(dir=out) as work:
        stage = Path(work)
        movers = movers_source((source / "movers.hlsl").read_text(encoding="utf-8"))
        (stage / "movers.hlsl").write_text(movers, encoding="utf-8")
        for name in ("layers.hlsl", "compose_layout.hlsli"):
            (stage / name).write_text(f'#include "{(source / name).as_posix()}"\n', encoding="utf-8")
        compose = compose_source((source / "compose.hlsl").read_text(encoding="utf-8"),
                                 refinement.read_text(encoding="utf-8"))
        (stage / "compose.hlsl").write_text(compose, encoding="utf-8")
        driver.__file__ = str(stage / "build_shaders.py")
        driver.build(fxc, out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fxc", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    build(root / "third_party/mfg-unlocker/source/native/scene_feed/shaders",
          root / "shaders/scene_flow_refine.hlsli", args.fxc.resolve(strict=True), args.output.resolve())
