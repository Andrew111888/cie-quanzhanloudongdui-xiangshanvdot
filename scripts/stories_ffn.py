"""Prepare the first Stories260K FFN and an independent W4A8 reference."""
import math
import struct

from acc_benchmark_common import digest
from run_vector_dot import initializer
from run_vdot_followup import CHECKPOINT_SHA256, f32, quantize


def rms_norm(values, weights):
    square = 0.0
    for x in values:
        square = f32(square + f32(x * x))
    mean = f32(f32(square / len(values)) + f32(1e-5))
    inverse = f32(1.0 / f32(math.sqrt(mean)))
    return [f32(w * f32(inverse * x)) for w, x in zip(weights, values)]


def project_float(matrix, values):
    result = []
    for row in matrix:
        total = 0.0
        for w, x in zip(row, values):
            total = f32(total + f32(w * x))
        result.append(total)
    return result


def swiglu(gate, up):
    output = []
    for g, u in zip(gate, up):
        sigmoid = f32(1.0 / f32(1.0 + f32(math.exp(-g))))
        output.append(f32(f32(g * sigmoid) * u))
    return output


def project_packed(name, matrix, q_input, scale):
    groups = (len(q_input) + 31) // 32
    rows = len(matrix)
    padded_rows = (rows + 7) // 8 * 8
    weights, scales, dots = [], [], []
    result = [0.0] * rows
    for group in range(groups):
        start = group * 32
        for r, row in enumerate(matrix):
            quantized, weight_scale = quantize(row[start:start + 32], 7)
            total = sum(w * x for w, x in zip(quantized, q_input[start:start + 32]))
            dots.append(total)
            result[r] = f32(result[r] + f32(total * f32(scale * weight_scale)))
            quantized += [0] * (32 - len(quantized))
            weights.append(initializer((quantized[i] & 15) | ((quantized[i + 1] & 15) << 4)
                                       for i in range(0, 32, 2)))
            scales.append(weight_scale)
        weights.extend(["{0}"] * (padded_rows - rows))
        scales.extend([0.0] * (padded_rows - rows))
    declarations = [
        f"static const uint8_t {name}_bytes[{len(weights)}][16] "
        f"__attribute__((aligned(64))) = {initializer(weights)};",
        float_array(f"{name}_scale", scales),
        f"static const int32_t {name}_dot[{len(dots)}] = {initializer(dots)};",
    ]
    return result, declarations, len(dots)


def float_array(name, values):
    return f"static const float {name}[{len(values)}] = {initializer(x.hex() + 'f' for x in values)};"


def prepare_ffn(checkpoint, output, token=1):
    if digest(checkpoint) != CHECKPOINT_SHA256:
        raise ValueError("expected the published llama2.c Stories260K v0 checkpoint")
    data = checkpoint.read_bytes()
    dim, hidden, layers, heads, kv_heads, vocab, _ = struct.unpack_from("<7i", data)
    if not 0 <= token < vocab:
        raise ValueError(f"token {token} is outside the Stories260K vocabulary")
    head_width = dim // heads
    kv_width = head_width * kv_heads
    offset = 28

    def read(count, total_layers=1):
        nonlocal offset
        values = struct.unpack_from(f"<{count}f", data, offset)
        offset += 4 * count * total_layers
        return values

    def matrix(columns, rows):
        values = read(columns * rows, layers)
        return [values[start:start + columns] for start in range(0, len(values), columns)]

    embedding = read(vocab * dim)[token * dim:(token + 1) * dim]
    attention_norm = read(dim, layers)
    offset += 4 * layers * (dim * dim + kv_width * dim)  # Skip Wq and Wk.
    value_weights = matrix(dim, kv_width)
    out_weights = matrix(dim, dim)
    ffn_norm = read(dim, layers)
    w1, w2, w3 = matrix(dim, hidden), matrix(hidden, dim), matrix(dim, hidden)

    # At position zero, the softmax has one element per head. Each query head
    # receives the projected value of its KV head, then Wo mixes the heads.
    values = project_float(value_weights, rms_norm(embedding, attention_norm))
    repeats = heads // kv_heads
    attention = [values[h // repeats * head_width + i]
                 for h in range(heads) for i in range(head_width)]
    residual = [f32(x + y) for x, y in zip(embedding, project_float(out_weights, attention))]
    normalized = rms_norm(residual, ffn_norm)

    q_input, input_scale = quantize(normalized, 127)
    gate, gate_data, gate_dots = project_packed("w1", w1, q_input, input_scale)
    up, up_data, up_dots = project_packed("w3", w3, q_input, input_scale)
    q_hidden, hidden_scale = quantize(swiglu(gate, up), 127)
    out, out_data, out_dots = project_packed("w2", w2, q_hidden, hidden_scale)
    expected = [f32(x + y) for x, y in zip(residual, out)]
    full_precision = project_float(w2, swiglu(project_float(w1, normalized),
                                              project_float(w3, normalized)))
    fp32 = [f32(x + y) for x, y in zip(residual, full_precision)]
    errors = [reference - actual for reference, actual in zip(fp32, expected)]
    output.write_text("\n".join([
        f"enum {{ model_dim = {dim}, model_hidden = {hidden} }};",
        float_array("residual_input", residual), float_array("norm_weight", ffn_norm),
        *gate_data, *up_data, *out_data,
        f"static const int8_t golden_input[{dim}] = {initializer(q_input)};",
        f"static const int8_t golden_hidden[{hidden}] = {initializer(q_hidden)};",
        float_array("golden_output", expected),
    ]) + "\n")
    return {
        "checkpoint_sha256": CHECKPOINT_SHA256,
        "layer": 0, "token": token, "position": 0,
        "shapes": {"w1": [hidden, dim], "w3": [hidden, dim], "w2": [dim, hidden]},
        "weight_group": 32, "tile_rows": 8, "group_dots": gate_dots + up_dots + out_dots,
        "max_abs_quantization_error": max(map(abs, errors)),
        "relative_l2_quantization_error": math.sqrt(math.fsum(e * e for e in errors) /
                                                     math.fsum(x * x for x in fp32)),
    }
