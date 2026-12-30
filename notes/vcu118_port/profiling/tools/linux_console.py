#!/usr/bin/env python3
"""linux_console.py - drive the VCU118 Linux console over the USB-UART.

Run the profiling drivers on the dual-boot Linux (SD image) without
rewriting the SD card: binaries go over the console as gzip+base64 (uudecode on the board), commands
run in the board's shell, and their output is saved to a log that
bench_csv.py can read.

  T="python3 notes/vcu118_port/profiling/tools/linux_console.py --tty /dev/ttyUSB1"
  $T wait-login                    # after uart_tsi.py --boot-linux
  $T push prof-build/e1/gemm_bench-linux /root/bench/gemm_bench-linux
  $T run "/root/bench/gemm_bench-linux" --log logs/p4_e1_gemm_linux.log
  $T run "uname -a"                # any shell command
  $T run "BENCH_GROUPS=0,1 BENCH_REPS=21 /root/bench/gemm_bench-linux" --log ...
  $T interrupt                     # send Ctrl-C to a stuck command

`run` buffers the command's output in /tmp on the board and sends it when
the command ends (--live streams it instead): console output during a run
means UART interrupts inside the timed windows.

Every subcommand first makes sure it talks to a logged-in shell (logs in as
root/fpga if it sees a login prompt) and sets a known prompt, so separate
invocations can follow each other.  Commands end with an rc marker; the exit
code of `run` is the command's exit code on the board.

Console: 115200 baud once the kernel console is up (see notes/vcu118_port/README.md
2.2).  No flow control, so `push` sends short lines and waits for the shell
after each one, then checks sha256 on the board.

Exit codes: 0 ok (run: the command's rc), 2 port/timeout/protocol error,
3 hash mismatch after push.
"""
import argparse, base64, gzip, hashlib, os, re, sys, time

import serial

PROMPT = "@@LC@@# "
PROMPT_RE = re.compile(r"@@LC@@# $")
RC_RE = re.compile(r"@@RC=(\d+)@@")
LOGIN_RE = re.compile(r"login:\s*$")
PASS_RE = re.compile(r"[Pp]assword:\s*$")


class Console:
    def __init__(self, tty, baud, verbose=False):
        self.s = serial.Serial(tty, baud, timeout=0.1)
        self.buf = ""
        self.verbose = verbose

    def _read(self):
        d = self.s.read(4096)
        if d:
            t = d.decode("utf-8", "replace").replace("\r", "")
            if self.verbose:
                sys.stderr.write(t)
                sys.stderr.flush()
            self.buf += t
        return bool(d)

    def expect(self, regexes, timeout, sink=None):
        """Wait until one of regexes matches the buffered text.  Returns
        (index, match).  Text before the match goes to sink (a callable) line
        by line if given."""
        end = time.time() + timeout
        while True:
            for i, r in enumerate(regexes):
                m = r.search(self.buf)
                if m:
                    before, self.buf = self.buf[:m.start()], self.buf[m.end():]
                    if sink:
                        sink(before, final=True)
                    return i, m
            if sink and "\n" in self.buf:
                # Flush whole lines that cannot contain a marker any more.
                head, _, tail = self.buf.rpartition("\n")
                sink(head + "\n", final=False)
                self.buf = tail
            if time.time() > end:
                raise TimeoutError(f"timeout; last output: {self.buf[-200:]!r}")
            self._read()

    def send(self, text):
        self.s.write(text.encode())
        self.s.flush()

    def drain(self, quiet=0.3):
        t = time.time()
        while time.time() - t < quiet:
            if self._read():
                t = time.time()
        self.buf = ""

    def ensure_shell(self, timeout=20):
        """Get to a logged-in shell with our prompt and echo off."""
        self.drain(0.2)
        for _ in range(4):
            self.send("\n")
            i, _ = self.expect([PROMPT_RE, LOGIN_RE, PASS_RE, re.compile(r"[#$] $")], timeout)
            if i == 1:
                self.send("root\n")
                self.expect([PASS_RE], timeout)
                self.send("fpga\n")
                self.expect([re.compile(r"[#$] $")], timeout)
            elif i == 2:
                self.send("fpga\n")
                self.expect([re.compile(r"[#$] $")], timeout)
            elif i == 0:
                break
            # plain prompt: set ours
            self.send(f"stty -echo; PS1='{PROMPT}'; export PS1\n")
            self.expect([PROMPT_RE], timeout)
            break
        self.drain(0.2)

    def sh(self, cmd, timeout=60, sink=None):
        """Run one command, return (rc, output)."""
        out = []

        def collect(text, final):
            out.append(text)
            if sink:
                sink(text, final)

        self.send(f"{cmd}; echo \"@@RC=$?@@\"\n")
        _, m = self.expect([RC_RE], timeout, sink=collect)
        self.expect([PROMPT_RE], 10)
        return int(m.group(1)), "".join(out)


