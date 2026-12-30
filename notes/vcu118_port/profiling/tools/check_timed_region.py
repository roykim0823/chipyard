#!/usr/bin/env python3
"""Check the timed regions (bench_begin .. bench_end) in a driver binary.

bench_common.h's default (E16) timestamp reads have no "memory" clobber, so
the order of the timed region is not guaranteed by the compiler.  Step 1
checked it by reading the disassembly; this script does the same checks for
every new build.

A timed region, as bench_begin() / bench_end() compile:
  begin:  TIME, rdinstret, rdcycle            (start)
  end:    fence, rdcycle, rdinstret, TIME     (end)
TIME is rdtime on Linux and the CLINT mtime load (ld ... # 200bff8) on
bare-metal.  Checks, per function that contains one:

  B  begin: TIME < rdinstret < rdcycle with no call, RoCC, branch or fence
     in between (no work can be hoisted into the begin sequence).
  E  end: a fence right before the end rdcycle, then rdinstret and TIME with
     no call, RoCC, branch or fence in between (no work sunk out of it).
  P  paths: every path from the begin rdcycle reaches an end fence; no path
     returns, reaches another begin, or reads instret / time on the way.
     Indirect jumps that cannot be followed are reported (WARN).
  W  work: the region contains the calls and RoCC commands listed in the
     report, so the work is inside it.
  H  hook (first_issue_cycles): for each other rdcycle reachable inside the
     region, the number of RoCC commands that can come before it on a path
     from the begin rdcycle (in the same function).  Reported, not judged.

With --golden FILE the per-function summary (no addresses) is compared with
FILE: a difference means the timed region changed and must be reviewed.
--write-golden FILE records the current summary.

  check_timed_region.py BINARY [--golden F | --write-golden F] [--no-time]
                        [--objdump X] [--disasm TXT]
Exit status: 0 ok, 1 check failed or golden mismatch, 2 usage / tool error.
"""
import argparse
import re
import subprocess
import sys

LINE = re.compile(r"^\s*([0-9a-f]+):\t(\S+)(?:\t(.*?))?\s*$")
FUNC = re.compile(r"^([0-9a-f]+) <(.+)>:$")
BRANCHES = {"beq", "bne", "blt", "bge", "bltu", "bgeu", "beqz", "bnez", "blez",
            "bgez", "bltz", "bgtz", "bgt", "ble", "bgtu", "bleu"}
WINDOW = 12  # max instructions between the reads of one begin / end sequence
NEED_TIME = True  # --no-time: builds before E16 have no TIME read
ALLOW_EMPTY = False  # --allow-empty: BENCH_GEMM_NOP builds have no work in the region


class Insn:
    __slots__ = ("addr", "op", "args", "cmt", "kind", "target", "sym")

    def __init__(self, addr, op, args):
        self.addr, self.op = addr, op
        args = args or ""
        self.args, _, self.cmt = args.partition("#")
        self.args = self.args.strip()
        self.target = self.sym = None
        m = re.search(r"\b([0-9a-f]+) <([^>]+)>", self.args)
        if m:
            self.target, self.sym = int(m.group(1), 16), m.group(2)
        self.kind = classify(self)


def classify(i):
    op = i.op
    if op == "rdcycle":
        return "CYCLE"
    if op == "rdinstret":
        return "INSTRET"
    if op == "rdtime" or (op == "ld" and "200bff8" in i.cmt):
        return "TIME"
    if op.startswith("fence") and op != "fence.i":
        return "FENCE"
    if op == ".insn":
        m = re.search(r"0x([0-9a-f]+)", i.args)
        if m and int(m.group(1), 16) & 0x7F == 0x7B:  # custom-3: Gemmini RoCC
            return "ROCC"
    if op == "jal" or (op == "jalr" and not i.args.startswith("zero")):
        return "CALL"
    if op == "ret" or (op == "jr" and i.args == "ra"):
        return "RET"
    if op in ("jr", "jalr"):
        return "IJUMP"
    if op == "j":
        return "JUMP"
    if op in BRANCHES:
        return "BRANCH"
    return "OTHER"


def load(binary, objdump, disasm=None):
    if disasm:
        out = open(disasm).read()
    else:
        out = subprocess.run([objdump, "-d", "--no-show-raw-insn", binary],
                             check=True, capture_output=True, text=True).stdout
    funcs, cur = {}, None
    for ln in out.splitlines():
        m = FUNC.match(ln)
        if m:
            cur = funcs.setdefault(m.group(2), [])
            continue
        m = LINE.match(ln)
        if m and cur is not None:
            cur.append(Insn(int(m.group(1), 16), m.group(2), m.group(3)))
    for f in funcs.values():
        mark_mtime(f)
    return funcs


