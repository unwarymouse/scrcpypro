# scrcpy 3.3.4 - one client session, end to end

Companion to `scrcpy-protocol-3.3.4.md` (byte layouts, option tables, citations in full). This file is the **ordered sequence** of one session as the stock C client performs it, plus the failure handling scrcpy itself implements. Paths are relative to `reference/scrcpy/` (tag `v3.3.4`); `J/` = `server/src/main/java/com/genymobile/scrcpy/`. Items prefixed **[OURS]** are recommendations for the Qt client that stock scrcpy does *not* do; everything else is from source.

Notation: `S` = adb serial, `SCID` = 31-bit random id printed as 8 lowercase hex digits (`app/src/scrcpy.c:356-363`), `P` = local TCP port (default range 27183..27199, `app/meson.build:167-168`).

---

## 0. Entry point and thread model (stock)

`scrcpy()` builds `sc_server_params` (`app/src/scrcpy.c:422-477`), starts a dedicated **server thread** running `run_server()` (`server.c:940-1153`, `sc_server_start` at `1155-1165`) and the main thread waits for `SC_EVENT_SERVER_CONNECTED` or `SC_EVENT_SERVER_CONNECTION_FAILED` (`scrcpy.c:237-260,494-548`). After connect: one demuxer thread per enabled stream, one controller sender thread + one receiver thread on the control socket (`scrcpy.c:580-660`). **[OURS]** map to Qt as: one `QProcess` for `adb shell`, one `QThread` (or async socket) per video/control stream, decode on its own thread.

---

## 1. Preconditions (host)

1. Locate adb: `ADB` env var, else `adb` next to the executable/PATH (`app/src/adb/adb.c:27-60`; env list `app/src/cli.c:1214`). For this project the bundled platform-tools are in `third_party/platform-tools-*`.
2. Locate the server jar (`SCRCPY_SERVER_PATH` env or install path) and require it to be a regular file, else `'%s' does not exist or is not a regular file` (`server.c:26-70`).
3. Generate `SCID` (random, `& 0x7FFFFFFF`) (`scrcpy.c:356-363`). It is also the abstract socket name suffix, so concurrent sessions to one device do not collide (`doc/develop.md:321-322`).

## 2. `adb start-server`

`adb start-server` first, "so that daemon starting output/errors is correctly printed" (`server.c:946-953`, `adb.c:232-238`). Non-zero exit -> `Could not start adb server` -> connection failed. No timeout is applied to any adb command in stock scrcpy (commands are waited on with `sc_process_wait(INFINITE)`, `adb.c:157-202`, `sys/win/process.c:225-233`). **[OURS]** add timeouts (e.g. 10 s for `devices`, 30 s for `push`).

## 3. Select the device

`adb devices -l` (`adb.c:455-505`), parsed by `app/src/adb/adb_parser.c:113-163`: skip everything up to the line starting `List of devices attached` (daemon-start noise precedes it), then each line `serial<TAB-or-spaces>state [usb:.. product:.. model:X ..]` (`adb_parser.c:14-60`).

Selection order (`server.c:967-1013`, `adb.c:507-697`): `-s` serial; `-d` (USB: serial has no `:` and does not start `emulator-`); `-e` (TCP/IP or emulator); else `$ANDROID_SERIAL`; else "all". Serial given as bare IP also matches `ip:port` (`adb.c:513-534`, type detection `adb_device.c:29-43`).

| Result | scrcpy behaviour | Source |
|---|---|---|
| 0 devices listed | `Could not find any ADB device` | `adb.c:617-620` |
| selector matches 0 | `Could not find ADB device <serial>:` + list | `adb.c:626-650` |
| selector matches >1 | `Multiple (N) ADB devices:` + `Select a device via -s ...` | `adb.c:652-679` |
| state `unauthorized` | `Device is unauthorized:` ... "A popup should open on the device to request authorization." | `adb.c:593-598` |
| any state other than `device` (incl. `offline`, `no permissions`) | `Device could not be connected (state=<state>)` | `adb.c:585-604` |
| `device` | proceed; serial copied | `adb.c:690-696` |

