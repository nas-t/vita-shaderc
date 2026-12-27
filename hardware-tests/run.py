#!/usr/bin/env python3
"""Sends a job file to the test app on the Vita and fetches the results.

  run.py JOBS RESULTS [--picture FILE.jpg]
  run.py --unlock

A program that hangs the GPU takes the whole console down, and somebody has to
restart it by hand. After a lost connection, a new crash file or a run without
progress this script therefore refuses every further run until --unlock. Use
that only when the owner of the console has agreed.

With VitaDbg (branch gpu-debugging, firmware 3.60) the console survives such a
program: set VITADBG to its folder and VITASDK to an SDK with GDB. Then the app
runs under its debugger, which restarts the GPU. The script ends with 4 and
prints the report, and the next run is allowed.

Needs vitacompanion on the Vita (FTP on port 1337, commands on port 1338) and
its address in the environment variable VITA_HOST. Standard library only.
"""
import contextlib
import ftplib
import io
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

APP, FOLDER, SHOTS = "VSCT00001", "ux0:/data/vsc", "ux0:/picture/SCREENSHOT"
HOST = os.environ.get("VITA_HOST") or sys.exit("Set VITA_HOST to the address of the Vita.")

LOCK = os.path.join(tempfile.gettempdir(), "vsc-vita-stopped.txt")


@contextlib.contextmanager
def connect():
    f = ftplib.FTP()
    f.connect(HOST, 1337, timeout=20)
    f.login()
    try:
        yield f
    finally:
        f.close()


def read(path):
    data = io.BytesIO()
    with connect() as f:
        try:
            f.retrbinary(f"RETR /{path}", data.write)
        except ftplib.error_perm:
            return None
    return data.getvalue()


def write(path, data):
    with connect() as f:
        f.storbinary(f"STOR /{path}", io.BytesIO(data))


def delete(path):
    with connect() as f, contextlib.suppress(ftplib.error_perm):
        f.delete(f"/{path}")


def command(line):
    with socket.create_connection((HOST, 1338), timeout=20) as s:
        s.sendall(line.encode() + b"\n")
        return s.recv(4096).decode("utf-8", "replace").strip()


def names(f, path):
    lines = []
    with contextlib.suppress(ftplib.error_perm):
        f.retrlines(f"LIST /{path}", lines.append)
    return [x.split(None, 8)[8] for x in lines if len(x.split(None, 8)) == 9]


def pictures():
    with connect() as f:
        return {f"{SHOTS}/{d}/{n}" for d in names(f, SHOTS) if re.fullmatch(r"[\w-]+", d) for n in names(f, f"{SHOTS}/{d}")}


def picture(path):
    old = pictures()
    command("screenshot")
    for _ in range(20):
        time.sleep(0.5)
        for p in pictures() - old:
            data = read(p) or b""
            if data.endswith(b"\xff\xd9"):  # completely written
                delete(p)
                with open(path, "wb") as f:
                    f.write(data)
                return
    print("no screenshot")


def crashes():
    with connect() as f:
        return {n for n in names(f, "ux0:/data") if "GPUCRASH" in n}


def stop(reason):
    with open(LOCK, "w", encoding="utf-8") as f:
        f.write(reason)
    print("STOPPED:", reason)
    return 3


