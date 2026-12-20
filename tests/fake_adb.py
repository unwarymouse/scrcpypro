"""Canned `adb` for tests: python fake_adb.py <adb args...>

Scenario via env FAKE_ADB_SCENARIO (default "basic"; several combine with commas, e.g. "noreverse,nowlan"):
  basic        everything succeeds
  usb          `devices -l` lists the Pixel over USB only (like FAKE_ADB_DEVICES=usb)
  nowlan       no Wi-Fi: `shell ip -f inet addr show wlan0` fails like a device without wlan0,
               `shell ip route` prints nothing
  offline      `connect X` sleeps 10 s, then prints "failed to connect to X" (exercises client timeouts)
  noreverse    `reverse ...` exits 1 (forces the forward-tunnel fallback)
  pushfail     `push ...` prints "adb: error: failed to copy" and exits 1
  servercrash  `shell CLASSPATH=... app_process ...` prints "[server] ERROR: boom" and exits 1
  slowtunnel   `reverse X Y` / `forward X Y` (not --remove) take 1 s, then succeed
  connectfail  `connect X` prints "failed to connect to 'X': Connection refused" at once, exit 1
  slowscreencap  `exec-out screencap -p` sleeps 10 s first (exercises reaping a running screencap)
  multidisplay   `exec-out screencap -p` prints a warning line before the image (foldables)
  cutscreencap   `exec-out screencap -p` ends midway, with exit code 0

`pair <ip:port> <code>` (any scenario): "Successfully paired to <ip:port> [guid=...]"; code 000000
prints "Failed: Wrong password or connection was dropped." and exits 1 (like the real adb).

Env FAKE_ADB_LOG=<file>: append one line per invocation (the args joined by spaces); the append is
locked, so concurrent fake adbs never lose each other's lines.
Env FAKE_ADB_DEVICES=usb|both|two|mdns: `devices -l` lists the Pixel over USB only, over Wi-Fi and USB,
or the Pixel and a second phone (a Pixel 7, hw serial 37011FDJH000A7) both over Wi-Fi, or the Pixel
under the mDNS serial adb gives a paired phone it connected by itself; `-s <serial>
shell getprop ...` answers for the device the serial names.
Env FAKE_ADB_FORWARD_BUSY=<port>: `forward --no-rebind tcp:<port> ...` fails (adb already forwards that port).
Env FAKE_SCRCPY_PORT / FAKE_SCRCPY_FLAGS: port and extra flags for fake_scrcpy_server.py, which the
`app_process` branch runs in this same process (so killing the "adb shell" also kills the server).
The server always gets --forward; it gets --control unless the app_process args contain
"control=false" (like the real server, which then never waits for a control socket).
"""
import os
import runpy
import shlex
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))

DEVICES_L = (
    "List of devices attached\n"
    "192.168.1.190:5555      device product:husky model:Pixel_8_Pro device:husky transport_id:3\n"
    "2B141FDH2004G3     unauthorized\n"
    "\n"
)
# Env FAKE_ADB_DEVICES=usb: the Pixel over USB only; =both: over Wi-Fi and USB (one device, two transports).
DEVICES_USB = "2B141FDH2004G3         device usb:1-1 product:husky model:Pixel_8_Pro device:husky transport_id:5\n"
DEVICES_WIFI = "192.168.1.190:5555      device product:husky model:Pixel_8_Pro device:husky transport_id:3\n"
SECOND_WIFI = "192.168.1.191:5555"
DEVICES_SECOND = SECOND_WIFI + "      device product:panther model:Pixel_7 device:panther transport_id:4\n"
MDNS_SERIAL = "adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp"
DEVICES_MDNS = MDNS_SERIAL + " device product:husky model:Pixel_8_Pro device:husky transport_id:6\n"
MDNS = (
    "List of discovered mdns services\n"
    "adb-2B141FDH2004G3-AbCdEf\t_adb-tls-connect._tcp\t192.168.1.190:41234\n"
    "adb-2B141FDH2004G3-AbCdEf\t_adb-tls-pairing._tcp\t192.168.1.190:37001\n"
)

