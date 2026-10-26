"""Stand-in scrcpy binary for ExternalSession tests: python fake_scrcpy_bin.py <scrcpy cli args...>
Prints three lines (a fourth, "INFO: ADB=<path>", when env ADB is set), then idles up to 30 s without a window. Exits 0 on SIGTERM (POSIX) or on the
WM_CLOSE thread message QProcess::terminate() posts (Windows). Env FAKE_SCRCPY_IGNORE_TERM=1 ignores both;
env FAKE_SCRCPY_EXIT=<code> exits with that code right after the three lines (a dropped connection)."""
import os, signal, sys, time

for line in ("scrcpy 3.3.4 (fake)", "INFO: args: " + " ".join(sys.argv[1:]), "INFO: Renderer: fake"):
    print(line, flush=True)
if os.environ.get("ADB"):  # the adb the real scrcpy would use
    print("INFO: ADB=" + os.environ["ADB"], flush=True)
if os.environ.get("FAKE_SCRCPY_EXIT"):
    sys.exit(int(os.environ["FAKE_SCRCPY_EXIT"]))
ignore = os.environ.get("FAKE_SCRCPY_IGNORE_TERM") == "1"
if os.name != "nt":
    signal.signal(signal.SIGTERM, signal.SIG_IGN if ignore else (lambda *_: sys.exit(0)))
    time.sleep(30)
    sys.exit(0)
import ctypes, ctypes.wintypes as wt
msg, deadline = wt.MSG(), time.monotonic() + 30
while time.monotonic() < deadline:
    while ctypes.windll.user32.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):  # PM_REMOVE
        if msg.message in (0x0010, 0x0012) and not ignore:  # WM_CLOSE, WM_QUIT
            sys.exit(0)
    time.sleep(0.02)
