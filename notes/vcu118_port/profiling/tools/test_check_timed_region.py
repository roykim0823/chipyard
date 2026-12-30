#!/usr/bin/env python3
"""Self-test of check_timed_region.py: it must pass the smoke-table gemm_bench binary
and fail each kind of broken timed region.

The broken cases are made by editing its disassembly text (the compiler
cannot be made to produce them on demand), one change at a time:
  hoist    a call between begin's rdinstret and rdcycle  (work before start)
  sink     a call between end's rdinstret and TIME       (work after end)
  nofence  the fence right before the end rdcycle removed
  ret      a return right after the begin rdcycle        (path skips the end)
  stray    an rdinstret inside the region
  nowork   every call and RoCC inside the region removed
  hook     a RoCC command before the first-issue hook rdcycle (golden mismatch)

  source env.sh; test_check_timed_region.py [prof-build/smoke/gemm_bench-linux]
  (build it first: make -C notes/vcu118_port/profiling/bench TABLE=smoke)
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHK = os.path.join(HERE, "check_timed_region.py")
CY = os.path.abspath(os.path.join(HERE, "../../../.."))
BIN = sys.argv[1] if len(sys.argv) > 1 else os.path.join(CY, "prof-build/smoke/gemm_bench-linux")
GOLD = os.path.join(HERE, "golden", "smoke_gemm_bench-linux.txt")
OBJDUMP = "riscv64-unknown-elf-objdump"

text = subprocess.run([OBJDUMP, "-d", "--no-show-raw-insn", BIN], check=True,
                      capture_output=True, text=True).stdout
lines = text.splitlines()


def func_range(name):
    s = next(k for k, l in enumerate(lines) if l.endswith(f"<{name}>:"))
    e = next((k for k in range(s + 1, len(lines)) if re.match(r"^[0-9a-f]+ <", lines[k])),
             len(lines))
    return s, e


def op(k):
    p = lines[k].split("\t")
    return p[1] if len(p) > 1 else ""


def put(ls, k, insn):
    addr = ls[k].split("\t")[0]
    ls[k] = f"{addr}\t{insn}"


gs, ge = func_range("gemm_run")
cyc = [k for k in range(gs, ge) if op(k) == "rdcycle"]
ins = [k for k in range(gs, ge) if op(k) == "rdinstret"]
b_cyc = next(k for k in cyc if any(j in ins for j in range(k - 3, k)))
b_ins = max(j for j in ins if j < b_cyc)
e_cyc = next(k for k in cyc if op(k - 1).startswith("fence"))
e_ins = min(j for j in ins if j > e_cyc)
e_time = next(k for k in range(e_ins + 1, ge) if op(k) == "rdtime" or "200bff8" in lines[k])
ts, te = func_range("tiled_matmul.constprop.0")
hook = next(k for k in range(ts, te) if op(k) == "rdcycle")
CALL = "jal\t119e2 <tiled_matmul.constprop.0>"


def mutate(kind):
    ls = list(lines)
    if kind == "hoist":
        put(ls, b_ins + 1, CALL)
    elif kind == "sink":
        put(ls, e_ins + 1 if e_ins + 1 < e_time else e_time - 1, CALL)
    elif kind == "nofence":
        put(ls, e_cyc - 1, "nop")
    elif kind == "ret":
        put(ls, b_cyc + 1, "ret")
    elif kind == "stray":
        put(ls, b_cyc + 2, "rdinstret\ta0")
    elif kind == "nowork":  # every call / RoCC of gemm_run after the begin sequence
        for k in range(b_cyc + 1, ge):
            if op(k) in ("jal", "jalr", ".insn"):
                put(ls, k, "nop")
    elif kind == "hook":
        put(ls, ts + 2, ".insn\t4, 0x0000307b")
    return "\n".join(ls) + "\n"


def run(disasm_text, golden=True):
    with tempfile.NamedTemporaryFile("w", suffix=".dis", delete=False) as t:
        t.write(disasm_text)
    try:
        r = subprocess.run([sys.executable, CHK, BIN, "--disasm", t.name] +
                           (["--golden", GOLD] if golden else []),
                           capture_output=True, text=True)
    finally:
        os.unlink(t.name)
    fails = [l for l in r.stdout.splitlines() if l.startswith("FAIL")]
    return r.returncode, fails


bad = 0
rc, fails = run(text)
print(f"{'baseline':8s} exit={rc} {'ok' if rc == 0 else 'UNEXPECTED FAIL'}")
for f in fails:
    print("         " + f)
bad += rc != 0
# with the golden summary every case must fail; without it (a new driver or
# table that has no golden yet) all but `hook` must fail on the structure alone
for kind in ("hoist", "sink", "nofence", "ret", "stray", "nowork", "hook"):
    m = mutate(kind)
    rc, fails = run(m)
    rc2, fails2 = run(m, golden=False)
    good = rc == 1 and fails
    good2 = (rc2 == 1 and fails2) if kind != "hook" else rc2 == 0
    bad += not (good and good2)
    print(f"{kind:8s} golden: {'caught' if good else 'NOT CAUGHT'}   "
          f"structure only: {'caught' if rc2 else 'passes'}"
          f"{'' if good2 else '  (UNEXPECTED)'}")
    for f in (fails2 or fails)[:2]:
        print("         " + f)
print("RESULT " + ("ok" if not bad else f"{bad} unexpected"))
sys.exit(1 if bad else 0)