All of these end in `error_connection_failed` -> `SC_EVENT_SERVER_CONNECTION_FAILED` (`server.c:1149-1153`). **[OURS]** poll `adb devices -l` (or `adb track-devices`) so the UI can show unauthorized/offline states live.

## 4. Push the server

```
adb -s S push <path>/scrcpy-server-v3.3.4 /data/local/tmp/scrcpy-server.jar
```
(`adb.c:331-360`, `server.c:21,56-70,1031`). Must be repeated every session because the server's cleanup helper deletes the jar on exit (`J/CleanUp.java:175-181,195`; see protocol A.1). Failure (device vanished, no space, permission): `"adb push" returned with value N` (`adb.c:172-175`). **[OURS]** consider a per-SCID remote file name (`/data/local/tmp/scrcpy-server-<SCID>.jar` and `CLASSPATH=` accordingly) - the server only needs its own path as the first classpath entry (`J/Server.java:39-45`).

## 5. Open the tunnel (before starting the server)

Socket name: `scrcpy_<SCID>` (`server.c:24,1050-1057`). Then `sc_adb_tunnel_open()` (`server.c:1059-1064`, `adb_tunnel.c:124-145`):

### 5a. Reverse (preferred)

```
adb -s S reverse localabstract:scrcpy_<SCID> tcp:P          # adb.c:288-310
```
then listen `127.0.0.1:P`, backlog **1** (`adb_tunnel.c:11-13,34-43`). If bind fails: `adb -s S reverse --remove localabstract:scrcpy_<SCID>`, port++ (up to range end), retry the whole thing (`adb_tunnel.c:45-74`). If the `adb reverse` command itself fails -> log `'adb reverse' failed, fallback to 'adb forward'` and go to 5b (`adb_tunnel.c:137-141`; typical over `adb connect`, `FAQ.md:82-89`).

### 5b. Forward (fallback, or forced)

```
adb -s S forward tcp:P localabstract:scrcpy_<SCID>           # adb.c:248-270
```
Try P, P+1 ... until `adb forward` succeeds (`adb_tunnel.c:85-113`). Server gets `tunnel_forward=true` (`server.c:324-326`).

## 6. Start the server process

```
adb -s S shell CLASSPATH=/data/local/tmp/scrcpy-server.jar app_process / com.genymobile.scrcpy.Server 3.3.4 scid=<SCID> log_level=info <options...>
```
(`server.c:204-464`). Spawned as a child with **stdout+stderr inherited** (`server.c:455-456`) - **[OURS]** capture both, prefix lines containing `[server] ERROR:`/`WARN:` into the UI error. Minimal option set for a video+control, no-audio session at default quality:

```
scid=1a2b3c4d log_level=info audio=false [max_size=1280] [video_bit_rate=8000000] [max_fps=60] [tunnel_forward=true]
```
(`audio=false` is mandatory: server default is audio on, `J/Options.java:29`.) Optional behaviour flags: `stay_awake=true`, `show_touches=true`, `power_off_on_close=true`, `clipboard_autosync=false`, `cleanup=false` (**which disables the three previous flags**, protocol A.4 note 1).

Immediately after spawn the client attaches a **process observer** thread that fires `on_terminated` when the `adb shell` process exits (`server.c:1074-1085`, `744-757`). If observer creation fails the child is terminated and the tunnel closed (`1078-1085`). Termination before connection interrupts every blocking accept/connect/read via `sc_intr_interrupt` so the client fails fast instead of hanging (`server.c:748-752`).

What the server does on start (`J/Server.java:70-166`): `Options.parse` (version check -> `exit 1` on mismatch, `Options.java:297-301`), spawn cleanup helper if `cleanup=true` (`Server.java:89-91`), `DesktopConnection.open` (listen/accept or connect), send device name, create Controller / encoder threads, `Looper.loop()`.

## 7. Establish sockets

