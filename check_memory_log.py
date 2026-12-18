#!/usr/bin/env python3
"""
Validate Phase 2 memory.log (and optional bonus.log) against all specification rules.

Usage:
    python3 check_memory_log.py <memory.log> <worst|next|buddy|best|1|2|3|4> [--bonus <bonus.log>] [--allow-large]
"""

from __future__ import annotations

import argparse
import re
import sys

MEMORY_SIZE = 1024
MAX_MEM_REQUEST = 256

ALLOC_RE = re.compile(r"^At time (\d+) allocated (\d+) bytes for process (\d+) from (\d+) to (\d+)$")
FREE_RE = re.compile(r"^At time (\d+) freed (\d+) bytes from process (\d+) from (\d+) to (\d+)$")
MOVE_RE = re.compile(
    r"^At time (\d+) moved (\d+) bytes of process (\d+) from (\d+) to (\d+) to (\d+) to (\d+)$"
)
SWAP_OUT_RE = re.compile(r"^At time (\d+) swapped out (\d+) bytes of process (\d+) from (\d+) to (\d+)$")
SWAP_IN_RE = re.compile(r"^At time (\d+) swapped in (\d+) bytes of process (\d+) from (\d+) to (\d+)$")

POLICY_MAP = {
    "1": "worst",
    "worst": "worst",
    "2": "next",
    "next": "next",
    "3": "buddy",
    "buddy": "buddy",
    "4": "best",
    "best": "best",
}


def next_pow2(n: int) -> int:
    p = 1
    while p < n:
        p <<= 1
    return p


def check_range(pid: int, req: int, start: int, end: int, policy: str, allow_large: bool, ctx: str) -> int:
    if start < 0 or end >= MEMORY_SIZE or start > end:
        raise ValueError(f"{ctx}: invalid byte range {start}..{end} for process {pid}")
    max_req = MEMORY_SIZE if allow_large else MAX_MEM_REQUEST
    if req < 1 or req > max_req:
        raise ValueError(f"{ctx}: invalid memsize {req} for process {pid} (expected 1..{max_req})")
    size = end - start + 1
    if policy == "buddy":
        expected = next_pow2(req)
        if size != expected:
            raise ValueError(f"{ctx}: Buddy block size {size} != rounded {expected} for req {req} (pid {pid})")
        if start % size != 0:
            raise ValueError(f"{ctx}: Buddy block start {start} not aligned to size {size} (pid {pid})")
    else:
        if size != req:
            raise ValueError(f"{ctx}: contiguous block size {size} != req {req} (pid {pid})")
    return size


def check_no_overlap(live: dict, pid: int, start: int, end: int, ctx: str) -> None:
    for other_pid, (o_start, o_end, _) in live.items():
        if other_pid == pid:
            continue
        if not (end < o_start or start > o_end):
            raise ValueError(
                f"{ctx}: overlap between process {pid} ({start}..{end}) and process {other_pid} ({o_start}..{o_end})"
            )


def parse_memory_log(path: str):
    with open(path, "r", encoding="utf-8", newline="") as f:
        raw = f.read()
    if raw == "":
        return []
    if not raw.endswith("\n"):
        raise ValueError(f"{path}: file must end with a newline")
    events = []
    prev_t = -1
    seen_alloc_at_time = False
    for lineno, line in enumerate(raw.split("\n")[:-1], start=1):
        if line == "" or line.startswith("#"):
            raise ValueError(f"{path}:{lineno}: blank lines and comments are not allowed")
        m = ALLOC_RE.match(line)
        if m:
            t, y, pid, i, j = map(int, m.groups())
            kind = "alloc"
        else:
            m = FREE_RE.match(line)
            if not m:
                raise ValueError(f"{path}:{lineno}: invalid line format: {line!r}")
            t, y, pid, i, j = map(int, m.groups())
            kind = "free"
        if t < prev_t:
            raise ValueError(f"{path}:{lineno}: non-monotonic timestamp {t} < {prev_t}")
        if t > prev_t:
            prev_t = t
            seen_alloc_at_time = False
        if kind == "free" and seen_alloc_at_time:
            raise ValueError(
                f"{path}:{lineno}: freed line appears after allocated line at time {t} (frees must come first)"
            )
        if kind == "alloc":
            seen_alloc_at_time = True
        events.append((t, kind, pid, y, i, j, None, None, f"{path}:{lineno}"))
    return events


