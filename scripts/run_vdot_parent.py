"""Exercise the generated ExuBlock_2 writeback, with selectable wiring faults."""
import argparse
from pathlib import Path
import re
import subprocess

from acc_benchmark_common import digest, root, write_json


TOP = "ExuBlock_2"
FAULTS = (
    ("activation-source", "io_in_bits_src_0", "io_in_0_0_bits_src_1", "incorrect writeback data"),
    ("weight-source", "io_in_bits_src_1", "io_in_0_0_bits_src_2", "incorrect writeback data"),
    ("accumulator-sign", "io_in_bits_src_2",
     "(io_in_0_0_bits_src_2 ^ 128'h00000000000000008000000000000000)", "incorrect writeback data"),
    ("vector-length", "io_in_bits_src_4",
     "(io_in_0_0_bits_fuOpType[8] ? 128'h0 : io_in_0_0_bits_src_4)", "incorrect writeback control"),
    ("physical-destination", "io_in_bits_pdest", "(io_in_0_0_bits_pdest ^ 8'h1)", "incorrect writeback identity"),
    ("write-enable", "io_in_bits_vecWen", "1'b0", "incorrect writeback control"),
    ("missed-redirect", "io_flush_valid", "1'b0", "unexpected writeback valid"),
    ("self-redirect", "io_flush_bits_level", "1'b0", "unexpected writeback valid"),
    ("redirect-wrap", "io_flush_bits_robIdx_flag", "~io_flush_bits_robIdx_flag", "unexpected writeback valid"),
    ("drop-older-input", "io_in_valid", "(io_in_0_0_valid & ~io_flush_valid)", "unexpected writeback valid"),
    ("operation-select", "io_in_bits_fuOpType", "9'h060", "incorrect writeback control"),
)


def with_faults(text):
    instance = re.search(r"^  ExeUnit_13 exus \(.*?^  \);", text, re.M | re.S)
    if not instance:
        raise ValueError("Cannot identify the generated VIMac execution slot in ExuBlock_2")
    block = instance[0]
    for number, (_, port, replacement, _) in enumerate(FAULTS, 1):
        pattern = rf"(\.{port}\s*\()([\w']+)(\))"
        block, count = re.subn(pattern,
                               lambda m: f"{m[1]}(test_fault == 4'd{number} ? {replacement} : {m[2]}){m[3]}",
                               block)
        if count != 1:
            raise ValueError(f"Cannot locate the generated connection for {port}")
    text = text[:instance.start()] + block + text[instance.end():]
    anchor = f"module {TOP}(\n"
    if text.count(anchor) != 1:
        raise ValueError("Cannot identify the generated parent module header")
    return text.replace(anchor, anchor + "  input [3:0] test_fault,\n", 1)


def build(args, label, source, faults):
    output = args.output / label
    output.mkdir()
    rtl = output / f"{TOP}.sv"
    rtl.write_text(source)
    obj = output / "obj"
    harness = root / "verification/vdot_parent.cpp"
    command = [args.verilator, "--cc", "--exe", "--build", "-j", str(args.jobs),
               "--top-module", TOP, "--timescale", "1ns/1ns", "-DSYNTHESIS",
               "-Wno-fatal", "--Mdir", obj, "-y", args.rtl_dir, rtl, harness]
    if faults:
        command.extend(("-CFLAGS", "-DPARENT_FAULTS"))
    write_json(output / "command.json", list(map(str, command)))
    with (output / "build.log").open("w") as log:
        subprocess.run(command, cwd=root, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=3600)
    return output, obj / f"V{TOP}"


def test(args, output, exe, name, fault, status, marker):
    log = output / f"{name}.log"
    command = [exe, args.mode, str(fault)]
    with log.open("w") as stream:
        result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, timeout=60)
    if result.returncode != status or marker not in log.read_text():
        raise RuntimeError(f"Expected status {status} and {marker}. See {log}.")
    print(name, log.read_text().rstrip(), flush=True)
    return {"case": name, "fault": fault, "marker": marker, "exit_status": status,
            "log_sha256": digest(log)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rtl-dir", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--verilator", default="verilator")
    parser.add_argument("--jobs", type=int, default=3)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--extended", dest="mode", action="store_const", const="extended")
    modes.add_argument("--grouped", dest="mode", action="store_const", const="grouped")
    modes.add_argument("--full-group", dest="mode", action="store_const", const="full-group")
    parser.set_defaults(mode="original")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    args.rtl_dir = args.rtl_dir.resolve(strict=True)
    args.output = args.output.resolve()
    source = (args.rtl_dir / f"{TOP}.sv").read_text()
    faulty = with_faults(source)
    args.output.mkdir(parents=True)
    control = "VDOT_PARENT_PASS accepted=1072 killed=16 written=1056"
    output, exe = build(args, "original", source, False)
    result = [test(args, output, exe, "original", 0, 0, control)]
    output, exe = build(args, "faults", faulty, True)
    result.append(test(args, output, exe, "disabled", 0, 0, control))
    for number, (name, _, _, marker) in enumerate(FAULTS, 1):
        result.append(test(args, output, exe, name, number, 1, marker))
    write_json(args.output / "results.json", {"mode": args.mode,
        "parent_sha256": digest(args.output / "original" / f"{TOP}.sv"),
        "mutation_sha256": digest(args.output / "faults" / f"{TOP}.sv"),
        "harness_sha256": digest(root / "verification/vdot_parent.cpp"), "results": result})


if __name__ == "__main__":
    main()