# `ip -f inet addr show wlan0` and `ip route` of the Pixel on Wi-Fi (as Android 16 prints them).
IP_ADDR_WLAN0 = (
    "47: wlan0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc mq state UP group default qlen 3000\n"
    "    inet 192.168.1.190/24 brd 192.168.1.255 scope global wlan0\n"
    "       valid_lft forever preferred_lft forever\n"
)
IP_ROUTE = "192.168.1.0/24 dev wlan0 proto kernel scope link src 192.168.1.190\n"

# Not a real image: the PNG signature plus every byte value (CR/LF included) four times.
SCREENCAP_PNG = b"\x89PNG\r\n\x1a\n" + bytes(range(256)) * 4 + b"\x00\x00\x00\x00IEND\xaeB\x60\x82"

GETPROP = {
    "ro.product.manufacturer": "Google",
    "ro.build.version.release": "16",
    "ro.serialno": "2B141FDH2004G3",
}
# The second phone of FAKE_ADB_DEVICES=two.
GETPROP_SECOND = {
    "ro.product.model": "Pixel 7",
    "ro.product.manufacturer": "Google",
    "ro.build.version.release": "15",
    "ro.serialno": "37011FDJH000A7",
}


def out(text, code=0, err=False):
    stream = sys.stderr if err else sys.stdout
    stream.write(text if text.endswith("\n") else text + "\n")
    stream.flush()
    return code


def run_server(control=True, audio=None):
    server = os.path.join(HERE, "fake_scrcpy_server.py")
    if not os.path.exists(server):
        return out("fake_adb: no fake server", 1, err=True)
    port = os.environ.get("FAKE_SCRCPY_PORT", "27183")
    fixture = os.path.join(HERE, "fixtures", "scrcpy-3.3.4-h264-480p.bin")
    sys.argv = [server, port, fixture, "--forward"] + (["--control"] if control else [])
    flags = shlex.split(os.environ.get("FAKE_SCRCPY_FLAGS", ""))
    if audio and "--audio" not in flags:   # a whole token: "--audio-linger" is another flag
        sys.argv += ["--audio", audio]   # the client will connect an audio socket: one must be accepted
    sys.argv += flags
    try:
        runpy.run_path(server, run_name="__main__")
    except SystemExit as e:
        if e.code is None:
            return 0
        if isinstance(e.code, int):
            return e.code
        return out(str(e.code), 1, err=True)
    return 0


def append_log(path, line):
    """Append `line` to `path` atomically across processes.

    Tests run several fake adbs at once (Discovery's parallel `adb connect`s). On Windows the CRT
    emulates O_APPEND as seek-to-end + write, so concurrent appenders can overwrite each other's
    lines; serialise them with a lock on byte 0 (msvcrt) / the whole file (flock), one write each.
    """
    data = line.encode("utf-8")
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_APPEND | getattr(os, "O_BINARY", 0), 0o644)
    try:
        if os.name == "nt":
            import msvcrt

            os.lseek(fd, 0, os.SEEK_SET)
            deadline = time.monotonic() + 30
            while True:
                try:
                    msvcrt.locking(fd, msvcrt.LK_LOCK, 1)  # itself retries for ~10 s
                    break
                except OSError:
                    if time.monotonic() > deadline:
                        raise
            try:
                os.lseek(fd, 0, os.SEEK_END)
                os.write(fd, data)
            finally:
                os.lseek(fd, 0, os.SEEK_SET)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        else:
            import fcntl

            fcntl.flock(fd, fcntl.LOCK_EX)
            try:
                os.write(fd, data)
            finally:
                fcntl.flock(fd, fcntl.LOCK_UN)
    finally:
        os.close(fd)


