"""Run the same long-dot, wakeup, FFN, or vector-regression images on named RTL models."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
from dataclasses import dataclass
from pathlib import Path
import re
from statistics import median
import subprocess

from acc_benchmark_common import digest, root, write_json
from run_vdot_followup import KERNELS, valid_log
from run_vector_dot import run_capture
from stories_ffn import prepare_ffn


@dataclass(frozen=True)
class Workload:
    name: str
    marker: str
    sources: tuple
    flags: tuple = ()


LONG_NAMES = ("vdot16_dual", "rvv_dual", "rvv_quad")
WAKEUP_NAMES = ("vdot8acc_one", "vdot8acc_four", "vdot16acc_one", "vdot16acc_four")
LONG_SOURCES = ("examples/vdot_long_int8_check.c", "examples/vdot_long_int8.S")
REGRESSION = (
    ("vdot_basic", "VDOT_BASIC"),
    ("vdot_int4", "VDOT4"),
    ("vdot_control", "VDOT_CONTROL"),
    ("acc_pipeline", "ACC_PIPELINE"),
    ("acc_registers", "ACC_REGISTERS"),
    ("acc_illegal_precedence", "ACC_PRECEDENCE"),
    ("rvv_multiply", "VDOT2_RVV"),
    ("vdot_wakeup_mask", "VF_MASK"),
)


def workloads(suite):
    if suite == "long":
        yield Workload("int8_tails", "INT8", LONG_SOURCES)
        for length in (512, 1024, 4096, 4099):
            yield Workload(f"int8_{length}", "INT8", LONG_SOURCES, (f"-DINT8_LENGTH={length}",))
    elif suite == "wakeup":
        yield Workload("wakeup", "WAKEUP", ("examples/vdot_wakeup_check.c", "examples/vdot_wakeup.S"))
    elif suite == "ffn":
        sources = ("examples/stories_ffn.c", "examples/gemv_int4.S", "examples/gemv_segmented.S")
        for variant, name in enumerate(KERNELS["packed"]):
            flags = ("-DGEMV_M=8", "-DGEMV_FFN", f"-DFFN_VARIANT={variant}",
                     "-ffp-contract=off", "-fno-math-errno")
            yield Workload(name, "FFN", sources, flags)
    else:
        for name, marker in REGRESSION:
            yield Workload(name, marker, (f"examples/{name}.c",))


def pass_line(log, case):
    line = re.search(rf"^{case.marker}_PASS\b[^\r\n]*", log, re.M)
    if not line or not valid_log(log, case.marker):
        raise RuntimeError(f"{case.name} failed its self-check")
    return line[0]


def prepare(case, args):
    folder = args.output / case.name
    folder.mkdir()
    elf, binary = folder / "test.elf", folder / "test.bin"
    libraries = ()
    flags = case.flags
    if case.marker == "FFN":
        flags += (f"-I{args.output}",)
        libraries = ("-Wl,--start-group", "-lm", "-lc", "-lgcc", "-Wl,--end-group")
    gcc = ["riscv64-unknown-elf-gcc", "-march=rv64gcv", "-mabi=lp64d", "-mcmodel=medany",
           "-O2", "-fno-tree-vectorize", "-ffreestanding", "-nostdlib", "-ffunction-sections",
           "-fdata-sections", "-Wl,--gc-sections", "-T", "workloads/link.ld", "-Iworkloads",
           *flags, "workloads/start.S", *case.sources, *libraries, "-o", elf]
    reference = [args.nemu, "--batch", f"--flash-image={args.flash}", binary]
    objcopy = ["riscv64-unknown-elf-objcopy", "-O", "binary", elf, binary]
    objdump = ["riscv64-unknown-elf-objdump", "-d", elf]
    write_json(folder / "commands.json", {k: list(map(str, v)) for k, v in
                                          (("gcc", gcc), ("objcopy", objcopy), ("objdump", objdump),
                                           ("nemu", reference))})
    run_capture(gcc, folder / "build.log")
    subprocess.run(objcopy, cwd=root, check=True)
    run_capture(objdump, folder / "test.dis")
    return binary, pass_line(run_capture(reference, folder / "nemu.log"), case)


def samples(case, text, expected):
    rows = re.findall(rf"^{case.marker},([\d,]+)$", text, re.M)
    measurements = []
    for row in rows:
        numbers = list(map(int, row.split(",")))
        if case.marker == "WAKEUP":
            length, variant, *cycles = numbers
            name = WAKEUP_NAMES[variant]
        elif case.marker == "INT8":
            variant, *cycles = numbers
            name = LONG_NAMES[variant]
            length = int(case.name.split("_")[1])
        elif case.marker == "FFN":
            variant, *cycles = numbers
            name = KERNELS["packed"][variant]
            if name != case.name:
                raise RuntimeError(f"Unexpected FFN kernel in {case.name}")
            length = None
        else:
            raise RuntimeError(f"Unexpected cycle table in {case.name}")
        if len(cycles) != 5 or min(cycles) <= 0:
            raise RuntimeError(f"Incomplete cycle row in {case.name}")
        measurements.append({"kernel": name, "length": length, "cycles": cycles})
    actual = {(row["kernel"], row["length"]) for row in measurements}
    if len(actual) != len(measurements) or actual != expected:
        raise RuntimeError(f"Unexpected cycle rows in {case.name}: {actual}")
    return measurements


def expected_samples(case):
    if case.marker == "WAKEUP":
        return {(name, length) for name in WAKEUP_NAMES for length in (64, 256)}
    if case.marker == "INT8" and case.flags:
        return {(name, int(case.name.split("_")[1])) for name in LONG_NAMES}
    if case.marker == "FFN":
        return {(case.name, None)}
    return set()


def run_model(model, case, binary, reference_pass, args):
    name, emu = model
    folder = binary.parent / name
    folder.mkdir()
    log = folder / "rtl.log"
    command = [emu, "-i", binary, "-F", args.flash, "--ram-size=128MB",
               f"--diff={args.reference}", "--no-squash", "-C", "10000000"]
    write_json(folder / "command.json", list(map(str, command)))
    with log.open("w") as stream:
        run = subprocess.run(command, cwd=root, stdout=stream, stderr=stream, timeout=7200)
    (folder / "exit-status.txt").write_text(f"{run.returncode}\n")
    text = re.sub(r"\x1b\[[0-9;]*m", "", log.read_text())
    core = re.search(r"Commit SHA is: ([0-9a-f]+), dirty: 0", text)
    if run.returncode or not core or "Difftest enabled" not in text:
        raise RuntimeError(f"Clean RTL Difftest did not pass, see {log}")
    if pass_line(text, case) != reference_pass:
        raise RuntimeError(f"NEMU and RTL result markers differ, see {log}")
    result = {
        "model": name, "case": case.name, "core": core[1], "self_check": reference_pass,
        "measurements": samples(case, text, expected_samples(case)),
        "sha256": {p.name: digest(p) for p in (binary, binary.parent / "test.dis",
                                               binary.parent / "nemu.log", log)},
    }
    write_json(folder / "result.json", result)
    medians = [median(row["cycles"]) for row in result["measurements"]]
    print(f"PASS {name} {case.name} {medians}", flush=True)
    return result


def save_summary(output, results, metadata):
    with (output / "cycles.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("model", "case", "kernel", "length", "sample", "cycles"))
        for record in results:
            for row in record["measurements"]:
                writer.writerows((record["model"], record["case"], row["kernel"], row["length"], n, value)
                                 for n, value in enumerate(row["cycles"], 1))
    write_json(output / "results.json", {**metadata, "results": results})


def model_arg(text):
    name, sep, path = text.partition("=")
    if not sep or not re.fullmatch(r"[A-Za-z0-9_-]+", name) or not Path(path).is_file():
        raise argparse.ArgumentTypeError("expected MODEL_NAME=/path/to/emu")
    return name, Path(path).resolve()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", required=True, choices=("long", "wakeup", "ffn", "regression"))
    parser.add_argument("--case", action="append", help="run an individual case (repeatable)")
    parser.add_argument("--model", type=model_arg, action="append", required=True)
    parser.add_argument("--nemu", type=Path, default=root / "build/vector-dot/riscv64-nemu-interpreter")
    parser.add_argument("--reference", type=Path, default=root / "build/vector-dot/riscv64-nemu-interpreter-so")
    parser.add_argument("--flash", type=Path, default=root / "build/workloads/flash.bin")
    parser.add_argument("--checkpoint", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if args.jobs < 1 or len(args.model) != len(dict(args.model)):
        parser.error("use positive --jobs and distinct model names")
    if args.suite == "ffn" and not args.checkpoint:
        parser.error("--checkpoint is required for FFN")
    for name in ("nemu", "reference", "flash"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    cases = tuple(workloads(args.suite))
    if args.case:
        names = {case.name for case in cases}
        unknown = set(args.case) - names
        if unknown:
            parser.error(f"unknown cases {sorted(unknown)} for {args.suite}; choose from {', '.join(sorted(names))}")
        cases = tuple(case for case in cases if case.name in args.case)
    args.output = args.output.resolve()
    args.output.mkdir(parents=True)
    sources = {root / name for case in cases for name in case.sources}
    sources.update(root / path for path in ("workloads/link.ld", "workloads/start.S", "workloads/console.h"))
    sources.update(map(Path, (__file__, root / "scripts/acc_benchmark_common.py",
                              root / "scripts/run_vector_dot.py", root / "scripts/run_vdot_followup.py")))
    metadata = {
        "suite": args.suite,
        "models": {name: {"path": str(path), "sha256": digest(path)} for name, path in args.model},
        "reference_sha256": digest(args.reference), "nemu_sha256": digest(args.nemu),
        "flash_sha256": digest(args.flash),
        "compiler": subprocess.check_output(["riscv64-unknown-elf-gcc", "--version"], text=True).splitlines()[0],
    }
    if args.suite == "ffn":
        header = args.output / "stories_ffn_inputs.h"
        metadata["ffn"] = prepare_ffn(args.checkpoint.resolve(strict=True), header)
        metadata["ffn"]["input_sha256"] = digest(header)
        sources.add(root / "scripts/stories_ffn.py")
    metadata["source_sha256"] = {str(path.resolve().relative_to(root)): digest(path) for path in sorted(sources)}
    write_json(args.output / "inputs.json", metadata)
    prepared = [(case, *prepare(case, args)) for case in cases]
    if args.suite == "ffn" and len({check for _, _, check in prepared}) != 1:
        raise RuntimeError("FFN kernels disagree on the complete output")
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        jobs = [pool.submit(run_model, model, case, binary, check, args)
                for model in args.model for case, binary, check in prepared]
        results = [future.result() for future in as_completed(jobs)]
    save_summary(args.output, sorted(results, key=lambda row: (row["model"], row["case"])), metadata)


if __name__ == "__main__":
    main()
