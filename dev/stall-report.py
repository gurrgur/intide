#!/usr/bin/env python3
"""Summarize a wfde stall profile (wfde/stall-profile, plugin/src/stall-profiler.hpp).

  dev/stall-report.py [LOG] [--stalls N] [--depth N]

LOG defaults to $XDG_RUNTIME_DIR/wfde-stalls.log. Stacks are symbolized with
eu-addr2line (local -debug packages, else debuginfod). Each sample is one
sampling period (normally 1 ms) of a main thread that was not waiting in
epoll_wait: either on the CPU or blocked in another system call.
"""

import argparse
import collections
import os
import re
import struct
import subprocess
import sys


def syscall_names():
    names = {-2: "on CPU", -1: "blocked (no syscall)", -3: "?"}
    for header in ("/usr/include/asm/unistd_64.h", "/usr/include/x86_64-linux-gnu/asm/unistd_64.h"):
        try:
            with open(header) as f:
                for m in re.finditer(r"#define __NR_(\w+)\s+(\d+)", f.read()):
                    names[int(m.group(2))] = m.group(1)
            break
        except OSError:
            continue
    return names


def parse(path):
    maps, stalls = [], []
    with open(path) as f:
        for line in f:
            if line.startswith("M "):
                parts = line[2:].split(maxsplit=5)
                if len(parts) == 6 and parts[5].startswith("/"):
                    lo, hi = (int(x, 16) for x in parts[0].split("-"))
                    maps.append((lo, hi, int(parts[2], 16), parts[5].strip()))
            elif line.startswith("# wfde stall profile"):
                maps, stalls = [], []  # a new run in the same file: keep only the last
            elif line.startswith("E "):
                _, start, dur, n, untimed = line.split()
                stalls.append({"start": float(start), "dur": float(dur), "untimed": int(untimed), "samples": []})
            elif line.startswith("S ") and stalls:
                parts = line.split()
                stalls[-1]["samples"].append((float(parts[1]), int(parts[2]), [int(x, 16) for x in parts[3:]]))
    return maps, stalls


_segments = {}


def file_vaddr(path, offset):
    """ELF virtual address of a file offset (PT_LOAD segments)."""
    if path not in _segments:
        segs = []
        try:
            with open(path, "rb") as f:
                ident = f.read(64)
                if ident[:4] == b"\x7fELF" and ident[4] == 2:
                    phoff, = struct.unpack_from("<Q", ident, 32)
                    phentsize, phnum = struct.unpack_from("<HH", ident, 54)
                    f.seek(phoff)
                    for _ in range(phnum):
                        ph = f.read(phentsize)
                        p_type, _, p_offset, p_vaddr, _, p_filesz = struct.unpack_from("<IIQQQQ", ph)
                        if p_type == 1:
                            segs.append((p_offset, p_filesz, p_vaddr))
        except OSError:
            pass
        _segments[path] = segs
    for p_offset, p_filesz, p_vaddr in _segments[path]:
        if p_offset <= offset < p_offset + p_filesz:
            return offset - p_offset + p_vaddr
    return offset


def symbolize(maps, pcs):
    """{pc: "function (library)"} for return addresses (pc - 1 looked up)."""
    by_file = collections.defaultdict(list)
    where = {}
    for pc in pcs:
        for lo, hi, off, path in maps:
            if lo <= pc < hi:
                by_file[path].append(pc)
                where[pc] = (path, file_vaddr(path, pc - 1 - lo + off))
                break
    names = {}
    for path, file_pcs in by_file.items():
        addrs = [hex(where[pc][1]) for pc in file_pcs]
        try:
            out = subprocess.run(["eu-addr2line", "-f", "-C", "-e", path, *addrs],
                                 capture_output=True, text=True, timeout=300).stdout.splitlines()
        except (OSError, subprocess.SubprocessError):
            out = []
        lib = os.path.basename(path)
        for i, pc in enumerate(file_pcs):
            fn = out[2 * i] if 2 * i < len(out) else "??"
            loc = out[2 * i + 1] if 2 * i + 1 < len(out) else ""
            if fn == "??":
                fn = f"{lib}+{where[pc][1]:#x}"
            loc = re.sub(r":0$", "", loc.rsplit("/", 1)[-1]) if loc and not loc.startswith("??") else ""
            names[pc] = (fn, lib, loc)
    for pc in pcs:
        names.setdefault(pc, (f"{pc:#x}", "?", ""))
    return names


NOISE = re.compile(r"^(lib(c|stdc\+\+|gcc_s|pthread)\.so|ld-linux)")
SIGNAL_FRAMES = 2  # the profiler's handler and the kernel's signal trampoline