def cmd_wait_login(c, a):
    print(f"waiting up to {a.timeout:.0f} s for the login prompt ...", flush=True)
    end = time.time() + a.timeout
    while time.time() < end:
        c._read()
        if LOGIN_RE.search(c.buf) or PROMPT_RE.search(c.buf) or re.search(r"[#$] $", c.buf):
            break
        if len(c.buf) > 1 << 16:
            c.buf = c.buf[-4096:]
    else:
        print("no login prompt", file=sys.stderr)
        return 2
    c.ensure_shell()
    rc, out = c.sh("uname -a; cat /proc/cpuinfo | grep -m1 isa; free -m | head -2")
    print(out.strip())
    return 0


def cmd_push(c, a):
    raw = open(a.local, "rb").read()
    digest = hashlib.sha256(raw).hexdigest()
    b64 = base64.b64encode(gzip.compress(raw, 9)).decode()
    remote = a.remote or "/root/bench/" + os.path.basename(a.local)
    tmp = remote + ".b64"
    c.ensure_shell()
    c.sh(f"mkdir -p '{os.path.dirname(remote)}' && rm -f '{tmp}'")
    # busybox here has no base64 applet; uudecode reads the base64 form
    # ("begin-base64 ... ====").  Send 76-char lines, several per command.
    lines = ["begin-base64 644 -"] + [b64[i:i + 76] for i in range(0, len(b64), 76)] + ["===="]
    per = max(1, a.line // 77)
    t0 = time.time()
    for i in range(0, len(lines), per):
        part = " ".join(f"'{l}'" for l in lines[i:i + per])
        rc, _ = c.sh(f"printf '%s\\n' {part} >> '{tmp}'", timeout=20)
        if rc:
            print("write failed on the board", file=sys.stderr)
            return 2
        done = min(i + per, len(lines))
        if (i // per) % 20 == 0 or done == len(lines):
            print(f"\r  {done}/{len(lines)} lines  {time.time()-t0:.0f} s", end="", flush=True)
    print()
    rc, out = c.sh(f"uudecode -o - '{tmp}' | gunzip > '{remote}' && chmod +x '{remote}' && rm -f '{tmp}' && sha256sum '{remote}'", timeout=60)
    got = out.split()[0] if out.split() else ""
    if rc or got != digest:
        print(f"hash mismatch: board {out.strip()[:120] or '?'} host {digest}", file=sys.stderr)
        return 3
    print(f"pushed {a.local} -> {remote}  ({len(raw)} B, sha256 ok)")
    return 0


def cmd_run(c, a):
    c.ensure_shell()
    f = open(a.log, "w") if a.log else None
    if f:
        f.write(f"# linux_console.py run: {a.command}\n# start {time.strftime('%Y-%m-%d %H:%M:%S')}\n")

    def sink(text, final):
        if not text:
            return
        sys.stdout.write(text)
        sys.stdout.flush()
        if f:
            f.write(text)
            f.flush()

    t0 = time.time()
    if a.live:
        cmd = a.command
    else:
        # Default: keep the console quiet while the command runs (UART TX
        # interrupts would land inside later timed windows), then send the
        # whole output at once.
        out = "/tmp/lc_run.out"
        cmd = f"( {a.command} ) > {out} 2>&1; lc_rc=$?; cat {out}; rm -f {out}; (exit $lc_rc)"
    rc, _ = c.sh(cmd, timeout=a.timeout, sink=sink)
    msg = f"\n  elapsed {time.time()-t0:.1f} s\n  exit code {rc}\n"
    sys.stdout.write(msg)
    if f:
        f.write(msg)
        f.close()
    return rc


def cmd_interrupt(c, a):
    c.send("\x03")
    time.sleep(0.5)
    c.ensure_shell()
    print("shell ready")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tty", default="/dev/ttyUSB1")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("-v", "--verbose", action="store_true", help="copy everything the board sends to stderr")
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("wait-login"); p.add_argument("--timeout", type=float, default=900)
    p = sp.add_parser("push"); p.add_argument("local"); p.add_argument("remote", nargs="?")
    p.add_argument("--line", type=int, default=768, help="base64 chars per shell line")
    p = sp.add_parser("run"); p.add_argument("command"); p.add_argument("--log")
    p.add_argument("--timeout", type=float, default=3600)
    p.add_argument("--live", action="store_true",
                   help="stream output while the command runs (default: buffer it in /tmp on the board)")
    sp.add_parser("interrupt")
    a = ap.parse_args()
    try:
        c = Console(a.tty, a.baud, a.verbose)
        return {"wait-login": cmd_wait_login, "push": cmd_push, "run": cmd_run,
                "interrupt": cmd_interrupt}[a.cmd](c, a)
    except (serial.SerialException, TimeoutError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
