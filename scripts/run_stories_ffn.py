"""Compare complete W4A8 feed-forward kernels on a named XiangShan RTL model."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import subprocess

from acc_benchmark_common import digest, root, write_json
from run_vdot_peer import Workload, model_arg, prepare, run_model, save_summary
from stories_ffn import prepare_ffn


VARIANTS = {"vdot4.acc": 0, "rvv_unit_stride": 3}
PACKED_STEPS = {"first": ("-DW4A8_FIRST_DOT",), "high": ("-DW4A8_HIGH_DOT",),
                "both": ("-DW4A8_FIRST_DOT", "-DW4A8_HIGH_DOT"),
                "full-group": ("-DW4A8_FULL_GROUP",)}


def workload(name, fused, packed_steps=None):
    sources = ["examples/stories_ffn_fused.c", "examples/gemv_int4.S", "examples/gemv_segmented.S"]
    if fused:
        sources.extend(("examples/stories_ffn_projection.S", "examples/stories_ffn_activation.c"))
    flags = ("-DGEMV_M=8", "-DGEMV_FFN", f"-DFFN_VARIANT={VARIANTS[name]}",
             f"-DFFN_FUSED={int(fused)}", "-ffp-contract=off", "-fno-math-errno")
    if name == "vdot4.acc" and packed_steps is not None:
        flags += PACKED_STEPS[packed_steps]
    return Workload(name, "FFN", tuple(sources), flags)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", required=True, type=model_arg)
    parser.add_argument("--checkpoint", required=True, type=Path)
    parser.add_argument("--token", type=int, default=1, help="token ID at position zero")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--case", action="append", choices=VARIANTS)
    parser.add_argument("--previous", action="store_true", help="run the unfused projection and scalar activation")
    parser.add_argument("--packed-steps", choices=PACKED_STEPS,
                        help="select the packed-dot instructions used by the fused projection")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--nemu", type=Path, default=root / "build/vector-dot/riscv64-nemu-interpreter")
    parser.add_argument("--reference", type=Path, default=root / "build/vector-dot/riscv64-nemu-interpreter-so")
    parser.add_argument("--flash", type=Path, default=root / "build/workloads/flash.bin")
    args = parser.parse_args()
    names = args.case or tuple(VARIANTS)
    if args.jobs < 1 or len(set(names)) != len(names):
        parser.error("use a positive --jobs and distinct cases")
    if args.packed_steps and (args.previous or "vdot4.acc" not in names):
        parser.error("--packed-steps requires the fused vdot4.acc case")
    for option in ("checkpoint", "nemu", "reference", "flash"):
        setattr(args, option, getattr(args, option).resolve(strict=True))
    args.output = args.output.resolve()
    args.output.mkdir(parents=True)
    cases = tuple(workload(name, not args.previous, args.packed_steps) for name in names)
    header = args.output / "stories_ffn_inputs.h"
    inputs = prepare_ffn(args.checkpoint, header, args.token)
    inputs["input_sha256"] = digest(header)
    source_files = {name for case in cases for name in case.sources}
    source_files.update(("workloads/link.ld", "workloads/start.S", "workloads/console.h",
                         "scripts/stories_ffn.py", "scripts/acc_benchmark_common.py",
                         "scripts/run_vector_dot.py", "scripts/run_vdot_followup.py",
                         "scripts/run_vdot_peer.py", "scripts/run_stories_ffn.py"))
    model_name, model_path = args.model
    metadata = {
        "mode": "previous" if args.previous else "fused",
        "packed_steps": args.packed_steps,
        "model": {"name": model_name, "sha256": digest(model_path)},
        "compiler": subprocess.check_output(["riscv64-unknown-elf-gcc", "--version"], text=True).splitlines()[0],
        "ffn": inputs,
        "source_sha256": {name: digest(root / name) for name in sorted(source_files)},
        "nemu_sha256": digest(args.nemu), "reference_sha256": digest(args.reference),
        "flash_sha256": digest(args.flash),
    }
    write_json(args.output / "inputs.json", metadata)
    built = [(case, *prepare(case, args)) for case in cases]
    if len({marker for _, _, marker in built}) != 1:
        raise RuntimeError("FFN kernels disagree on the complete output")
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        pending = [pool.submit(run_model, args.model, case, binary, marker, args)
                   for case, binary, marker in built]
        results = [job.result() for job in as_completed(pending)]
    save_summary(args.output, sorted(results, key=lambda x: x["case"]), metadata)


if __name__ == "__main__":
    main()