MTIME = 0x200BFF8
NOWRITE = BRANCHES | {"sd", "sw", "sh", "sb", "fsd", "fsw", "j", "jr", "ret", "fence",
                      ".insn", "nop", "ecall", "ebreak"}


CALLER_SAVED = {"ra", "t0", "t1", "t2", "t3", "t4", "t5", "t6",
                "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7"}


def mark_mtime(f):
    """Bare-metal TIME = a load from the CLINT mtime.  objdump annotates
    `ld a4,-8(a5) # 200bff8` only when the address is formed right there; when
    the compiler keeps it in a register (lui/addi/mv, hoisted out of a loop)
    follow the constant along the control flow: a forward data-flow pass over
    the function, a register keeping its constant only if every path into an
    instruction agrees.  A constant spilled to the stack is not followed (the
    check then fails and asks for a look at the disassembly)."""
    n = len(f)
    if not any(i.op == "lui" for i in f):
        return
    idx_of = {i.addr: k for k, i in enumerate(f)}
    args = [[x.strip() for x in i.args.split(",")] if i.args else [] for i in f]

    def transfer(k, val):
        i, a = f[k], args[k]
        val = dict(val)
        rd = a[0] if a and i.op not in NOWRITE else None
        if i.kind == "CALL":
            for r in CALLER_SAVED:
                val.pop(r, None)
        elif i.op == "lui" and len(a) == 2:
            val[rd] = int(a[1], 0) << 12
        elif i.op in ("addi", "c.addi") and len(a) == 3 and a[1] in val:
            val[rd] = val[a[1]] + int(a[2], 0)
        elif i.op == "mv" and len(a) == 2 and a[1] in val:
            val[rd] = val[a[1]]
        elif rd is not None:
            val.pop(rd, None)
        return val

    def succ(k):
        i = f[k]
        out = []
        if i.kind in ("BRANCH", "JUMP") and i.target in idx_of:
            out.append(idx_of[i.target])
        if i.kind not in ("JUMP", "RET", "IJUMP") and k + 1 < n:
            out.append(k + 1)
        return out

    state = [None] * n  # None = not reached yet
    state[0] = {}
    work = [0]
    while work:
        k = work.pop()
        o = transfer(k, state[k])
        for s in succ(k):
            if state[s] is None:
                new = o
            else:
                new = {r: v for r, v in state[s].items() if o.get(r) == v}
            if new != state[s]:
                state[s] = new
                work.append(s)
    for k, i in enumerate(f):
        a = args[k]
        if i.op == "ld" and len(a) == 2 and state[k] is not None:
            m = re.match(r"(-?\d+)\((\w+)\)", a[1])
            if m and state[k].get(m.group(2), -1) + int(m.group(1)) == MTIME:
                i.kind = "TIME"


# calls that do not return: the compiler places unrelated code right after
# them, so a path must end there (gemmini.h's size checks printf + exit)
NORETURN = {"exit", "_exit", "abort", "__assert_fail", "tohost_exit", "__stack_chk_fail"}


def noreturn(i):
    return i.kind == "CALL" and i.sym is not None and i.sym.split("@")[0] in NORETURN


STOP = {"CALL", "ROCC", "BRANCH", "JUMP", "IJUMP", "RET", "FENCE"}


def find_begin(f, k):
    """f[k] is rdcycle: is it the start read of bench_begin?"""
    seen = []
    for j in range(k - 1, max(-1, k - 1 - WINDOW), -1):
        kd = f[j].kind
        if kd in STOP or kd == "CYCLE":
            return None
        if kd == "INSTRET" and not seen:
            seen.append(j)
            if not NEED_TIME:
                return j
        elif kd == "TIME" and seen:
            return j
        elif kd in ("INSTRET", "TIME"):
            return None
    return None


def find_end(f, k):
    """f[k] is rdcycle: is it the end read of bench_end?"""
    if k == 0 or f[k - 1].kind != "FENCE":
        return None
    got_i = None
    for j in range(k + 1, min(len(f), k + 1 + WINDOW)):
        kd = f[j].kind
        if kd in STOP or kd == "CYCLE":
            return None
        if kd == "INSTRET" and got_i is None:
            got_i = j
            if not NEED_TIME:
                return j
        elif kd == "TIME" and got_i is not None:
            return j
        elif kd in ("INSTRET", "TIME"):
            return None
    return None


