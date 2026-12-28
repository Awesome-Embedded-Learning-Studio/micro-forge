#!/usr/bin/env python3
"""Compare cppos serial bytes from QEMU and the RV64 Wasm interpreter.

Build each cppos chapter's kernel target in build-cppos/<chapter> first.
Run all chapters with python3 scripts/checks/cppos.py, or select individual
ones with --chapter 1 --chapter 13. Both engines run the original boot.cmake
for each chapter, including its prompt-driven console.cmake for ch12 and ch13.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
CPPOS = Path(os.environ.get("CPPOS_ROOT", Path.home() / "TAMCPP-OS/code/volumn_codes/vol8-labs/cppos"))
HARNESS = ROOT / "wasm/harness/cppos.mjs"


def boot(script, machine, log):
    """Use upstream's 20-second timeout, ordered event checks and raw log."""
    command = ["cmake", "-DMACHINE=" + ";".join(map(str, machine)), f"-DLOG={log}", "-P", script]
    try:
        subprocess.run(command, stdin=subprocess.DEVNULL, check=True, timeout=30)
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(f"{script} timed out after 30s, see {log}") from exc
    except subprocess.CalledProcessError as exc:
        raise RuntimeError(f"{script} failed (status {exc.returncode}), see {log}") from exc
    return log.read_bytes()


def guest_serial(raw):
    """Drop only the OpenSBI banner, never normalize cppos CRLF or whitespace."""
    end = re.search(rb"^Boot HART MEDELEG[ \t]+:[ \t]+0x[0-9a-fA-F]+\r?\n", raw, re.M)
    if not end or b"OpenSBI" not in raw[:end.start()]:
        raise RuntimeError("cannot locate the end of the OpenSBI banner (Boot HART MEDELEG)")
    return raw[end.end():]


def check(args, number):
    """Boot one identical kernel image on both machines and report the first difference."""
    chapters = list(args.cppos.glob(f"ch{number:02d}-*/test/boot.cmake"))
    if len(chapters) != 1:
        raise RuntimeError(f"expected one ch{number:02d}-*/test/boot.cmake under {args.cppos}")
    script = chapters[0]
    name = script.parents[1].name
    elf = args.build / name / "kernel.elf"
    if not elf.is_file():
        raise RuntimeError(f"missing {elf}, build the cppos kernel target first")

    # Match cppos's cmake/qemu.cmake test machine, including virtual time.
    qemu = ["qemu-system-riscv64", "-machine", "virt", "-m", "128M", "-smp", "1",
            "-bios", "default", "-display", "none", "-serial", "stdio", "-monitor", "none",
            "-nic", "none", "-no-reboot", "-icount", "shift=2,sleep=off", "-kernel", elf]
    reference = guest_serial(boot(script, qemu, args.logs / f"{name}.qemu.log"))
    if args.qemu_only:
        print(f"{name}: QEMU passed ({len(reference)} guest bytes)", flush=True)
        return

    node = ["node", HARNESS, args.wasm, elf, "--timeout", "18"]
    actual = boot(script, node, args.logs / f"{name}.wasm.log")
    if reference != actual:
        offset = next((i for i, (q, w) in enumerate(zip(reference, actual)) if q != w),
                      min(len(reference), len(actual)))
        raise RuntimeError(f"{name}: serial mismatch at guest byte {offset}, see {args.logs}\n"
                           f"QEMU ({len(reference)} bytes): {reference[offset:offset+64]!r}\n"
                           f"Wasm ({len(actual)} bytes): {actual[offset:offset+64]!r}")
    print(f"{name}: QEMU and Wasm passed, {len(actual)} guest bytes match", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cppos", type=Path, default=CPPOS, help="cppos source root")
    parser.add_argument("--build", type=Path, default=ROOT / "build-cppos", help="chapter build root")
    parser.add_argument("--wasm", type=Path, default=ROOT / "build-wasm-rv64/engine-rv64.wasm")
    parser.add_argument("--logs", type=Path, default=ROOT / "build-cppos/logs")
    parser.add_argument("--chapter", type=int, choices=range(1, 14), action="append")
    parser.add_argument("--qemu-only", action="store_true", help="verify reference images only")
    args = parser.parse_args()
    if not args.qemu_only and not args.wasm.is_file():
        parser.error(f"missing {args.wasm}, build the cppos-virt Wasm engine first")
    try:
        args.logs.mkdir(parents=True, exist_ok=True)
        for number in args.chapter or range(1, 14):
            check(args, number)
    except (OSError, RuntimeError) as exc:
        sys.exit(f"cppos: {exc}")


if __name__ == "__main__":
    main()
