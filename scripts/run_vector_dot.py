"""Verify packed-weight dot products and measure four equivalent GEMV kernels."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
from datetime import datetime, timezone
import os
from pathlib import Path
import re
import random
import statistics
import subprocess

from acc_benchmark_common import digest, root, write_json


def run_capture(command, log):
    arguments = list(map(str, command))
    with log.open("w") as stream:
        subprocess.run(arguments, cwd=root, stdout=stream, stderr=stream,
                       check=True, timeout=900)
    return re.sub(r"\x1b\[[0-9;]*m", "", log.read_text())


def summarize(samples):
    medians = []
    names = ("packed_vdot4", "packed_rvv", "unpacked_rvv", "unpacked_vdot16")
    for m in (1, 4, 8):
        for k in (32, 128, 512):
            row = {"m": m, "k": k}
            for variant, name in enumerate(names):
                values = [sample for sample in samples
                          if (sample[0], sample[1], sample[2]) == (m, k, variant)]
                assert sorted(sample[3] for sample in values) == list(range(1, 6))
                cycles = [sample[4] for sample in values]
                assert min(cycles) > 0
                row[name] = {"median": statistics.median(cycles),
                             "min": min(cycles), "max": max(cycles)}
            medians.append(row)
    return medians


def initializer(values):
    return "{" + ",".join(map(str, values)) + "}"


def signed(value, bits):
    return value - (1 << bits) if value >= (1 << (bits - 1)) else value


def random_inputs():
    rng = random.Random(0x681249d3)
    records = []
    for _ in range(1000):
        activation, weights, seed = (bytes(rng.randrange(256) for _ in range(16)) for _ in range(3))
        products = []
        for mode in range(5):
            packed = activation if mode == 3 else weights
            initial = (seed, activation, weights, activation, weights)[mode]
            slots = []
            for g in range(2):
                total = int.from_bytes(initial[4*g:4*g+4], "little")
                for i in range(8*g, 8*g+8):
                    total += signed(activation[i], 8) * signed((packed[i//2] >> (4*(i%2))) & 15, 4)
                slots.append(total & 0xffffffff)
            products.append(initializer(slots))
        vectors = [f"{{.bytes={initializer(vector)}}}" for vector in (activation, weights, seed)]
        records.append(initializer([*vectors, initializer(products)]))
    return records


def gemv_inputs(m, k, edge):
    activation = [edge if edge else (i * 37 + 17) % 256 - 128 for i in range(k)]
    weights = [[-8 if edge else (i * 11 + r * 7 + 1 + (i >> 4)) % 16 - 8
                for i in range(k)] for r in range(m)]
    packed = [[(w[i] & 15) | ((w[i+1] & 15) << 4) for i in range(0, k, 2)] for w in weights]
    expected = [sum(a * b for a, b in zip(activation, w)) & 0xffffffff for w in weights]
    return "\n".join([
        f"static const int8_t input[{k}] __attribute__((aligned(64)))={initializer(activation)};",
        f"static const uint8_t packed[{m}][{k//2}] __attribute__((aligned(64)))="
        f"{initializer(initializer(row) for row in packed)};",
        f"static const int8_t unpacked[{m}][{k}] __attribute__((aligned(64)))="
        f"{initializer(initializer(row) for row in weights)};",
        f"static const uint32_t golden[{m}]={initializer(expected)};",
    ]) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("emu", "reference", "nemu", "flash"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--jobs", type=int, choices=range(1, 13), default=4)
    args = parser.parse_args()
    paths = {name: getattr(args, name).resolve(strict=True)
             for name in ("emu", "reference", "nemu", "flash")}
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    output = (args.output or root / "reports" / f"vector-dot-{stamp}-{os.getpid()}").resolve()
    output.mkdir(parents=True)

    inputs = ["scripts/run_vector_dot.py", "scripts/acc_benchmark_common.py", "workloads/start.S",
              "workloads/link.ld", "workloads/console.h", "examples/vdot_int4.c",
              "examples/gemv_int4.c", "examples/gemv_int4.S", "examples/gemv_row16.S",
              "examples/rvv_multiply.c"]
    hashes = {name: digest(root / name) for name in inputs}
    binaries = {name: digest(path) for name, path in paths.items()}
    configurations = [("function", [], ["examples/vdot_int4.c"], "VDOT4_PASS")]
    records = random_inputs()
    shards = 8
    random_shards = {f"random-{part}": records[part*len(records)//shards:(part+1)*len(records)//shards]
                     for part in range(shards)}
    configurations += [(name, ["-DVDOT4_RANDOM"], ["examples/vdot_int4.c"], "VDOT4_PASS")
                       for name in random_shards]
    gemv_shapes = {f"gemv-{m}-{k}": (m, k, 0) for m in (1, 4, 8) for k in (32, 128, 512)}
    gemv_shapes.update({"gemv-positive": (8, 512, -128), "gemv-negative": (8, 512, 127)})
    configurations += [
        (name, [f"-DGEMV_M={m}", f"-DGEMV_K={k}"] + (["-DGEMV_EDGE"] if edge else []),
         ["examples/gemv_int4.c", "examples/gemv_int4.S", "examples/gemv_row16.S"], "GEMV_INT4_PASS")
        for name, (m, k, edge) in gemv_shapes.items()
    ]
    configurations += [
        (f"rvv-{sew}", [f"-DRVV_SEW={sew}"], ["examples/rvv_multiply.c"], "VDOT2_RVV_PASS")
        for sew in (8, 16, 32, 64)
    ]

    def test(configuration):
        name, flags, sources, expected = configuration
        work = output / name
        work.mkdir()
        generated = None
        if name in random_shards:
            generated = work / "random_inputs.h"
            generated.write_text("static const struct sample samples[] = {\n" +
                                 ",\n".join(random_shards[name]) + "\n};\n")
        elif name in gemv_shapes:
            generated = work / "gemv_inputs.h"
            generated.write_text(gemv_inputs(*gemv_shapes[name]))
        elf, binary = work / "test.elf", work / "test.bin"
        build = ["riscv64-unknown-elf-gcc", "-march=rv64gcv", "-mabi=lp64d", "-mcmodel=medany",
                 "-O2", "-fno-tree-vectorize", "-ffreestanding", "-nostdlib",
                 "-T", "workloads/link.ld", "-Iworkloads", "-I" + str(work), *flags,
                 "workloads/start.S", *sources, "-o", elf]
        run_capture(build, work / "build.log")
        subprocess.run(["riscv64-unknown-elf-objcopy", "-O", "binary", elf, binary], check=True)
        run_capture(["riscv64-unknown-elf-objdump", "-d", elf], work / "test.dis")
        standalone = [paths["nemu"], "--batch", f"--flash-image={paths['flash']}", binary]
        difftest = [paths["emu"], "-i", binary, "-F", paths["flash"], "--ram-size=128MB",
                    f"--diff={paths['reference']}", "--no-squash", "-C", "10000000"]
        write_json(work / "commands.json", {k: list(map(str, v)) for k, v in
                   (("compile", build), ("nemu", standalone), ("rtl", difftest))})
        nemu = run_capture(standalone, work / "nemu.log")
        rtl = run_capture(difftest, work / "rtl.log")
        version = re.search(r"Commit SHA is: ([0-9a-f]+), dirty: 0", rtl)
        assert version and "Difftest enabled" in rtl, name
        for log in (nemu, rtl):
            assert expected in log and "HIT GOOD TRAP" in log, name
            assert not re.search(r"ABORT|different at pc|HIT BAD TRAP|CRITICAL ERROR", log, re.I), name

        result = {"name": name, "core": version[1], "rtl_exit": 0, "nemu_exit": 0,
                  "binary_sha256": digest(binary), "rtl_log_sha256": digest(work / "rtl.log"),
                  "nemu_log_sha256": digest(work / "nemu.log")}
        if generated:
            result["generated_inputs_sha256"] = digest(generated)
        samples = []
        if expected == "VDOT4_PASS":
            groups = len(random_shards.get(name, []))
            cases, faults = (groups * 5, 0) if groups else (5, 8)
            pattern = rf"VDOT4_PASS cases={cases} faults={faults} signature=(\d+) failures=0"
            markers = [re.search(pattern, log) for log in (nemu, rtl)]
            assert all(markers) and markers[0][1] == markers[1][1], name
            result.update(cases=cases, random_inputs=groups, illegal_cases=faults,
                          signature=int(markers[0][1]), other_dot_modes=0 if groups else 2)
        elif name.startswith("gemv-"):
            m, k, edge = gemv_shapes[name]
            values = re.findall(r"^GEMV_INT4,(\d+),(\d+),(\d+),([0-9,]+)$", rtl, re.M)
            if edge:
                assert not values
                result.update(directed_runs=4)
            else:
                assert len(values) == 4 and {int(row[2]) for row in values} == set(range(4))
                for sample_m, sample_k, variant, cycles in values:
                    assert (int(sample_m), int(sample_k)) == (m, k)
                    for repeat, count in enumerate(map(int, cycles.split(",")), 1):
                        samples.append((m, k, int(variant), repeat, count))
                assert len(samples) == 20
                result.update(performance_samples=len(samples))
        else:
            sew = int(name[4:])
            operations = 48 if sew == 64 else 72
            markers = [re.search(rf"VDOT2_RVV_PASS,{operations},(\d+)", log)
                       for log in (nemu, rtl)]
            assert all(markers) and markers[0][1] == markers[1][1], name
            result.update(operations=operations, signature=int(markers[0][1]))
        print(f"PASS {name}", flush=True)
        return result, samples

    print(f"Vector dot evidence: {output}", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        checked = list(pool.map(test, configurations))
    receipts = [item[0] for item in checked]
    assert len({receipt["core"] for receipt in receipts}) == 1
    assert sum(receipt.get("random_inputs", 0) for receipt in receipts) == 1000
    assert sum(receipt.get("cases", 0) for receipt in receipts) == 5005
    assert all(digest(root / name) == value for name, value in hashes.items())
    assert all(digest(paths[name]) == value for name, value in binaries.items())
    samples = sorted(sample for _, rows in checked for sample in rows)
    summary = summarize(samples)
    with (output / "cycles.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("m", "k", "variant", "repeat", "cycles"))
        writer.writerows(samples)
    write_json(output / "results.json", {
        "status": "passed", "difftest": True, "core": receipts[0]["core"],
        "source_sha256": hashes, "artifact_sha256": binaries, "tests": receipts,
        "performance_samples": len(samples), "cycles_sha256": digest(output / "cycles.csv"),
        "comparisons": summary,
    })


if __name__ == "__main__":
    main()