### 7a. Reverse mode (`server.c:604-627`)

1. `accept()` -> video socket (if `video`)
2. `accept()` -> audio socket (if `audio`)
3. `accept()` -> control socket (if `control`)

Blocking, **no timeout**; the only exits are a connection, `sc_server_stop`, or server death (`net_accept_intr`, `net_intr.c:32-42`). Order == identity. **[OURS]** wrap with an overall deadline (e.g. 15 s) and kill the QProcess on expiry.

### 7b. Forward mode (`server.c:628-682`)

1. `connect_to_server(attempts=100, delay=100 ms)` (`server.c:639-641`): loop { new socket; `connect(127.0.0.1:P)`; **`recv(1 byte)`** (the dummy byte); success -> done; else close, sleep 100 ms (interruptible), retry } (`server.c:466-516`). Worst case ~10 s + per-attempt latency. Result = first socket (video if enabled).
2. If audio is on and video also on: new socket, plain `connect()` (no dummy read) -> audio. 
3. If control on (and anything else on): new socket, plain `connect()` -> control. If control is the only stream it *is* the first socket.

`adb forward` accepts the TCP connect immediately even when nothing listens on the device, which is why the dummy byte exists (`server.c:475-481`, `protocol B.4`). A "refused" here can only mean the local adb server/forward is gone; the loop simply retries then gives up (net errors are logged by `net_connect`).

### 7c. After the last socket is up (`server.c:684-714`)

1. `TCP_NODELAY` on the control socket.
2. **Close the tunnel now**: reverse -> `adb -s S reverse --remove localabstract:scrcpy_<SCID>` and close the listen socket; forward -> `adb -s S forward --remove tcp:P` (`server.c:692-694`, `adb_tunnel.c:147-172`). The tunnel is not needed any more; closing frees the port/name for the next session.
3. Read exactly **64 bytes** device name from the first socket; short read -> `Could not retrieve device information` -> fail (`server.c:572-586,700-704`).
4. Publish `on_connected` (`server.c:1098`).

## 8. Handshake and decode loop

Per enabled stream the client starts a demuxer on its socket (`scrcpy.c:576-600`; `app/src/demuxer.c:137-283`):

1. Read 4 bytes codec id (`demuxer.c:54-64,144-150`). `0` -> stream disabled by device (audio only; log and continue video); `1` -> device config error (stop); unknown id -> stream disabled with an error (`demuxer.c:152-181`).
2. Video: read 8 bytes `width,height` (`demuxer.c:66-78,190-200`). Create decoder: H.264/H.265/AV1, low-delay flag, `YUV420P`.
3. Loop: read 12-byte header -> read `size` bytes -> classify (CONFIG bit63 / KEY bit62 / PTS bits) (`demuxer.c:80-135`). For H.264/H.265, **store config packet, prepend to next media packet** (`packet_merger.c:19-52`). Feed to decoder; config-only packets are never sent to the decoder (`decoder.c:36-42`).
4. Frame size is taken from the decoded frame, and the window/texture is recreated if it changes (rotation) (`screen.c:624-652`).
5. Stream end (recv <= 0 / short read) -> `SC_DEMUXER_STATUS_EOS` -> `SC_EVENT_DEVICE_DISCONNECTED`; decode/protocol error -> `SC_EVENT_DEMUXER_ERROR` (`scrcpy.c:273-287`).

**[OURS]** mandatory behaviours for correctness: (a) always keep the *latest decoded frame size*; every INJECT_TOUCH/SCROLL carries it; (b) on size change re-init the decoder from the new SPS; (c) send `RESET_VIDEO` (type 17) if the decoder loses sync, it produces a new config + keyframe; (d) no packet-count backlog: the server sends a frame at least every ~100 ms (repeat-previous-frame) so a stalled queue means *client* backlog.

## 9. Control loop