def walk(f, start, stops, idx_of):
    """Every instruction index reachable from `start` without passing a stop."""
    seen, todo, out = set(), [start], {"ret": [], "ijump": [], "escape": [], "noreturn": []}
    while todo:
        k = todo.pop()
        while 0 <= k < len(f) and k not in seen and k not in stops:
            seen.add(k)
            i = f[k]
            if i.kind == "RET":
                out["ret"].append(i.addr)
                break
            if i.kind == "IJUMP":
                out["ijump"].append(i.addr)
                break
            if noreturn(i):
                out["noreturn"].append(i.addr)
                break
            if i.kind in ("BRANCH", "JUMP"):
                t = idx_of.get(i.target)
                if t is None:
                    out["escape"].append(i.addr)
                else:
                    todo.append(t)
                if i.kind == "JUMP":
                    break
            k += 1
    return seen, out


def rocc_before(f, start, target, idx_of):
    """Max RoCC count on a path from start to target (bounded DFS, no loops)."""
    best = -1
    stack = [(start, 0, frozenset())]
    steps = 0
    while stack and steps < 200000:
        k, n, vis = stack.pop()
        while 0 <= k < len(f):
            steps += 1
            if k == target:
                best = max(best, n)
                break
            if k in vis:
                break
            vis = vis | {k}
            i = f[k]
            if i.kind == "ROCC":
                n += 1
            if i.kind in ("RET", "IJUMP") or noreturn(i):
                break
            if i.kind in ("BRANCH", "JUMP"):
                t = idx_of.get(i.target)
                if t is not None:
                    stack.append((t, n, vis))
                if i.kind == "JUMP":
                    break
            k += 1
    return best


def check_function(name, f):
    idx_of = {i.addr: k for k, i in enumerate(f)}
    begins, ends = {}, {}
    for k, i in enumerate(f):
        if i.kind == "CYCLE":
            b, e = find_begin(f, k), find_end(f, k)
            if b is not None:
                begins[k] = b
            if e is not None:
                ends[k] = e
    has_reads = any(i.kind in ("INSTRET",) for i in f)
    if not begins and not ends:
        if has_reads:
            return {"fail": [f"{name}: rdinstret without a recognisable begin/end sequence"],
                    "warn": [], "summary": None, "lines": []}
        return None
    fails, warns, lines = [], [], []
    if not begins:
        fails.append(f"{name}: end sequence without a begin sequence")
    if not ends:
        fails.append(f"{name}: begin sequence without an end sequence")
    # the fence run right before each end rdcycle stops the walk
    stops = set()
    for k in ends:
        j = k - 1
        while j >= 0 and f[j].kind == "FENCE":
            stops.add(j)
            j -= 1
    stops |= set(begins)  # reaching another begin = region not closed
    summary = []
    for k in sorted(begins):
        b = f[k]
        seen, out = walk(f, k + 1, stops, idx_of)
        hit_stop = set()
        for s in seen:
            nx = s + 1
            if nx in stops:
                hit_stop.add(nx)
            i = f[s]
            if i.kind in ("BRANCH", "JUMP") and idx_of.get(i.target) in stops:
                hit_stop.add(idx_of[i.target])
        hit_begin = sorted(f[s].addr for s in hit_stop if s in begins)
        hit_end = sorted(f[s].addr for s in hit_stop if s not in begins)
        calls = sorted({f[s].sym or f[s].args for s in seen if f[s].kind == "CALL"})
        nrocc = sum(1 for s in seen if f[s].kind == "ROCC")
        stray = sorted(f"{f[s].addr:x} {f[s].op}" for s in seen if f[s].kind in ("INSTRET", "TIME"))
        aux = sorted(s for s in seen if f[s].kind == "CYCLE")
        tag = f"{name} region @{b.addr:x} (begin TIME @{f[begins[k]].addr:x})"
        lines.append(f"{tag}: {len(seen)} insns reachable, {nrocc} RoCC, "
                     f"{len(calls)} call targets, ends reached {['%x' % a for a in hit_end]}")
        if not hit_end:
            fails.append(f"{tag}: no path reaches an end sequence")
        if hit_begin:
            fails.append(f"{tag}: a path reaches another begin before an end: "
                         f"{['%x' % a for a in hit_begin]}")
        if out["ret"]:
            fails.append(f"{tag}: a path returns before bench_end: {['%x' % a for a in out['ret']]}")
        if out["escape"]:
            fails.append(f"{tag}: a branch leaves the function: {['%x' % a for a in out['escape']]}")
        if out["ijump"]:
            warns.append(f"{tag}: indirect jump(s) not followed: {['%x' % a for a in out['ijump']]}")
        if stray:
            fails.append(f"{tag}: instret/time read inside the region: {stray}")
        if not calls and not nrocc:
            if ALLOW_EMPTY:
                lines.append(f"    empty region allowed (--allow-empty, NOP build)")
            else:
                fails.append(f"{tag}: no call and no RoCC command inside the region")
        lines.append(f"    calls in region: {', '.join(calls) if calls else '-'}")
        if out["noreturn"]:
            lines.append(f"    paths ending in a no-return call (error exits): {len(out['noreturn'])}")
        hook = []
        for a in aux:
            n = rocc_before(f, k + 1, a, idx_of)
            hook.append(n)
            lines.append(f"    other rdcycle @{f[a].addr:x}: up to {n} RoCC before it on a path from begin")
        summary.append({"calls": calls, "rocc": nrocc, "aux_rdcycle": len(aux),
                        "hook_rocc_before": hook, "ends": len(hit_end), "ijump": len(out["ijump"])})
    for k, e in sorted(ends.items()):
        lines.append(f"{name} end @{f[k].addr:x}: fence @{f[k-1].addr:x} -> rdcycle -> "
                     f"rdinstret -> TIME @{f[e].addr:x}")
    return {"fail": fails, "warn": warns, "summary": summary, "lines": lines}


