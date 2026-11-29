"""Replay the published patches from the pinned upstream Git blobs."""
import argparse
import json
from pathlib import Path, PurePosixPath
import subprocess
import tempfile

from acc_benchmark_common import digest, root, write_json


def patch_paths(path):
    files = [line[6:] for line in path.read_text().splitlines() if line.startswith("+++ b/")]
    if not files or len(files) != len(set(files)):
        raise ValueError(f"Invalid patch file list: {path}")
    for name in files:
        relative = PurePosixPath(name)
        if relative.is_absolute() or ".." in relative.parts:
            raise ValueError(f"Unsafe patch path: {name}")
    return files


def replay(upstream, pin, patches, expected):
    files = {name for patch in patches for name in patch_paths(patch)}
    assert files == set(expected), upstream
    with tempfile.TemporaryDirectory(prefix="patch-", dir=root / "build") as temporary:
        clean = Path(temporary)
        subprocess.run(["git", "init", "-q"], cwd=clean, check=True)
        subprocess.run(["git", "cat-file", "-e", f"{pin}^{{commit}}"], cwd=upstream, check=True)
        for name in sorted(files):
            base = subprocess.run(["git", "show", f"{pin}:{name}"], cwd=upstream,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if base.returncode == 0:
                target = clean / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(base.stdout)
        for patch in patches:
            subprocess.run(["git", "apply", str(patch)], cwd=clean, check=True)
        actual = {name: digest(clean / name) for name in sorted(files)}
        for name in actual:
            assert actual[name] == expected[name], (upstream, name)
    print(f"PASS {upstream.name}: {len(files)} patched files match the recorded build")
    return {"upstream": pin, "files": actual}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vector-dot", action="store_true", help="Check the shared MAC and INT4 extensions.")
    extension_order = ("int4-init-high", "grouped", "int4-full-group")
    parser.add_argument("--extension", choices=extension_order)
    parser.add_argument("--dependencies", type=Path, default=root / "third_party")
    args = parser.parse_args()
    dependency = args.dependencies.resolve()
    (root / "build").mkdir(exist_ok=True)
    manifest = json.loads((root / "configs/source-manifest.json").read_text())
    pins = manifest["upstream"]
    expected = manifest["patched_sources"]
    paths = {"XiangShan": dependency / "XiangShan", "NEMU": dependency / "NEMU"}
    patches = {"XiangShan": [root / "patches/xiangshan.patch"], "NEMU": [root / "patches/nemu.patch"]}
    shared_mac = args.vector_dot or args.extension is not None
    if shared_mac:
        extension = manifest["vector_dot"]
        pins = {**pins, "YunSuan": extension["yunsuan_upstream"]}
        expected = extension["patched_sources"]
        paths["YunSuan"] = paths["XiangShan"] / "yunsuan"
        patches["YunSuan"] = []
        for name, sequence in patches.items():
            sequence.append(root / "patches/vector-dot" / (name.lower() + ".patch"))
        replay(paths["XiangShan"], pins["XiangShan"], patches["XiangShan"], extension["row16_sources"])
        patches["XiangShan"].append(root / "patches/vector-dot/xiangshan-int4.patch")
    if args.extension:
        additional = manifest["dot_extensions"][args.extension]
        expected = additional["patched_sources"]
        for path, checksum in additional["patches"].items():
            assert digest(root / path) == checksum, path
        for name in ("XiangShan", "NEMU"):
            for suffix in extension_order:
                patches[name].append(root / f"patches/vector-dot/{name.lower()}-{suffix}.patch")
                if suffix == args.extension:
                    break
        if args.extension == "int4-full-group":
            patches["YunSuan"].append(root / "patches/vector-dot/yunsuan-int4-full-group.patch")
    results = {name: replay(paths[name], pins[name], sequence, expected[name])
               for name, sequence in patches.items()}
    label = args.extension or ("vector-dot" if shared_mac else "")
    filename = f"{label}-patch-replay.json" if label else "patch-replay.json"
    output = root / "reports" / filename
    output.parent.mkdir(exist_ok=True)
    write_json(output, results)


if __name__ == "__main__":
    main()