* **Send path:** every input event becomes a `sc_control_msg`, pushed on a queue (limit 60; droppable ones discarded above it), serialised to one buffer, `send_all` on the control socket by a dedicated thread (`app/src/controller.c:92-184`, serialisation `control_msg.c:103-197`). A failed send = socket closed -> "Controller stopped (socket closed)", `error=false` -> `SC_EVENT_DEVICE_DISCONNECTED` (`controller.c:136-141,172-176`, `scrcpy.c:307-320`).
* **Receive path:** a second thread `recv()`s up to 256 KiB, parses complete device messages (clipboard / ack / uhid output) and leaves partial ones for the next read; `recv <= 0` ends it with no error (`app/src/receiver.c:180-200`, `device_msg.c:10-78`). Unknown device-message type is fatal (`device_msg.c:74-77`).
* Server loop: `Controller.control()` reads and dispatches until IOException/interrupt (`J/control/Controller.java:202-221,258-339`). **On start it may inject `KEYCODE_POWER` and sleep 500 ms if the screen is off and `power_on=true`** (`Controller.java:202-215`), so do not time out the first control message too aggressively.
* Touch/scroll coordinates must use the current video size or are silently ignored (`J/control/PositionMapper.java:34-40`).

## 10. Teardown (user closes window, or any stream ends)

Stock sequence (`scrcpy.c:947-1068`, `server.c:1100-1147`):

1. Event loop exits (`SDL_QUIT`, `DEVICE_DISCONNECTED`, `DEMUXER_ERROR`, `CONTROLLER_ERROR`, ...) (`scrcpy.c:178-218`). Exit codes: success 0 / failure 1 / "disconnected" 2 (`scrcpy.h:10-16`).
2. `sc_controller_stop`, recorder/screen interrupt, then `sc_server_stop` -> sets `stopped`, interrupts blocking calls (`server.c:1167-1174`).
3. Server thread: `net_interrupt()` video, audio, control sockets (`shutdown(SHUT_RDWR)`; **`close()` on Windows/macOS** because shutdown does not wake blocked `recv/accept` there) (`server.c:1107-1122`, `util/net.c:240-252`, `util/net.h:20-30`).
4. Wait **1 s** (`WATCHDOG_DELAY`) for the `adb shell` process to exit (`server.c:1124-1127`). If still alive: log `Killing the server...` and `TerminateProcess`/`kill` the **local adb shell process** (`server.c:1129-1138`).
5. Join process-observer; close pid; optional `adb kill-server` (`server.c:1140-1147`); join demuxers/controller; destroy sockets (`scrcpy.c:1008-1065`).

Device side meanwhile: control `recv` fails -> Controller terminates **fatal**; video write hits broken pipe -> encoder terminates **fatal**; main looper quits; `connection.shutdown()/close()`; `System.exit` (`J/control/Controller.java:223-240`, `J/video/SurfaceEncoder.java:288-310`, `J/Server.java:47-64,169-194,212-225`). The cleanup helper (own session via `setsid`) then restores `show_touches`, `stay_on_while_plugged_in`, `screen_off_timeout`, display IME policy and optionally powers the screen off / restores display power, deletes the jar and exits (`J/CleanUp.java:188-270`). If you only close the **audio** socket the session survives.

**[OURS]** Qt order: stop sending -> close control socket -> close video socket -> wait <= 1 s for `QProcess::finished` -> `QProcess::kill()` -> no tunnel cleanup needed (already removed in 7c). Stock scrcpy does not clean stale tunnels left by a crashed run; **[OURS]** on start, best-effort `adb -s S reverse --remove localabstract:scrcpy_<SCID>` / `adb -s S forward --remove tcp:P` for the ids you own after any failure before step 7c.

---

## 11. Error cases scrcpy handles, and what the user sees