def main(argv):
    log = os.environ.get("FAKE_ADB_LOG")
    if log:
        append_log(log, " ".join(argv) + "\n")

    scenarios = set(os.environ.get("FAKE_ADB_SCENARIO", "basic").split(","))
    args = list(argv)
    serial = ""
    if len(args) >= 2 and args[0] == "-s":
        serial = args[1]
        args = args[2:]
    elif args[:1] == ["-d"]:   # the one USB device
        args = args[1:]
    if not args:
        return out("fake_adb: unhandled", 1, err=True)
    cmd = args[0]

    if args == ["devices", "-l"]:
        devices = os.environ.get("FAKE_ADB_DEVICES", "")
        if devices == "usb" or "usb" in scenarios:
            return out("List of devices attached\n" + DEVICES_USB)
        if devices == "both":
            return out("List of devices attached\n" + DEVICES_WIFI + DEVICES_USB)
        if devices == "two":
            return out("List of devices attached\n" + DEVICES_WIFI + DEVICES_SECOND)
        if devices == "mdns":
            return out("List of devices attached\n" + DEVICES_MDNS)
        return out(DEVICES_L)
    if cmd == "connect" and len(args) == 2:
        if "offline" in scenarios:
            time.sleep(10)
            return out("failed to connect to " + args[1], 1)
        if "connectfail" in scenarios:
            return out("failed to connect to '%s': Connection refused" % args[1], 1)
        return out("connected to " + args[1])
    if cmd == "pair" and len(args) == 3:
        if args[2] == "000000":
            return out("Failed: Wrong password or connection was dropped.", 1)
        return out("Successfully paired to %s [guid=adb-2B141FDH2004G3-AbCdEf]" % args[1])
    if serial == SECOND_WIFI and len(args) == 3 and args[:2] == ["shell", "getprop"] and args[2] in GETPROP_SECOND:
        return out(GETPROP_SECOND[args[2]])
    if args == ["shell", "getprop", "ro.product.model"]:
        return out("Pixel 8 Pro")
    if len(args) == 3 and args[:2] == ["shell", "getprop"] and args[2] in GETPROP:
        return out(GETPROP[args[2]])
    if args == ["shell", "dumpsys", "battery"]:
        return out("Current Battery Service state:\n  AC powered: false\n  level: 87\n  scale: 100")
    if cmd == "push" and len(args) == 3:
        if "pushfail" in scenarios:
            return out("adb: error: failed to copy '%s' to '%s'" % (args[1], args[2]), 1, err=True)
        return out(args[1] + ": 1 file pushed")
    if cmd in ("forward", "reverse") and "slowtunnel" in scenarios and "--remove" not in args:
        time.sleep(1.0)
        return 0
    if cmd == "forward" and len(args) >= 2:
        busy = os.environ.get("FAKE_ADB_FORWARD_BUSY")
        if busy and args[1:3] == ["--no-rebind", "tcp:" + busy]:
            return out("adb: error: cannot rebind existing socket", 1, err=True)
        return 0
    if cmd == "reverse" and len(args) >= 2:
        if "noreverse" in scenarios:
            return out("adb: error: reverse is not supported", 1, err=True)
        return 0
    if args == ["mdns", "services"]:
        return out(MDNS)
    if args in (["kill-server"], ["start-server"]):
        return 0
    if cmd == "tcpip" and len(args) == 2:
        return out("restarting in TCP mode port: " + args[1])
    if cmd == "disconnect" and len(args) == 2:
        return out("disconnected " + args[1])
    if args == ["shell", "ip", "-f", "inet", "addr", "show", "wlan0"]:
        if "nowlan" in scenarios:
            return out('Device "wlan0" does not exist.', 1, err=True)
        return out(IP_ADDR_WLAN0)
    if args == ["shell", "ip", "route"]:
        if "nowlan" in scenarios:
            return 0
        return out(IP_ROUTE)
    if args == ["exec-out", "screencap", "-p"]:
        if "slowscreencap" in scenarios:
            time.sleep(10)
        if "multidisplay" in scenarios:
            sys.stdout.buffer.write(b"[Warning] Multiple displays were found\n")
        png = SCREENCAP_PNG[:500] if "cutscreencap" in scenarios else SCREENCAP_PNG
        sys.stdout.buffer.write(png)  # binary: CR/LF bytes must arrive untouched
        sys.stdout.buffer.flush()
        return 0
    if cmd == "shell" and len(args) >= 3 and args[1].startswith("CLASSPATH=") and args[2] == "app_process":
        if "servercrash" in scenarios:
            return out("[server] ERROR: boom", 1, err=True)
        audio = None if "audio=false" in args else "raw" if "audio_codec=raw" in args else "opus"
        return run_server(control="control=false" not in args, audio=audio)
    return out("fake_adb: unhandled", 1, err=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