def parse_bonus_log(path: str):
    with open(path, "r", encoding="utf-8", newline="") as f:
        raw = f.read()
    if raw == "":
        return []
    if not raw.endswith("\n"):
        raise ValueError(f"{path}: file must end with a newline")
    events = []
    prev_t = -1
    for lineno, line in enumerate(raw.split("\n")[:-1], start=1):
        m = MOVE_RE.match(line)
        if m:
            t, y, pid, i, j, k, l = map(int, m.groups())
            kind = "move"
            ev = (t, kind, pid, y, i, j, k, l, f"{path}:{lineno}")
        elif (m := SWAP_OUT_RE.match(line)):
            t, y, pid, i, j = map(int, m.groups())
            ev = (t, "swap_out", pid, y, i, j, None, None, f"{path}:{lineno}")
        elif (m := SWAP_IN_RE.match(line)):
            t, y, pid, i, j = map(int, m.groups())
            ev = (t, "swap_in", pid, y, i, j, None, None, f"{path}:{lineno}")
        else:
            raise ValueError(f"{path}:{lineno}: invalid bonus.log line format: {line!r}")
        if t < prev_t:
            raise ValueError(f"{path}:{lineno}: non-monotonic timestamp {t} < {prev_t}")
        prev_t = t
        events.append(ev)
    return events