| Situation | Where detected | Client behaviour |
|---|---|---|
| `adb` not found | `sc_process_execute` returns `MISSING_BINARY` | `Command not found: [adb], ...` + "make 'adb' accessible from your PATH or define ... ADB" (`adb.c:127-155`); session fails |
| adb server version clash | adb prints `adb server version (41) doesn't match this client (39); killing...` | not parsed; shows in inherited stderr; `FAQ.md:94-103` advises one adb everywhere. **[OURS]** use only the bundled adb |
| No device / unauthorized / offline / several devices | `adb devices -l` parsing | table in section 3 |
| Device unplugged between select and push | `adb push` exit != 0 | `"adb push" returned with value 1` -> fail (`adb.c:157-182`) |
| `adb reverse` unsupported | `adb reverse` exit != 0 | warn + fall back to forward (`adb_tunnel.c:137-141`) |
| No free port in 27183..27199 | `listen`/`forward` fail on all ports | `Could not listen on any port in range 27183:27199` / `Could not forward any port in range ...` (`adb_tunnel.c:66-73,106-112`) |
| Server process dies before connecting (version mismatch, unknown encoder, unsupported Android, `IllegalStateException` from MediaCodec, ...) | process observer -> `sc_intr_interrupt` | `accept()`/connect loop aborts -> `connection failed`; the cause is in the server's stdout/stderr (`server.c:744-757`; `FAQ.md:215-225` for the MediaCodec case) |
| Server never connects (hang) | **not detected** (reverse accept has no timeout) | stock waits for user to quit. **[OURS]** add a deadline |
| Forward: server not listening yet | `recv(1)` after connect fails | retry up to 100 x 100 ms, then `fail` (`server.c:485-516`) |
| Forward: local forward vanished / "connection refused" | `connect()` fails | same retry loop; abort immediately if interrupted (`server.c:501-504`) |
| First-socket read short | `device_read_info` | `Could not retrieve device information` (`server.c:577-580`) |
| Device disconnected / USB dropped mid-session | video recv returns <= 0 | `Device disconnected` warning, exit code 2 (`scrcpy.c:183-185,273-287`, `FAQ.md:124-130`) |
| Video demux/decode error | demuxer returns ERROR | `Demuxer error`, exit 1 (`scrcpy.c:186-188`) |
| Control send/recv error | controller | `Controller error` (send error) or plain disconnect (EOF) (`scrcpy.c:189-191,307-320`) |
| Audio failure / unsupported (Android < 11) | codec id 0 or 1 or demux error | video continues; fatal only with `--require-audio` (`scrcpy.c:289-305`) |
| Mouse/keyboard ignored on device | n/a (silent on server) | `FAQ.md:154-164`: enable "USB debugging (Security settings)" on some vendors |
| `power_off_on_close` / `stay_awake` / `show_touches` seemingly ignored | `cleanup=false` was sent | protocol A.4 note 1 |
| Unknown server key typo | server prints `Unknown server option: <k>` and continues | `J/Options.java:515-517` (no error) |

## 12. Condensed timeline

```
t0   adb start-server
     adb devices -l            -> choose S, require state==device
     adb -s S push scrcpy-server-v3.3.4 /data/local/tmp/scrcpy-server.jar
     adb -s S reverse localabstract:scrcpy_<SCID> tcp:P    (else: adb -s S forward tcp:P localabstract:scrcpy_<SCID>)
     [reverse] listen 127.0.0.1:P (backlog 1)
     adb -s S shell CLASSPATH=... app_process / com.genymobile.scrcpy.Server 3.3.4 scid=<SCID> log_level=info audio=false ... [tunnel_forward=true]
t1   [reverse] accept video; accept control          [forward] connect+recv(1) video (retry 100x100ms); connect control
     setsockopt TCP_NODELAY on control
     adb ... reverse --remove ...   /   adb ... forward --remove tcp:P
     recv 64B device name (first socket)
t2   video:  recv 4B codec id, 8B w/h  ->  loop {12B header, payload}  -> merge config -> decode
     control: send INJECT_* / RESET_VIDEO ...   |   recv CLIPBOARD / ACK_CLIPBOARD / UHID_OUTPUT
tN   shutdown(video,control) ; wait 1 s for adb shell exit ; else kill adb shell
     device: control/video EOF -> fatal -> exit ; CleanUp helper restores settings, deletes jar
```