def short(fn, limit=110):
    fn = re.sub(r"\(.*\)( const)?$", "", fn)  # drop parameter lists
    fn = re.sub(r"std::__cxx11::|std::", "", fn)
    return fn if len(fn) <= limit else fn[:limit - 1] + "…"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log", nargs="?",
                    default=os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), "wfde-stalls.log"))
    ap.add_argument("--stalls", type=int, default=15, help="longest stalls to show in detail")
    ap.add_argument("--depth", type=int, default=14, help="frames per hot path")
    args = ap.parse_args()

    maps, stalls = parse(args.log)
    if not stalls:
        print("No stalls recorded.")
        return
    nr_names = syscall_names()
    all_pcs = {pc for s in stalls for _, _, st in s["samples"] for pc in st[SIGNAL_FRAMES:]}
    names = symbolize(maps, all_pcs)

    def frames(stack):
        """Root-first (function, lib, location) of a sample, without the signal frames."""
        return [names[pc] for pc in reversed(stack[SIGNAL_FRAMES:])]

    total = sum(s["dur"] for s in stalls)
    durs = sorted((s["dur"] for s in stalls), reverse=True)
    print(f"{len(stalls)} stalls, {total:.0f} ms in total; longest: "
          + ", ".join(f"{d:.0f}" for d in durs[:12]) + " ms")
    buckets = collections.Counter("≥100 ms" if d >= 100 else "50-100 ms" if d >= 50 else "20-50 ms" if d >= 20
                                  else "<20 ms" for d in durs)
    print("  " + ", ".join(f"{k}: {v}" for k, v in sorted(buckets.items())))

    # --- what the main thread was doing, over all stall samples ---------------------------
    samples = [(nr, frames(st)) for s in stalls for _, nr, st in s["samples"]]
    n = len(samples) or 1
    print(f"\n== Main thread state during stalls ({len(samples)} samples)")
    states = collections.Counter(nr_names.get(nr, str(nr)) for nr, _ in samples)
    for state, count in states.most_common(10):
        print(f"  {100 * count / n:5.1f}%  {state}")

    print("\n== Blocking system calls and who made them (first non-libc frame)")
    blockers = collections.Counter()
    for nr, fr in samples:
        if nr >= 0:
            caller = next((f for f in reversed(fr) if not NOISE.match(f[1])), ("?", "?", ""))
            blockers[(nr_names.get(nr, str(nr)), short(caller[0], 80), caller[1])] += 1
    for (call, fn, lib), count in blockers.most_common(15):
        print(f"  {100 * count / n:5.1f}%  {call:<12} {fn}  [{lib}]")

    print("\n== Inclusive time by function (share of all stall samples)")
    inclusive = collections.Counter()
    for _, fr in samples:
        for key in {(short(f[0]), f[1]) for f in fr}:
            inclusive[key] += 1
    for (fn, lib), count in inclusive.most_common(45):
        if not NOISE.match(lib):
            print(f"  {100 * count / n:5.1f}%  {fn}  [{lib}]")

    print("\n== Self time (innermost frame)")
    self_time = collections.Counter((short(fr[-1][0]), fr[-1][1]) for _, fr in samples if fr)
    for (fn, lib), count in self_time.most_common(15):
        print(f"  {100 * count / n:5.1f}%  {fn}  [{lib}]")

    # --- the longest stalls ------------------------------------------------------------------
    print(f"\n== Longest {min(args.stalls, len(stalls))} stalls (hot path: frames in ≥ 60% of its samples)")
    for s in sorted(stalls, key=lambda s: -s["dur"])[:args.stalls]:
        fr_list = [frames(st) for _, _, st in s["samples"]]
        state = collections.Counter(nr_names.get(nr, str(nr)) for _, nr, _ in s["samples"])
        print(f"\n-- {s['dur']:.0f} ms at {s['start'] / 1000:.1f} s, {len(fr_list)} samples"
              + (f" (+{s['untimed']} not sampled)" if s["untimed"] else "") + ": "
              + ", ".join(f"{k} {v}" for k, v in state.most_common(4)))
        if not fr_list:
            continue
        common = collections.Counter()
        for fr in fr_list:
            for key in dict.fromkeys(f for f in fr):
                common[key] += 1
        # Hot path: walk the most frequent stack, keep frames shared by most samples.
        longest = max(fr_list, key=lambda fr: sum(common[f] for f in fr))
        hot = [f for f in longest if common[f] >= 0.6 * len(fr_list) and not NOISE.match(f[1])]
        for fn, lib, loc in hot[-args.depth:]:
            print(f"     {short(fn)}  [{lib}{(' ' + loc) if loc else ''}]")
        tails = collections.Counter(tuple(short(f[0], 60) for f in fr[-3:]) for fr in fr_list)
        for tail, count in tails.most_common(3):
            print(f"       {count:3d}× … " + " → ".join(tail))


if __name__ == "__main__":
    sys.exit(main())