class Guard:
    """VitaDbg around the running app: a crash of the GPU ends only the app."""

    def __init__(self):
        self.programs = []
        self.log = os.path.join(tempfile.gettempdir(), "vsc-vitadbg.txt")
        gdb = shutil.which("arm-vita-eabi-gdb", path=os.path.join(os.environ["VITASDK"], "bin"))
        if not gdb:
            raise RuntimeError("no arm-vita-eabi-gdb in VITASDK")
        server = os.path.join(os.environ["VITADBG"], "tools", "vdb_gdb.py")
        self.out = open(self.log, "w", encoding="utf-8")
        self.start([sys.executable, "-u", "-X", "utf8", server, HOST, APP, "--port", "3391", "--start-agent", "--keep-gpu"])
        self.wait("target remote", 40)
        self.start([gdb, "-nx", "-batch", "-ex", "set confirm off", "-ex", "target remote 127.0.0.1:3391", "-ex", "echo CONNECTED\\n", "-ex", "continue"])
        self.wait("CONNECTED", 20)
        time.sleep(2)
        if not self.alive():
            raise RuntimeError("the debugger has ended")

    def start(self, line):
        self.programs.append(subprocess.Popen(line, stdin=subprocess.DEVNULL, stdout=self.out, stderr=subprocess.STDOUT))

    def text(self):
        with open(self.log, encoding="utf-8", errors="replace") as f:
            return f.read()

    def alive(self):
        return all(p.poll() is None for p in self.programs)

    def wait(self, what, seconds):
        for _ in range(seconds * 4):
            if what in self.text():
                return
            if not self.alive():
                break
            time.sleep(0.25)
        raise RuntimeError("the debugger does not start:\n" + self.text())

    def end(self):
        for p in reversed(self.programs):
            with contextlib.suppress(subprocess.TimeoutExpired):
                p.wait(5)
            if p.poll() is None:
                p.kill()
        self.out.close()


def main():
    if sys.argv[1:] == ["--unlock"]:
        with contextlib.suppress(FileNotFoundError):
            os.remove(LOCK)
        return 0
    if os.path.exists(LOCK):
        with open(LOCK, encoding="utf-8") as f:
            print("Not started, an earlier run stopped:", f.read())
        return 3
    if not os.path.exists(sys.argv[1]):
        sys.exit(f"{sys.argv[1]} does not exist")
    try:
        return run()
    except OSError as e:
        return stop(f"no connection to the Vita ({e})")


def watch(guard):
    last, still, lost = None, 0, 0
    while True:
        time.sleep(1)
        try:
            if read(f"{FOLDER}/done"):
                return 0
            now, lost = read(f"{FOLDER}/progress.txt"), 0
        except OSError:
            now, lost = last, lost + 1
        still = 0 if now != last else still + 1
        last = now
        at = (last or b"nothing started").decode().strip()
        if guard and ("CRASH:" in guard.text() or not guard.alive()):
            time.sleep(8)  # the report and the restart of the GPU
            text = guard.text()
            print(text)
            if "The GPU has been restarted" not in text:
                return stop(f"crash without a restart of the GPU at: {at}")
            print("GPU CRASH, the console stays on, at:", at)
            return 4
        if lost == 2:
            return stop(f"connection lost at: {at}")
        if still == 12:
            return stop(f"no progress at: {at}")


def run():
    jobs, results = sys.argv[1:3]
    known = crashes()
    shot = sys.argv[4] if len(sys.argv) > 4 else None
    command("screen on")
    command(f"quit {APP}")
    time.sleep(1)
    with connect() as f, contextlib.suppress(ftplib.error_perm):
        f.mkd(f"/{FOLDER}")
    for n in ("done", "go", "results.bin", "progress.txt", "log.txt"):
        delete(f"{FOLDER}/{n}")
    with open(jobs, "rb") as f:
        write(f"{FOLDER}/jobs.bin", f.read())
    guarded = "VITADBG" in os.environ
    if not guarded:
        write(f"{FOLDER}/go", b"")
    print(command(f"launch {APP}"))
    guard = None
    if guarded:
        # The app waits for the file "go", so nothing is drawn without protection.
        for _ in range(20):
            time.sleep(0.5)
            if b"ready" in (read(f"{FOLDER}/log.txt") or b""):
                break
        try:
            guard = Guard()
        except RuntimeError as e:
            command(f"quit {APP}")
            print("Not started:", e)
            return 2
        write(f"{FOLDER}/go", b"")
    try:
        code = watch(guard)
        if not code and shot:
            picture(shot)
    finally:
        command(f"quit {APP}")
        if guard:
            guard.end()
    if code:
        return code
    if crashes() - known:
        return stop("the Vita has written a new crash file")
    print((read(f"{FOLDER}/log.txt") or b"").decode())
    with open(results, "wb") as f:
        f.write(read(f"{FOLDER}/results.bin") or b"")
    return 0


if __name__ == "__main__":
    sys.exit(main())
