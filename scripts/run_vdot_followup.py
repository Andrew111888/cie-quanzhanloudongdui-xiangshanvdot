"""Compare packed INT4, quantized projections and long INT8 on one RTL model."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
from datetime import datetime, timezone
import math
from pathlib import Path
import re
from statistics import median
import subprocess
import struct

from acc_benchmark_common import digest, root, write_json
from run_vector_dot import gemv_inputs, initializer, run_capture


KERNELS = {
    "packed": ("vdot4.acc", "rvv_gather", "rvv_segmented", "rvv_unit_stride"),
    "long": ("vdot", "rvv_chunk_reduce", "rvv_lane_acc", "vdot.acc", "vdot16.acc", "vdot16_split"),
    "layer": ("pack", "reuse", "complete"),
}
PROGRAMS = {
    "packed": ("examples/gemv_packed_compare.c", "examples/gemv_int4.S", "examples/gemv_segmented.S"),
    "long": ("examples/vdot_long_compare.c", "examples/gemv_row16.S"),
    "layer": ("examples/quantized_linear.c", "examples/gemv_int4.S", "examples/gemv_segmented.S"),
}
MARKERS = {"packed": "PACKED", "long": "INT8_LONG", "layer": "LINEAR"}
CHECKPOINT_SHA256 = "b0a507e7ad0f626624f17112325e66691f9076d622e1d3274d103d00299f2696"


def f32(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


def read_checkpoint(path):
    if digest(path) != CHECKPOINT_SHA256:
        raise ValueError("expected the published llama2.c Stories260K v0 checkpoint")
    data = path.read_bytes()
    dim, _, layers, _, _, vocab, _ = struct.unpack_from("<7i", data)
    token = 1  # The BOS token of the llama2.c 512-token tokenizer.
    embedding = struct.unpack_from(f"<{dim}f", data, 28 + token * dim * 4)
    attention_rms = struct.unpack_from(f"<{dim}f", data, 28 + vocab * dim * 4)
    wq = struct.unpack_from(f"<{dim * dim}f", data, 28 + (vocab + layers) * dim * 4)
    square = 0.0
    for value in embedding:
        square = f32(square + f32(value * value))
    normalization = f32(1.0 / f32(math.sqrt(f32(f32(square / dim) + f32(1e-5)))))
    activation = [f32(scale * f32(value * normalization))
                  for scale, value in zip(attention_rms, embedding)]
    return activation, [list(wq[r * dim:(r + 1) * dim]) for r in range(dim)]


def quantize(values, maximum):
    peak = max(map(abs, values))
    inverse = f32(maximum / peak) if peak else 0.0
    return [round(f32(value * inverse)) for value in values], f32(peak / maximum)


def linear_inputs(checkpoint, m, k):
    x, matrix = checkpoint
    x = x[:k]
    matrix = [row[:k] for row in matrix[:m]]
    if k > len(x):  # Controlled extension of the real slice for a one-element last group.
        assert k - len(x) == 1
        x.append(f32(0.1875))
        for r, row in enumerate(matrix):
            row.append(f32((r - m // 2) / 32))
    qx, sx = quantize(x, 127)
    outputs = [0.0] * m
    group_dots = []
    for start in range(0, k, 32):
        dots = []
        for r, row in enumerate(matrix):
            qw, sw = quantize(row[start:start + 32], 7)
            total = sum(a * b for a, b in zip(qx[start:start + 32], qw))
            dots.append(total)
            outputs[r] = f32(outputs[r] + f32(total * f32(sx * sw)))
        group_dots.append(dots)
    fp_reference = [math.fsum(a * w for a, w in zip(x, row)) for row in matrix]
    errors = [a - b for a, b in zip(outputs, fp_reference)]
    bits = [struct.unpack("<I", struct.pack("<f", value))[0] for value in outputs]
    header = "\n".join([
        f"static const float activation[{k}]={initializer(a.hex() + 'f' for a in x)};",
        f"static const float weights[{m}][{k}]="
        f"{initializer(initializer(w.hex() + 'f' for w in row) for row in matrix)};",
        f"static const int32_t golden_dots[{len(group_dots)}][{m}]="
        f"{initializer(initializer(row) for row in group_dots)};",
        f"static const uint32_t golden_bits[{m}]={initializer(bits)};",
    ]) + "\n"
    details = {"groups": len(group_dots), "group_dots": m * len(group_dots), "fp32_outputs": m,
               "max_abs_quantization_error": max(map(abs, errors)),
               "relative_l2_quantization_error": math.sqrt(math.fsum(e * e for e in errors) /
                                                            math.fsum(v * v for v in fp_reference))}
    return header, details


def configurations(suite):
    if suite == "packed":
        yield from ((f"{m}x{k}", m, k, 0, None) for m in (1, 4, 8) for k in (32, 128, 512))
        yield "extreme_positive", 8, 512, -128, None
        yield "extreme_negative", 8, 512, 127, None
    elif suite == "long":
        yield from ((str(k), 1, k, 0, None) for k in (32, 128, 512))
    else:
        for m, k in ((64, 64), (13, 63), (9, 65), (8, 64)):
            for variant, name in enumerate(KERNELS["packed"]):
                yield f"{m}x{k}-{name}", m, k, 0, variant


def valid_log(log, marker):
    return (re.search(rf"^{marker}_PASS\b", log, re.M) and "HIT GOOD TRAP" in log
            and not re.search(r"ABORT|different at pc|HIT BAD TRAP|CRITICAL ERROR", log, re.I))


def run_rtl(argv, log):
    with log.open("w") as stream:
        subprocess.run(list(map(str, argv)), cwd=root, stdout=stream, stderr=stream,
                       check=True, timeout=2400)
    return re.sub(r"\x1b\[[0-9;]*m", "", log.read_text())


def benchmark(suite, paths, output, checkpoint, configuration):
    name, m, k, edge, variant = configuration
    work = output / name
    work.mkdir()
    elf, binary = work / "test.elf", work / "test.bin"
    flags = [f"-DGEMV_M={m}", f"-DGEMV_K={k}", f"-DLONG_K={k}"]
    headers = []
    details = {}
    if suite == "packed":
        header = work / "gemv_inputs.h"
        header.write_text(gemv_inputs(m, k, edge))
        headers.append(header)
        if edge:
            flags.append("-DGEMV_EDGE")
    elif suite == "layer":
        text, details = linear_inputs(checkpoint, m, k)
        header = work / "linear_inputs.h"
        header.write_text(text)
        headers.append(header)
        flags = ["-DGEMV_M=8", f"-DLINEAR_M={m}", f"-DLINEAR_K={k}",
                 f"-DLINEAR_VARIANT={variant}", "-ffp-contract=off"]
        details["variant"] = KERNELS["packed"][variant]
    build = ["riscv64-unknown-elf-gcc", "-march=rv64gcv", "-mabi=lp64d", "-mcmodel=medany",
             "-O2", "-fno-tree-vectorize", "-ffreestanding", "-nostdlib", "-ffunction-sections",
             "-fdata-sections", "-Wl,--gc-sections", "-T", "workloads/link.ld", "-Iworkloads",
             f"-I{work}", *flags, "workloads/start.S", *PROGRAMS[suite], "-o", elf]
    reference = [paths["nemu"], "--batch", f"--flash-image={paths['flash']}", binary]
    dut = [paths["emu"], "-i", binary, "-F", paths["flash"], "--ram-size=128MB",
           f"--diff={paths['reference']}", "--no-squash", "-C", "10000000"]
    write_json(work / "commands.json", {name: list(map(str, args)) for name, args in
                                       (("build", build), ("nemu", reference), ("rtl", dut))})
    run_capture(build, work / "build.log")
    subprocess.run(["riscv64-unknown-elf-objcopy", "-O", "binary", elf, binary], check=True)
    run_capture(["riscv64-unknown-elf-objdump", "-d", elf], work / "test.dis")
    nemu = run_capture(reference, work / "nemu.log")
    marker = MARKERS[suite]
    if not valid_log(nemu, marker):
        raise RuntimeError(f"NEMU did not pass {work / 'nemu.log'}")
    rtl = run_rtl(dut, work / "rtl.log")
    core = re.search(r"Commit SHA is: ([0-9a-f]+), dirty: 0", rtl)
    if not core or "Difftest enabled" not in rtl or not valid_log(rtl, marker):
        raise RuntimeError(f"RTL did not pass {work / 'rtl.log'}")
    pattern = rf"^{marker}_PASS\b[^\r\n]*"
    pass_line = re.search(pattern, rtl, re.M)[0]
    assert pass_line == re.search(pattern, nemu, re.M)[0], name
    receipt = {"case": name, "m": m, "k": k, "edge": edge, "core": core[1], "pass": pass_line, **details,
               "sha256": {path.name: digest(path) for path in
                          [binary, work / "test.dis", work / "rtl.log", work / "nemu.log", *headers]}}
    series = re.findall(rf"^{marker},(\d+),([\d,]+)$", rtl, re.M)
    assert sorted(int(v) for v, _ in series) == ([] if edge else list(range(len(KERNELS[suite])))), name
    samples = []
    for v, counts in series:
        cycles = [int(value) for value in counts.split(",")]
        count = 1 if suite == "layer" and v in ("0", "2") else 5
        assert len(cycles) == count and min(cycles) > 0, name
        samples.extend((name, KERNELS[suite][int(v)], r, c) for r, c in enumerate(cycles, 1))
    write_json(work / "result.json", {"receipt": receipt, "samples": samples})
    print(f"PASS {suite} {name}", flush=True)
    return receipt, samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", required=True, choices=PROGRAMS)
    for option in ("emu", "reference", "nemu", "flash"):
        parser.add_argument(f"--{option}", required=True, type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--checkpoint", type=Path, help="Stories260K v0 checkpoint for the layer suite")
    parser.add_argument("--case", action="append", help="Run specific shapes instead of the entire suite")
    parser.add_argument("--jobs", type=int, choices=range(1, 13), default=4)
    args = parser.parse_args()
    if (args.suite == "layer") != (args.checkpoint is not None):
        parser.error("provide --checkpoint exactly for the layer suite")
    checkpoint = read_checkpoint(args.checkpoint) if args.checkpoint else None
    selected = list(configurations(args.suite))
    if args.case:
        selected = [item for item in selected if item[0] in args.case]
        if set(args.case) != {item[0] for item in selected}:
            parser.error("unknown case in the selected suite")
    paths = {name: getattr(args, name).resolve(strict=True) for name in ("emu", "reference", "nemu", "flash")}
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    output = (args.output or root / "reports" / f"vdot-{args.suite}-{stamp}").resolve()
    output.mkdir(parents=True)
    sources = set(PROGRAMS[args.suite]) | {"workloads/start.S", "workloads/console.h", "workloads/link.ld",
                                          "scripts/run_vdot_followup.py", "scripts/acc_benchmark_common.py",
                                          "scripts/run_vector_dot.py"}
    if args.suite == "long":
        sources.add("examples/acc_benchmark.c")
    source_hash = {name: digest(root / name) for name in sorted(sources)}
    binary_hash = {name: digest(path) for name, path in paths.items()}
    if args.checkpoint:
        binary_hash["checkpoint"] = CHECKPOINT_SHA256
        paths["checkpoint"] = args.checkpoint
    print(f"Evidence directory: {output}", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(lambda config: benchmark(args.suite, paths, output, checkpoint, config), selected))
    records = [entry[0] for entry in results]
    assert len({entry["core"] for entry in records}) == 1
    assert all(digest(root / name) == value for name, value in source_hash.items())
    assert all(digest(paths[name]) == value for name, value in binary_hash.items())
    samples = [row for _, series in results for row in series]
    with (output / "cycles.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("case", "variant", "repeat", "cycles"))
        writer.writerows(samples)
    medians = {}
    for name, value, _, _ in samples:
        if name not in medians:
            medians[name] = {}
        if value not in medians[name]:
            medians[name][value] = median(cycles for n, v, _, cycles in samples if (n, v) == (name, value))
    write_json(output / "results.json", {"suite": args.suite, "core": records[0]["core"],
              "difftest": True, "artifacts": binary_hash, "sources": source_hash, "cases": records,
              "cycles_sha256": digest(output / "cycles.csv"), "median_cycles": medians})


if __name__ == "__main__":
    main()
