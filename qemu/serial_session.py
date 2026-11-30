#!/usr/bin/env python3
"""Run a scripted session on the QNX 8.0 QSTI serial console (no SSH needed).

  qemu/serial_session.py <QSTI_DIR> <commands.txt> <transcript.jsonl>

Boots the image with qemu/run_qnx_ecat.sh, logs in on the serial console as
root (QSTI default root/root), sends each line of commands.txt and waits for the
shell prompt again. '#timeout N' sets the per-command timeout, '#wait N' just
waits. Everything the guest prints is logged with a timestamp to
transcript.jsonl ({"t": seconds, "d": text}; commands as {"t", "in"}), so a
session can be replayed exactly. QEMU is stopped at the end.
"""
import json, os, re, select, signal, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
PROMPT = re.compile(rb"(^|\n)[^\n]{0,40}# $")

qsti, cmd_path, out_path = sys.argv[1], sys.argv[2], sys.argv[3]
env = dict(os.environ, SMP=os.environ.get("SMP", "4"), MEM=os.environ.get("MEM", "4G"))
p = subprocess.Popen([os.path.join(HERE, "run_qnx_ecat.sh"), qsti], stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, start_new_session=True)
t0 = time.time()
log = open(out_path, "w")
buf = b""


def pump(timeout):
    global buf
    r, _, _ = select.select([p.stdout], [], [], timeout)
    if not r:
        return False
    d = os.read(p.stdout.fileno(), 65536)
    if not d:
        raise EOFError("qemu exited")
    buf += d
    txt = d.decode("utf-8", "replace")
    log.write(json.dumps({"t": round(time.time() - t0, 3), "d": txt}) + "\n"); log.flush()
    sys.stdout.write(txt); sys.stdout.flush()
    return True


def wait_prompt(timeout):
    global buf
    end = time.time() + timeout
    while time.time() < end:
        pump(0.5)
        if PROMPT.search(buf[-200:]):
            buf = b""
            return True
    return False


def send(line):
    log.write(json.dumps({"t": round(time.time() - t0, 3), "in": line}) + "\n"); log.flush()
    p.stdin.write(line.encode() + b"\r"); p.stdin.flush()


try:
    # boot: wait until post_startup is finished, then log in on the serial getty
    # as root (QSTI default root/root). Expect each step explicitly.
    def expect(pat, timeout):
        global buf
        end = time.time() + timeout
        while time.time() < end:
            pump(0.5)
            if pat in buf:
                buf = b""
                return True
        return False

    if not expect(b"Process count:", 300):
        raise SystemExit("boot did not finish")
    time.sleep(3)
    logged = False
    for _ in range(5):
        buf = b""
        p.stdin.write(b"\r"); p.stdin.flush()
        if not expect(b"login:", 10):
            continue
        p.stdin.write(b"root\r"); p.stdin.flush()
        if not expect(b"assword", 10):
            continue
        p.stdin.write(b"root\r"); p.stdin.flush()
        if wait_prompt(20):
            logged = True
            break
    if not logged:
        raise SystemExit("serial login failed")
    tmo = 120
    for line in open(cmd_path):
        line = line.rstrip("\n")
        if not line.strip():
            continue
        if line.startswith("#wait "):
            end = time.time() + float(line.split()[1])
            while time.time() < end:
                pump(0.5)
            continue
        if line.startswith("#timeout "):
            tmo = float(line.split()[1]); continue
        send(line)
        if not wait_prompt(tmo):
            print("\n[drive] timeout on: " + line, file=sys.stderr)
    # (QNX "shutdown" reboots; just stop QEMU from the host instead)
finally:
    if p.poll() is None:
        os.killpg(p.pid, signal.SIGTERM)
        time.sleep(2)
        if p.poll() is None:
            os.killpg(p.pid, signal.SIGKILL)
    log.close()
    print("\n[drive] done, qemu rc=%s, %.0fs" % (p.poll(), time.time() - t0))
