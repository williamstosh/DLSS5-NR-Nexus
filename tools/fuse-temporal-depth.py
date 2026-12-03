"""Derive the shared FP32 depth graph with fused attention from the locked DA2 export."""

from __future__ import annotations

import argparse
from collections import Counter
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import helper, numpy_helper


ORIGINAL_SHA256 = "028d5697dcc8ab08e5a94f06d71a4c70e4b0594e781c69c6ec939f16fc7cdcec"
FUSED_SHA256 = "df5ccd641d2467f57e7889958af63a347a7861abb57105a3989750b8f6c453f0"
DOMAIN = "com.microsoft"
SEQUENCE = 778
HEADS = 6
HEAD_SIZE = 64
HIDDEN = HEADS * HEAD_SIZE
PACKED_SHAPE = "nexus_da2_packed_attention_shape"


def reindex_projection(tensor: onnx.TensorProto, leading_shape: tuple[int, ...]) -> None:
    values = numpy_helper.to_array(tensor)
    if values.shape != (*leading_shape, 3 * HIDDEN) or values.dtype != np.float32:
        raise ValueError(f"Unexpected FP32 projection tensor: {tensor.name}")
    # Keep every weight and bias value. The fused operator takes [head, QKV, channel].
    outer_dimensions = len(leading_shape)
    axes = (*range(outer_dimensions), outer_dimensions + 1, outer_dimensions, outer_dimensions + 2)
    grouped = values.reshape((*leading_shape, 3, HEADS, HEAD_SIZE)).transpose(axes).copy()
    tensor.CopyFrom(numpy_helper.from_array(grouped.reshape(values.shape), name=tensor.name))


def fuse_attention(model: onnx.ModelProto) -> None:
    graph = model.graph
    initializers = {tensor.name: tensor for tensor in graph.initializer}
    by_name = {node.name: node for node in graph.node}
    uses = Counter(name for node in graph.node for name in node.input)
    replaced = set()
    insert_after = {}
    for layer in range(12):
        prefix = f"/blocks.{layer}/attn/"
        projection = by_name[prefix + "qkv/MatMul"]
        projected = by_name[prefix + "qkv/Add"]
        final_shape = by_name[prefix + "Reshape_1"]
        weight = initializers[projection.input[1]]
        bias = initializers[next(name for name in projected.input if name in initializers)]
        if uses[weight.name] != 1 or uses[bias.name] != 1:
            raise ValueError(f"Unexpected shared projection parameter in attention layer {layer}")
        reindex_projection(weight, (HIDDEN,))
        reindex_projection(bias, ())

        keep = {projection.name, projected.name}
        replaced.update(
            node.name for node in graph.node
            if node.name.startswith(prefix) and not node.name.startswith(prefix + "proj/")
            and node.name not in keep and node.op_type != "Constant"
        )
        packed = prefix + "NexusPackedQKV_output"
        insert_after[projected.name] = (
            helper.make_node("Reshape", [projected.output[0], PACKED_SHAPE], [packed],
                             name=prefix + "NexusPackedQKV"),
            helper.make_node("MultiHeadAttention", [packed], list(final_shape.output), domain=DOMAIN,
                             name=prefix + "NexusPackedMHA", num_heads=HEADS, scale=0.125),
        )

    nodes = []
    for node in graph.node:
        if node.name not in replaced:
            nodes.append(node)
            nodes.extend(insert_after.get(node.name, ()))
    live_inputs = {value for node in nodes for value in node.input}
    nodes = [node for node in nodes if node.op_type != "Constant"
             or any(value in live_inputs for value in node.output)]
    graph.ClearField("node")
    graph.node.extend(nodes)
    graph.initializer.append(numpy_helper.from_array(
        np.array([1, SEQUENCE, HEADS, 3, HEAD_SIZE], dtype=np.int64), PACKED_SHAPE))
    model.opset_import.append(helper.make_opsetid(DOMAIN, 1))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path, help="locked depth-anything-v2-small.onnx")
    parser.add_argument("--output", required=True, type=Path, help="new depth-anything-v2-small-nexus.onnx")
    args = parser.parse_args()

    source = args.source.read_bytes()
    if hashlib.sha256(source).hexdigest() != ORIGINAL_SHA256:
        parser.error("Use the original DA2 Small graph pinned by host/temporal-lock.json")
    model = onnx.load_model_from_string(source)
    del source
    fuse_attention(model)
    onnx.checker.check_model(model)
    output = model.SerializeToString()
    digest = hashlib.sha256(output).hexdigest()
    if digest != FUSED_SHA256:
        parser.error(f"Export differs from the verified fused graph (SHA-256 {digest})")
    with args.output.open("xb") as destination:
        destination.write(output)
    print(f"{args.output} SHA-256 {digest}")


if __name__ == "__main__":
    main()