def validate(mem_path: str, policy: str, bonus_path: str | None, allow_large: bool) -> None:
    mem_events = parse_memory_log(mem_path)
    bonus_events = parse_bonus_log(bonus_path) if bonus_path else []

    by_time: dict[int, list] = {}
    for ev in mem_events + bonus_events:
        by_time.setdefault(ev[0], []).append(ev)

    live: dict[int, tuple[int, int, int]] = {}
    swapped: dict[int, int] = {}
    alloc_counts: dict[int, int] = {}
    free_counts: dict[int, int] = {}
    initial_ranges: dict[int, tuple[int, int]] = {}

    def apply_event(ev):
        t, kind, pid, y, i, j, k, l, ctx = ev
        if kind == "alloc":
            if alloc_counts.get(pid, 0) > 0:
                raise ValueError(f"{ctx}: process {pid} allocated more than once in memory.log")
            if pid in live or pid in swapped:
                raise ValueError(f"{ctx}: process {pid} is already live or swapped out")
            check_range(pid, y, i, j, policy, allow_large, ctx)
            check_no_overlap(live, pid, i, j, ctx)
            live[pid] = (i, j, y)
            alloc_counts[pid] = 1
            initial_ranges[pid] = (i, j)
        elif kind == "free":
            if free_counts.get(pid, 0) > 0:
                raise ValueError(f"{ctx}: process {pid} freed more than once in memory.log")
            if pid not in live:
                raise ValueError(f"{ctx}: process {pid} freed while not in memory")
            cur_i, cur_j, cur_y = live[pid]
            if (i, j, y) != (cur_i, cur_j, cur_y):
                raise ValueError(
                    f"{ctx}: process {pid} freed ({i}..{j}, {y} B) != current block ({cur_i}..{cur_j}, {cur_y} B)"
                )
            if not bonus_path and (i, j) != initial_ranges[pid]:
                raise ValueError(
                    f"{ctx}: process {pid} freed range {i}..{j} != allocated range {initial_ranges[pid]}"
                )
            del live[pid]
            free_counts[pid] = 1
        elif kind == "swap_out":
            if pid not in live:
                raise ValueError(f"{ctx}: swapped out process {pid} is not currently live")
            cur_i, cur_j, cur_y = live[pid]
            if (i, j, y) != (cur_i, cur_j, cur_y):
                raise ValueError(
                    f"{ctx}: swapped out process {pid} ({i}..{j}, {y} B) != live ({cur_i}..{cur_j}, {cur_y} B)"
                )
            del live[pid]
            swapped[pid] = y
        elif kind == "swap_in":
            if pid not in swapped:
                raise ValueError(f"{ctx}: swapped in process {pid} is not on disk")
            if swapped[pid] != y:
                raise ValueError(f"{ctx}: swapped in memsize {y} != saved {swapped[pid]} for process {pid}")
            check_range(pid, y, i, j, policy, allow_large, ctx)
            check_no_overlap(live, pid, i, j, ctx)
            del swapped[pid]
            live[pid] = (i, j, y)
        elif kind == "move":
            if policy == "buddy":
                raise ValueError(f"{ctx}: compaction move is not allowed with Buddy policy")
            if pid not in live:
                raise ValueError(f"{ctx}: moved process {pid} is not currently live")
            cur_i, cur_j, cur_y = live[pid]
            if (i, j, y) != (cur_i, cur_j, cur_y):
                raise ValueError(
                    f"{ctx}: move source ({i}..{j}, {y} B) != live ({cur_i}..{cur_j}, {cur_y} B) for process {pid}"
                )
            check_range(pid, y, k, l, policy, allow_large, ctx)
            # In compaction, blocks slide sequentially into space vacated by earlier moves in the same tick.
            live[pid] = (k, l, y)

    for t in sorted(by_time.keys()):
        evs = by_time[t]
        frees = [e for e in evs if e[1] == "free"]
        swap_outs = [e for e in evs if e[1] == "swap_out"]
        swap_ins = [e for e in evs if e[1] == "swap_in"]
        moves = [e for e in evs if e[1] == "move"]
        allocs = [e for e in evs if e[1] == "alloc"]

        for ev in frees:
            apply_event(ev)
        for ev in swap_outs:
            apply_event(ev)
        for ev in swap_ins:
            apply_event(ev)

        # Replay moves and allocs cleanly (a move may follow an earlier scan alloc at the same tick).
        remaining_moves = list(moves)
        remaining_allocs = list(allocs)
        while remaining_moves or remaining_allocs:
            progressed = False
            next_moves = []
            for mv in remaining_moves:
                _, _, pid, y, i, j, _, _, _ = mv
                if pid in live and live[pid] == (i, j, y):
                    apply_event(mv)
                    progressed = True
                else:
                    next_moves.append(mv)
            remaining_moves = next_moves

            if remaining_allocs:
                apply_event(remaining_allocs.pop(0))
                progressed = True
            elif not progressed and remaining_moves:
                apply_event(remaining_moves[0])  # Raises descriptive error

        # After all moves & allocations at tick t settle, verify zero overlaps!
        live_items = list(live.items())
        for idx in range(len(live_items)):
            p1, (s1, e1, _) = live_items[idx]
            for jdx in range(idx + 1, len(live_items)):
                p2, (s2, e2, _) = live_items[jdx]
                if not (e1 < s2 or s1 > e2):
                    raise ValueError(
                        f"At time {t}: overlap after tick events between process {p1} ({s1}..{e1}) and process {p2} ({s2}..{e2})"
                    )

    if live:
        raise ValueError(f"Memory not empty at end of log; still live: {live}")
    if swapped:
        raise ValueError(f"Swapped-out list not empty at end of log; still swapped: {swapped}")
    for pid, count in alloc_counts.items():
        if free_counts.get(pid, 0) != count:
            raise ValueError(f"Process {pid} allocated {count} time(s) but freed {free_counts.get(pid, 0)} time(s)")
    if not alloc_counts and free_counts:
        raise ValueError(f"Frees recorded without matching allocations: {free_counts}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate Phase 2 memory.log (and optional bonus.log).")
    parser.add_argument("memory_log", help="Path to memory.log")
    parser.add_argument("policy", help="Memory policy: worst/next/buddy/best or 1/2/3/4")
    parser.add_argument("--bonus", help="Optional path to bonus.log for compaction/swapping runs", default=None)
    parser.add_argument("--allow-large", action="store_true", help="Allow memsize up to 1024 instead of 256")
    args = parser.parse_args()

    pol = POLICY_MAP.get(args.policy.lower())
    if pol is None:
        print(f"Error: unknown policy '{args.policy}' (expected worst, next, buddy, best, or 1..4)", file=sys.stderr)
        return 1

    try:
        validate(args.memory_log, pol, args.bonus, args.allow_large)
    except Exception as exc:
        print(f"[INVALID] {exc}", file=sys.stderr)
        return 1

    extra = f" + {args.bonus}" if args.bonus else ""
    print(f"[VALID] {args.memory_log}{extra} ({pol})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
