"""Capture a REAL scrcpy-server 3.3.4 video socket byte stream into a fixture file.

Usage (from the repo root):
    python tools/capture_fixture.py --serial 192.168.1.190:5555 \
        --codec h264 --out tests/fixtures/scrcpy-3.3.4-h264-480p.bin \
        --handshake-out tests/fixtures/scrcpy-3.3.4-handshake.bin \
        --rotate --pre 4 --mid 4 --post 1 --bitrate 1000000
    python tools/capture_fixture.py --codec h265 --pre 3 --out tests/fixtures/scrcpy-3.3.4-h265-480p.bin

What it does (forward tunnel, the mode that works over `adb connect`):
  push jar -> adb forward tcp:27183 localabstract:scrcpy_<scid> -> start the server
  via `adb shell app_process` -> connect (retry until the dummy byte 0x00 arrives =
  VIDEO socket) -> second connection = CONTROL socket (kept open, idle) -> record
  everything after the dummy byte to --out.  With --rotate it sends ROTATE_DEVICE
  (0x0B) on the control socket after --pre seconds, records --mid more seconds,
  sends ROTATE_DEVICE again to restore, records --post more seconds, then tears down
  and removes the forward.  The server log goes to <out>.server.log.

It never calls kill-server/start-server and changes no device settings.
"""
import argparse
import os
import random
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
# The SDK downloads as the build finds them (cmake/FindFFmpeg.cmake): <repo>/third_party, else
# $SCRCPY_PRO_THIRD_PARTY (a git worktree has no third_party/ of its own); adb for this OS.
THIRD_PARTY = os.path.join(ROOT, "third_party")
if not os.path.isdir(os.path.join(THIRD_PARTY, "scrcpy-server")) and os.environ.get("SCRCPY_PRO_THIRD_PARTY"):
    THIRD_PARTY = os.environ["SCRCPY_PRO_THIRD_PARTY"]
_TOOLS = {"win32": ("platform-tools-windows", "adb.exe"), "darwin": ("platform-tools-darwin", "adb")}
ADB = os.path.join(THIRD_PARTY, *_TOOLS.get(sys.platform, ("platform-tools-linux", "adb")))
JAR = os.path.join(THIRD_PARTY, "scrcpy-server", "scrcpy-server-v3.3.4")
PORT = 27183
ROTATE_DEVICE = b"\x0b"


def adb(serial, *args, check=True):
    cmd = [ADB, "-s", serial] + list(args)
    r = subprocess.run(cmd, capture_output=True, text=True,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if check and r.returncode != 0:
        raise RuntimeError("adb failed: %s\n%s%s" % (cmd, r.stdout, r.stderr))
    return r


def record(sock, buf, seconds):
    """Read from sock into buf for `seconds` seconds."""
    end = time.time() + seconds
    while True:
        left = end - time.time()
        if left <= 0:
            return True
        sock.settimeout(left)
        try:
            d = sock.recv(65536)
        except socket.timeout:
            return True
        if not d:
            return False
        buf.extend(d)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="192.168.1.190:5555")
    ap.add_argument("--codec", default="h264", choices=["h264", "h265", "av1"])
    ap.add_argument("--out", required=True)
    ap.add_argument("--handshake-out")
    ap.add_argument("--rotate", action="store_true")
    ap.add_argument("--pre", type=float, default=4.0)
    ap.add_argument("--mid", type=float, default=4.0)
    ap.add_argument("--post", type=float, default=1.0)
    ap.add_argument("--bitrate", type=int, default=1000000)
    ap.add_argument("--max-size", type=int, default=480)
    ap.add_argument("--max-fps", type=int, default=30)
    a = ap.parse_args()

    serial = a.serial
    scid = "%08x" % random.getrandbits(31)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    log_path = a.out + ".server.log"

    adb(serial, "push", JAR, "/data/local/tmp/scrcpy-server.jar")
    adb(serial, "forward", "tcp:%d" % PORT, "localabstract:scrcpy_" + scid)
    logf = open(log_path, "wb")
    srv = subprocess.Popen(
        [ADB, "-s", serial, "shell",
         "CLASSPATH=/data/local/tmp/scrcpy-server.jar", "app_process", "/",
         "com.genymobile.scrcpy.Server", "3.3.4", "scid=" + scid, "log_level=info",
         "audio=false", "tunnel_forward=true", "max_size=%d" % a.max_size,
         "video_bit_rate=%d" % a.bitrate, "max_fps=%d" % a.max_fps,
         "video_codec=" + a.codec, "control=true"],
        stdout=logf, stderr=subprocess.STDOUT,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

    vsock = csock = None
    buf = bytearray()
    dummy = b""
    try:
        for _ in range(100):
            s = socket.socket()
            try:
                s.settimeout(2.0)
                s.connect(("127.0.0.1", PORT))
                d = s.recv(1)
                if d:
                    vsock, dummy = s, d
                    break
            except OSError:
                pass
            s.close()
            if srv.poll() is not None:
                break
            time.sleep(0.1)
        if vsock is None:
            raise RuntimeError("no video socket (server exited=%s); see %s" % (srv.poll(), log_path))
        vsock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        csock = socket.socket()
        csock.connect(("127.0.0.1", PORT))
        csock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        t0 = time.time()
        alive = record(vsock, buf, a.pre)
        marks = [("rotate1_sent", len(buf), time.time() - t0)]
        if a.rotate and alive:
            csock.sendall(ROTATE_DEVICE)
            alive = record(vsock, buf, a.mid)
            marks.append(("rotate2_sent", len(buf), time.time() - t0))
            if alive:
                csock.sendall(ROTATE_DEVICE)
                alive = record(vsock, buf, a.post)
        print("stream alive at end:", alive, "marks (name, byte offset, t):", marks)
    finally:
        for s in (csock, vsock):
            if s:
                try:
                    s.close()
                except OSError:
                    pass
        try:
            srv.wait(timeout=2)
        except subprocess.TimeoutExpired:
            srv.kill()
        logf.close()
        adb(serial, "forward", "--remove", "tcp:%d" % PORT, check=False)

    with open(a.out, "wb") as f:
        f.write(buf)
    if a.handshake_out:
        with open(a.handshake_out, "wb") as f:
            f.write(dummy + bytes(buf[:76]))
    print("wrote", a.out, len(buf), "bytes; scid", scid)


if __name__ == "__main__":
    sys.exit(main())
