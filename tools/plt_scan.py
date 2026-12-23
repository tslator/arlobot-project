#!/usr/bin/env python3
"""plt_scan.py — T15-pattern PLT scan over test-binary disassembly (bead
arlobot-okk).

For every memcpy/memset/fwrite/fread@plt call site in the given objdump -d
output, recover the constant byte count (memcpy/memset: rdx; fwrite/fread:
rdx=nmemb x rsi=size) and classify the source pointer:

  * stack slot  lea -off(%rbp): a local buffer occupies [rbp-off, rbp-off+len),
    which cannot extend past rbp, so len > off is a definite over-read —
    exactly the T15 pattern (buf[300] written by fwrite(buf, 1, NVM_SIZE)).
  * global      lea ...(%rip): sized at compile time (the capture sinks are
    memset(&global, 0, sizeof) — safe by construction); reported, not flagged.
  * anything else (register/heap/argument): unresolved; reported for review.

Exit status: 1 if any definite stack over-read is found, else 0. Unresolved
sites are informational (ASan does not intercept fwrite, so this static leg
complements the sanitizer and valgrind legs; see tools/ci.sh).

Usage:
  objdump -d build-tools/test_foo | python3 tools/plt_scan.py -
  python3 tools/plt_scan.py build-tools/*.s
"""
import argparse
import re
import sys

CALL = re.compile(r"call\s+[0-9a-f]+\s+<(\w+@plt)>")
MOV_IMM = re.compile(r"mov\s+\$(0x[0-9a-f]+|\d+),%(rdx|edx|rsi|esi)\b")
MOV_TO = re.compile(r"mov\s+.*,%(rdx|edx|rsi|esi|rdi)\b")
# source-pointer setups walked back from the call
LEA_RBP = re.compile(r"lea\s+(-?0x[0-9a-f]+)\(%rbp\),%(rax|rdi|rsi)\b")
LEA_RIP = re.compile(r"lea\s+\S+\(%rip\),%(rax|rdi|rsi)\b")

# fn -> (byte-count regs, size-reg for nmemb form, source-pointer regs)
TARGETS = {
    "memcpy@plt": (("rdx", "edx"), None, ("rsi",)),
    "memset@plt": (("rdx", "edx"), None, ("rdi", "rax")),
    "fwrite@plt": (("rdx", "edx"), ("rsi", "esi"), ("rdi", "rax")),
    "fread@plt": (("rdx", "edx"), ("rsi", "esi"), ("rdi", "rax")),
}


def last_imm(lines, i, regs, limit=20):
    """Constant loaded into one of regs before the call at line i, else None."""
    for back in range(1, limit):
        j = i - back
        if j < 0:
            break
        ln = lines[j]
        if CALL.search(ln):
            break
        m = MOV_IMM.search(ln)
        if m and m.group(2) in regs:
            return int(m.group(1), 0)
        mt = MOV_TO.search(ln)
        if mt and mt.group(1) in regs:
            return None  # loaded from a non-constant
    return None


def last_src(lines, i, regs, limit=14):
    """How the source-pointer register was last set before the call."""
    for back in range(1, limit):
        j = i - back
        if j < 0:
            break
        ln = lines[j]
        if CALL.search(ln):
            break
        m = LEA_RBP.search(ln)
        if m and m.group(2) in regs:
            return ("stack", abs(int(m.group(1), 0)))
        m = LEA_RIP.search(ln)
        if m and m.group(1) in regs:
            return ("global", None)
    return ("unresolved", None)


def scan_file(path, threshold=512):
    """Return (flags, notes) for one objdump -d listing."""
    lines = open(path, errors="replace").read().splitlines()
    flags, notes = [], []
    for i, ln in enumerate(lines):
        m = CALL.search(ln)
        if not m or m.group(1) not in TARGETS:
            continue
        fn = m.group(1)
        count_regs, size_regs, src_regs = TARGETS[fn]
        nbytes = last_imm(lines, i, count_regs)
        if nbytes is None:
            continue
        if size_regs:  # fwrite/fread: bytes = nmemb * size
            size = last_imm(lines, i, size_regs)
            if size is None:
                continue
            nbytes *= size
        if nbytes <= threshold:
            continue
        kind, off = last_src(lines, i, src_regs)
        addr = ln.split(":")[0].strip()
        if kind == "stack" and off is not None and nbytes > off:
            flags.append(
                f"OVER-READ {path}:{addr}: {fn} reads {nbytes} B from stack "
                f"slot -{off:#x}(%rbp): buffer cannot fit (T15 pattern)"
            )
        else:
            notes.append((path, fn, nbytes, kind))
    return flags, notes


def main():
    ap = argparse.ArgumentParser(description="T15-pattern PLT scan")
    ap.add_argument("paths", nargs="+", help="objdump -d listings, or '-' for stdin")
    ap.add_argument("--threshold", type=int, default=512,
                    help="minimum constant byte count to report (default 512)")
    args = ap.parse_args()

    all_flags, all_notes, n = [], [], 0
    for path in args.paths:
        if path == "-":
            flags, notes = scan_stdin(args.threshold)
        else:
            flags, notes = scan_file(path, args.threshold)
        n += 1
        all_flags += flags
        all_notes += notes
    # aggregate review notes: one line per (file, fn, bytes, kind)
    counts = {}
    for path, fn, nbytes, kind in all_notes:
        key = (path, fn, nbytes, kind)
        counts[key] = counts.get(key, 0) + 1
    for (path, fn, nbytes, kind), c in sorted(counts.items()):
        where = f"{c}x " if c > 1 else ""
        print(f"review {where}{path}: {fn} {nbytes} B, src={kind}")
    for flag in all_flags:
        print(flag)
    n_notes = sum(counts.values())
    print(f"plt_scan: {n} listing(s), {n_notes} site(s) for review, "
          f"{len(all_flags)} definite over-read(s)")
    return 1 if all_flags else 0


def scan_stdin(threshold=512):
    import tempfile, os
    with tempfile.NamedTemporaryFile("w", suffix=".s", delete=False) as f:
        f.write(sys.stdin.read())
        name = f.name
    try:
        return scan_file(name, threshold)
    finally:
        os.unlink(name)


if __name__ == "__main__":
    sys.exit(main())
