"""Run the packed-weight modes and grouped dot contract on XiangShan and NEMU."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from acc_benchmark_common import digest, root, write_json
from run_vdot_peer import Workload, model_arg, prepare, run_model


def cases(name):
    if name == "packed":
        yield (Workload("packed", "W4A8_FAST", ("examples/w4a8_fast_check.c",)),
               "W4A8_FAST_PASS cases=390 faults=6 failure=0")
        return
    if name == "full-group":
        yield (Workload("full-group", "W4A8_GROUP", ("examples/w4a8_full_group_check.c",)),
               "W4A8_GROUP_PASS cases=408 faults=6 failure=0")
        return
    for shape in range(8):
        yield (Workload(f"grouped-{shape}", "VDOT_GROUPED", ("examples/vdot_grouped_check.c",),
                        (f"-DGROUPED_SHAPE={shape}",)),
               f"VDOT_GROUPED_PASS cases=36 faults={5 if shape == 0 else 0}")


def run(args, workload, expected):
    binary, marker = prepare(workload, args)
    if marker != expected:
        raise RuntimeError(f"Unexpected NEMU result: {marker}")
    return run_model(args.model, workload, binary, marker, args)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=model_arg, required=True)
    parser.add_argument("--case", choices=("packed", "grouped", "full-group"), required=True)
    parser.add_argument("--nemu", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--flash", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    for name in ("nemu", "reference", "flash"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    args.output = args.output.resolve()
    args.output.mkdir(parents=True)
    cases_to_run = list(cases(args.case))
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = [pool.submit(run, args, *case) for case in cases_to_run]
        results = [result.result() for result in results]
    inputs = {name for workload, _ in cases_to_run for name in workload.sources}
    inputs.update(("workloads/start.S", "workloads/link.ld", "workloads/console.h"))
    write_json(args.output / "results.json",
               {"software_sha256": {name: digest(root / name) for name in sorted(inputs)},
                "emu_sha256": digest(args.model[1]),
                "nemu_sha256": digest(args.nemu),
                "reference_sha256": digest(args.reference),
                "flash_sha256": digest(args.flash), "results": results})


if __name__ == "__main__":
    main()
