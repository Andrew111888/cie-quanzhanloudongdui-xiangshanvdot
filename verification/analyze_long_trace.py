"""Match retiring PCs to the measured long-dot loop, setup and finalization."""
import argparse
from collections import Counter
import csv
import hashlib
import json
from pathlib import Path
import re
from statistics import median


FUNCTIONS = {
    "vdot": "dot_four",
    "rvv_chunk_reduce": "rvv_reduce_four",
    "rvv_lane_acc": "rvv_lane_sixteen",
    "vdot.acc": "acc_four",
    "vdot16.acc": "gemv_row16_strided",
    "vdot16_split": "gemv_row16_split_strided",
}


def instructions(disassembly, name):
    body = re.search(r"^[0-9a-f]+ <" + re.escape(name) + r">:\n(.*?)(?=\n[0-9a-f]+ <|\Z)",
                     disassembly, re.M | re.S)
    if not body:
        raise ValueError(f"missing function {name}")
    return {int(pc, 16): (int(word, 16), op.split()) for pc, word, op in
            re.findall(r"^[ \t]*([0-9a-f]+):[ \t]+([0-9a-f]+)[ \t]+(.+)$", body[1], re.M)}


def observe_loop(events, code):
    begin, end = [pc for pc, (_, op) in code.items() if op[0] == "rdcycle"]
    first_load = next(pc for pc, (_, op) in code.items() if op[0] == "vle8.v")
    backedge = next(pc for pc, (_, op) in code.items()
                    if op[0] == "bnez" and int(op[1].split(",")[-1], 16) == first_load)
    window = None
    for cycle, _, pc in events:
        if pc == begin:
            assert window is None
            window = []
        if window is None or pc not in code:
            continue
        window.append((cycle, pc))
        if pc != end:
            continue

        start = next(tick for tick, address in window if address == first_load)
        loops = [tick for tick, address in window if address == backedge]
        ops = Counter(code[address][1][0] for _, address in window)
        custom = sum((code[address][0] & 0x7f) == 0x0b for _, address in window)
        loaded = ops["vle8.v"]
        assert len(loops) == 16 and loaded in (64, 128)
        yield {"start_cycle": window[0][0], "first_load_cycle": start,
               "last_backedge_cycle": loops[-1], "end_cycle": cycle,
               "setup": start - window[0][0], "loop": loops[-1] - start, "finish": cycle - loops[-1],
               "loop_iterations": len(loops), "vector_loads": loaded, "custom_dots": custom,
               "vset": ops["vsetivli"] + ops["vsetvli"],
               "arithmetic": {op: ops[op] for op in
                              ("vwmul.vv", "vwadd.wv", "vwredsum.vs", "vredsum.vs", "vadd.vv")},
               "result_stores": ops["vs1r.v"] + ops["sw"] + ops["sd"]}
        window = None
    assert window is None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disassembly", type=Path)
    parser.add_argument("commit_trace", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    with args.commit_trace.open() as stream:
        events = sorted((int(row["cycle"]), int(row["slot"]), int(row["pc"], 16))
                        for row in csv.DictReader(stream))
    disassembly = args.disassembly.read_text()
    variants = {}
    for name, function in FUNCTIONS.items():
        warmup, *series = observe_loop(events, instructions(disassembly, function))
        assert len(series) == 5 and warmup["start_cycle"] < series[0]["start_cycle"], name
        variants[name] = {"runs": series, "median": {key: median(row[key] for row in series)
                          for key in ("setup", "loop", "finish")}}
    source = {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
              for path in (args.disassembly, args.commit_trace)}
    args.output.write_text(json.dumps({"k": 512, "inputs": source, "variants": variants}, indent=2) + "\n")


if __name__ == "__main__":
    main()