def callee_hooks(funcs, called):
    """For called functions holding a hook rdcycle: RoCC before it from entry."""
    lines, summ = [], {}
    for name in sorted(called):
        f = funcs.get(name)
        if not f:
            continue
        idx_of = {i.addr: k for k, i in enumerate(f)}
        cyc = [k for k, i in enumerate(f) if i.kind == "CYCLE"]
        if not cyc:
            continue
        res = []
        for k in cyc:
            n = rocc_before(f, 0, k, idx_of)
            res.append(n)
            lines.append(f"  {name}: rdcycle @{f[k].addr:x}: up to {n} RoCC before it from entry")
        nr = sum(1 for i in f if i.kind == "ROCC")
        summ[name] = {"rdcycle": len(cyc), "rocc_before": res, "rocc_total": nr}
    return lines, summ


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("binary")
    ap.add_argument("--objdump", default="riscv64-unknown-elf-objdump")
    ap.add_argument("--no-time", action="store_true",
                    help="builds before E16: begin = rdinstret, rdcycle; end = fence, "
                    "rdcycle, rdinstret (no TIME read)")
    ap.add_argument("--disasm", help="read this `objdump -d --no-show-raw-insn` text "
                    "instead of disassembling BINARY (for the checker's own tests)")
    ap.add_argument("--allow-empty", action="store_true",
                    help="a region with no call and no RoCC passes (BENCH_GEMM_NOP builds)")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--golden")
    g.add_argument("--write-golden")
    a = ap.parse_args()
    global NEED_TIME, ALLOW_EMPTY
    NEED_TIME = not a.no_time
    ALLOW_EMPTY = a.allow_empty
    try:
        funcs = load(a.binary, a.objdump, a.disasm)
    except (OSError, subprocess.CalledProcessError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    fails, warns, summary, called = [], [], {}, set()
    print(f"# {a.binary}")
    for name, f in funcs.items():
        r = check_function(name, f)
        if r is None:
            continue
        fails += r["fail"]
        warns += r["warn"]
        for ln in r["lines"]:
            print(ln)
        if r["summary"] is not None:
            summary[name] = r["summary"]
            for s in r["summary"]:
                called |= set(s["calls"])
    hl, hs = callee_hooks(funcs, called)
    if hl:
        print("called functions with their own rdcycle (first-issue hook):")
        for ln in hl:
            print(ln)
    if not summary and not fails:
        if any(i.kind in ("INSTRET", "CYCLE") for f in funcs.values() for i in f):
            fails.append("no timed region found")
        else:
            warns.append("no rdcycle / rdinstret in this binary: the driver has nothing "
                         "to time in this build (empty table?)")
    gold = {"regions": summary, "callee_hooks": hs}
    text = "\n".join(f"{k}: {v}" for k, v in sorted(gold["regions"].items())) + "\n" + \
           "\n".join(f"hook {k}: {v}" for k, v in sorted(gold["callee_hooks"].items())) + "\n"
    if a.write_golden:
        open(a.write_golden, "w").write(text)
        print(f"wrote {a.write_golden}")
    elif a.golden:
        want = open(a.golden).read()
        if want != text:
            fails.append(f"summary differs from golden {a.golden}")
            import difflib
            for d in difflib.unified_diff(want.splitlines(), text.splitlines(),
                                          "golden", "this build", lineterm=""):
                print("  " + d)
        else:
            print(f"summary matches golden {a.golden}")
    for w in warns:
        print("WARN " + w)
    for x in fails:
        print("FAIL " + x)
    print("RESULT " + ("FAIL" if fails else "ok"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
