# scrcpy 3.3.4 client/server protocol reference (for a C++/Qt client against the stock server)

Scope: everything a from-scratch **client** needs to drive the **unmodified** `scrcpy-server` v3.3.4.
Source of truth: shallow clone of tag `v3.3.4` (commit `fb6381f5b9bb96f3fa823d899f4c32de2ec84ab3`) in `Q:\claude_code\scrcpy_pro\reference\scrcpy`. Read-only.

**Citation convention.** All paths are relative to `reference/scrcpy/`. `J/` is shorthand for `server/src/main/java/com/genymobile/scrcpy/`. Format is `path:Lstart-Lend`. Items marked **[UNVERIFIED]** or **[INFERENCE]** are not directly proven by the cited source.

**Global wire rules.** Every multi-byte integer on every socket is **big-endian** (client: `app/src/util/binary.h:9-64`; server: `java.nio.ByteBuffer` default / `DataInputStream`, e.g. `J/device/Streamer.java:25,105-107`, `J/control/ControlMessageReader.java:19-22`). Exception: none for client-visible fields (the Opus config packet internal "native order" length at `J/device/Streamer.java:139-140` is parsed and stripped by the server before sending).

**Stale-doc warning.** `doc/develop.md:306` says "documents the current protocol in scrcpy v2.1". It is partly stale (e.g. shows `adb forward ... localabstract:scrcpy` without scid, `develop.md:115`, and a 2.1 control list at `develop.md:400-402`). Use the code, not that page. The same page states the protocol is "internal ... may change at any time" and a client must run with a matching server (`doc/develop.md:300-304`).

---

## A. Server deployment

### A.1 Push

| Item | Value | Source |
|---|---|---|
| Server file name on host | `scrcpy-server` (client-side; any local file name works, we use `scrcpy-server-v3.3.4`) | `app/src/server.c:18` |
| Device path | `/data/local/tmp/scrcpy-server.jar` (hard-coded constant, no scid in it) | `app/src/server.c:21` |
| Push command | `adb -s <serial> push <local> /data/local/tmp/scrcpy-server.jar` | `app/src/adb/adb.c:331-360` (argv at 349-350), called at `app/src/server.c:67` |
| Failure handling | non-zero exit code -> `"adb push" returned with value N` -> session fails | `app/src/adb/adb.c:157-181`, `server.c:1031-1034` |
| Remote file lifetime | The server deletes its own jar at exit when `cleanup=true` (default): `CleanUp.unlinkSelf()` is executed by the cleanup helper process at start-up (`J/CleanUp.java:175-181,195`) and, for `list_*` runs, in `J/Server.java:245-248`. **Re-push before every session.** | as cited |
| Remote path need not be the stock one | `Server.SERVER_PATH` = first entry of `java.class.path`; used to spawn the cleanup helper (`J/Server.java:39-45`, `J/CleanUp.java:140`). The project's own standalone example pushes to `/data/local/tmp/scrcpy-server-manual.jar` (`doc/develop.md:425-428`). **[INFERENCE]** a per-scid remote name (e.g. `scrcpy-server-<scid>.jar`) is safe and avoids two concurrent sessions deleting each other's jar; stock scrcpy does not do this. |

### A.2 Exact launch command

Built in `app/src/server.c:204-464`:

```
adb -s <serial> shell CLASSPATH=/data/local/tmp/scrcpy-server.jar app_process / com.genymobile.scrcpy.Server 3.3.4 scid=<%08x> log_level=<lvl> [key=value ...]
```

* argv assembly: `adb`, `-s`, serial, `shell`, `CLASSPATH=` + device path, `app_process`, `/` ("unused", `server.c:247`), `com.genymobile.scrcpy.Server`, version (`SCRCPY_VERSION`, `server.c:249`), then key=value pairs (`server.c:251-435`). Order of pairs is irrelevant to the server (`doc/develop.md:127-128`) **except** one server bug, see A.4 note 3.
* `scid=%08x` and `log_level=%s` are always sent first (`server.c:265-266`); every other key is sent only when it differs from the server default (so the *server* default in A.3 is what you get if you omit it).
* stdout+stderr of the `adb shell` process carry the server log: "Inherit both stdout and stderr (all server logs are printed to stdout)" (`server.c:455-456`). Log lines look like `[server] INFO: ...` / `[server] ERROR: ...` (`J/util/Ln.java:17,55-94`). A Qt client should capture and surface both streams: the reason for most start-up failures only appears there.
* The value strings must contain none of ``  ;'"*$?&`#\|<>[]{}()!~\r\n`` (`server.c:189-202`) because they go through `adb shell`'s shell parser.
* Process lifetime: the `adb shell` process stays alive for the whole session; its exit is how the client learns the server died (`server.c:1074-1085`, `744-757`).

### A.3 Server options (key=value) with server-side defaults

Parsed in `J/Options.java:291-527`; defaults at `J/Options.java:25-81`. Unknown keys only log `Unknown server option: <key>` and are ignored (`Options.java:515-517`) - a typo is **not** an error.

| Key | Type / format | Server default | Notes | Source |
|---|---|---|---|---|
| *(positional 0)* | version string | - | must equal `3.3.4` exactly, else `IllegalArgumentException("The server version (3.3.4) does not match the client (X)")`, process exits status 1 (no backward/forward compat) | `Options.java:292-301`, `J/Server.java:212-225`, `server/build.gradle:11` (`versionName "3.3.4"`), `doc/develop.md:119-125` |
| `scid` | hex, parsed `Integer.parseInt(v,16)`; must be 0..0x7FFFFFFF or `-1` | `-1` (= no scid; socket name `scrcpy`) | client sends 8 hex digits, 31-bit random (`scrcpy.c:356-363`, comment "avoid issues with signed values on the Java-side"). A value >= 0x80000000 throws NumberFormatException. | `Options.java:26,314-320`, `DesktopConnection.java:47-54` |
| `log_level` | `verbose|debug|info|warn|error` | `debug` (field) but `Ln` threshold starts `INFO` until applied | client always sends one | `Options.java:25,321-323`, `Ln.java:26` |
| `video` | bool | `true` | client sends `video=false` only to disable | `Options.java:28,324-326`; `server.c:268-270` |
| `audio` | bool | **`true`** | **a minimal client must send `audio=false`** or the server opens an audio socket and waits for the client to connect it | `Options.java:29,327-329`; `server.c:274-276` |
| `video_codec` | `h264|h265|av1` | `h264` | | `Options.java:30,330-336`, `video/VideoCodec.java:9-12` |
| `audio_codec` | `opus|aac|flac|raw` | `opus` | | `Options.java:31,337-343`, `audio/AudioCodec.java:8-11` |
| `video_source` | `display|camera` | `display` | camera needs Android >= 12 (API 31) | `Options.java:32,344-350`, `J/Server.java:71-74` |
| `audio_source` | `output|mic|playback|mic-unprocessed|mic-camcorder|mic-voice-recognition|mic-voice-communication|voice-call|voice-call-uplink|voice-call-downlink|voice-performance` | `output` | client resolves its own `auto` to `output`/`playback` before sending | `Options.java:33,351-357`, `audio/AudioSource.java:8-18`, `cli.c:3133-3139` |
| `audio_dup` | bool | `false` | | `Options.java:34,358-360` |
| `max_size` | int, **masked `& ~7`** (multiple of 8); `0` = unlimited | `0` | longest side in pixels | `Options.java:29,361-363` |
| `video_bit_rate` | int bps | `8000000` | client omits when 0 | `Options.java:35,364-366`, `server.c:271-273` |
| `audio_bit_rate` | int bps | `128000` | | `Options.java:36,367-369` |
| `max_fps` | float (string) | `0` (unlimited) | forwarded to encoder as `max-fps-to-encoder` | `Options.java:37,370-372`, `video/SurfaceEncoder.java:33,269-274` |
| `angle` | float degrees | `0` | | `Options.java:38,373-375` |
| `tunnel_forward` | bool | `false` | `true` => device listens, client connects (see B) | `Options.java:39,376-378`, `server.c:324-326` |
| `crop` | `width:height:x:y`, all >0 / >=0 | none | **crop still exists in 3.3.x** (server and client) | `Options.java:40,379-383,529-546`, `server.c:327-330` |
| `control` | bool | `true` | client sends `control=false` only to disable | `Options.java:41,384-386`; `server.c:331-334` |
| `display_id` | int | `0` | mirror a secondary display | `Options.java:42,387-389` |
| `camera_id` / `camera_size` (`WxH`) / `camera_facing` (`front|back|external`) / `camera_ar` / `camera_fps` / `camera_high_speed` | various | unset | camera mode only | `Options.java:43-48,447-476` |
| `show_touches` | bool | `false` | applied/restored by the **CleanUp** thread - see A.4 note 1 | `Options.java:49,390-392`, `CleanUp.java:53-62` |
| `stay_awake` | bool | `false` | same note; sets global `stay_on_while_plugged_in` to AC\|USB\|WIRELESS | `Options.java:50,393-395`, `CleanUp.java:64-81` |
| `screen_off_timeout` | int ms, >= -1 | `-1` (leave) | same note | `Options.java:51,396-401`, `CleanUp.java:83-100` |
| `display_ime_policy` | `local|fallback|hide` | unset | Android >= 10 | `Options.java:52,491-493,639-649`, `Server.java:76-85` |
| `video_codec_options` / `audio_codec_options` | `key[:type]=value,...` (`type` in `int|long|float|string`, `\\` escape) | none | | `Options.java:53-54,402-407`, `util/CodecOption.java:23-110` |
| `video_encoder` / `audio_encoder` | MediaCodec name | auto | | `Options.java:56-57,408-416` |
| `power_off_on_close` | bool | `false` | via CleanUp helper, see A.4 | `Options.java:58,417-419`, `CleanUp.java:116,257-267` |
| `clipboard_autosync` | bool | `true` | device pushes its clipboard to client on change (F.1) | `Options.java:59,420-422`, `Controller.java:117-136` |
| `downsize_on_error` | bool | `true` | before the first frame, retries with smaller max_size from `{2560,1920,1600,1280,1024,800}` | `Options.java:60,423-425`, `SurfaceEncoder.java:36,149-195` |
| `cleanup` | bool | `true` | `false` => **no CleanUp helper at all**, see A.4 | `Options.java:61,426-428`, `Server.java:89-91` |
| `power_on` | bool | `true` | on start, if display 0 is off, inject `KEYCODE_POWER` then sleep 500 ms | `Options.java:62,429-431`, `Controller.java:202-215` |
| `new_display` | `""`, `WxH`, `WxH/dpi`, `/dpi` | unset | virtual display; Android >= 10; mutually exclusive with `display_id` | `Options.java:64,477-479,586-616`, `Server.java:76-80` |
| `vd_destroy_content`, `vd_system_decorations` | bool | `true` | virtual display only | `Options.java:65-66,480-485` |
| `capture_orientation` | `[@]{0|90|180|270|flip0|flip90|flip180|flip270}`, or `@` alone = lock to initial | unlocked, `0` | **this is the 3.3.x name**; there is no `lock_video_orientation`/`orientation` key | `Options.java:68-69,486-490,618-637`, `device/Orientation.java:6-13`, `server.c:312-323` |
| `list_encoders` / `list_displays` / `list_cameras` / `list_camera_sizes` / `list_apps` | bool | `false` | server prints to stdout and exits (no sockets). `cleanup` default also triggers `unlinkSelf` | `Options.java:71-75,432-446`, `Server.java:245-268`; client waits for exit at `server.c:1038-1048` |
| `send_device_meta` | bool | `true` | 64-byte device name on first socket | `Options.java:78,494-496` |
| `send_frame_meta` | bool | `true` | 12-byte packet header | `Options.java:79,497-499` |
| `send_dummy_byte` | bool | `true` | only meaningful when `tunnel_forward=true` | `Options.java:80,500-502`, `DesktopConnection.java:64-90` |
| `send_codec_meta` | bool | `true` | codec id (+ w/h for video) | `Options.java:81,503-505` |
| `raw_stream` | bool | `false` | `true` forces all four `send_*` to false | `Options.java:506-514` |

### A.4 Gotchas found while reading the options code

1. **`show_touches`, `stay_awake`, `screen_off_timeout`, display-IME policy and `power_off_on_close` only work if `cleanup=true`.** The settings are changed inside `CleanUp.runCleanUp()` (`CleanUp.java:52-123`), which only runs if `CleanUp.start()` was called (`Server.java:89-91`). With `cleanup=false` none of these options has any effect. The restore happens in a separate helper process (`app_process / com.genymobile.scrcpy.CleanUp <displayId> <restoreStayOn> <disableShowTouches> <powerOffScreen> <restoreScreenOffTimeout> <restoreDisplayImePolicy>`, `CleanUp.java:125-141`) that calls `setsid()` (`CleanUp.java:188-191`) and blocks reading its stdin until the server dies (EOF) (`CleanUp.java:211-221`) - this is why restore works even if the server process is killed.
2. **`max_size` is silently rounded down to a multiple of 8** (`Options.java:362`). The real video size comes from the codec meta (C), never assume it.
3. **Option-order bug:** the `audio_encoder` case has no `break` (`Options.java:413-419`) and falls through into `power_off_on_close`, resetting `powerOffScreenOnClose` to `Boolean.parseBoolean(<encoder name>) == false`. If you ever send `audio_encoder=...`, put `power_off_on_close=true` **after** it (stock client already does: `server.c:383-389`).
4. `scid` must be <= 0x7FFFFFFF (see table).
5. Version mismatch is **fatal on the server and not recoverable** (exit code 1, error printed to the shell's stderr). Never launch a stock 3.3.4 jar with another version string.

### A.5 Android requirements

API >= 21 (`README.md:50`, `server/build.gradle:8`); audio API >= 30 (`README.md:52`, `J/audio/AudioDirectCapture.java:109-111`, `J/audio/AudioEncoder.java:207-211` writes the "disabled" codec id on < 30); camera API >= 31; virtual display/IME policy API >= 29 (`J/Server.java:71-85`). On some devices "USB debugging (Security settings)" must be enabled or injected input is ignored (`FAQ.md:154-164`).

---

## B. Tunnel

### B.1 Socket name

Device-side abstract unix socket `scrcpy_<scid as %08x>` (e.g. `scrcpy_1a2b3c4d`): client side `server.c:24,1050-1057`; server side `J/device/DesktopConnection.java:20,47-54` (`SOCKET_NAME_PREFIX + String.format("_%08x", scid)`). With `scid=-1` the name is plain `scrcpy`.

### B.2 Reverse (default) vs forward

Order of attempts: `adb reverse` first unless `--force-adb-forward`; if the `adb reverse` command itself fails (e.g. device attached over `adb connect`) it logs `'adb reverse' failed, fallback to 'adb forward'` and uses forward (`app/src/adb/adb_tunnel.c:124-145`, esp. 137-141; `FAQ.md:82-89`).

| | **reverse** (default) | **forward** (fallback) |
|---|---|---|
| Who listens | **client** on `127.0.0.1:<port>` (backlog 1) | **device** server (`LocalServerSocket(socketName)`) |
| Who connects | device server -> `connect(localabstract:scrcpy_xxxxxxxx)` | client -> `127.0.0.1:<port>` (through adb's forward listener) |
| Setup commands | `adb -s S reverse localabstract:scrcpy_<scid> tcp:<port>` (arg order is *remote then local*) then local `listen()` | `adb -s S forward tcp:<port> localabstract:scrcpy_<scid>` |
| Teardown | `adb -s S reverse --remove localabstract:scrcpy_<scid>` + close listen socket | `adb -s S forward --remove tcp:<port>` |
| `tunnel_forward` server key | omitted (default false) | `tunnel_forward=true` (sent because `server->tunnel.forward`, `server.c:324-326`) |
| Dummy byte | **never sent** | sent on the first socket (B.4) |
| Source | `adb.c:288-329`, `adb_tunnel.c:15-75`, `adb_tunnel.c:11-13` (`listen(..., backlog 1)`) | `adb.c:248-286`, `adb_tunnel.c:77-114` |

* Port selection: default range **27183:27199** (`app/meson.build:167-168`, `app/src/options.c:44-47`). Reverse: for each port, run `adb reverse`, then try to `listen`; on bind failure remove the reverse and try port+1 (`adb_tunnel.c:21-74`). Forward: try `adb forward` on each port until one succeeds (`adb_tunnel.c:85-113`). Host is always `127.0.0.1` (`net.h:43`, `server.c:629-632`; `tunnel_host`/`tunnel_port` params exist for remote adb servers).
* Tunnel is opened **before** the server is started (`server.c:1059-1064` then `1067`).
* Tunnel is closed as soon as all sockets are established, before the device name is read (`server.c:692-694`), and on any failure (`server.c:735-739`).

### B.3 Socket order (both modes)

The server always opens/accepts **video, then audio, then control**, skipping disabled ones (`J/device/DesktopConnection.java:56-101`; client mirrors it: reverse `server.c:604-627`, forward `server.c:647-681`). With `video=false,audio=false,control=true` the single socket is the control socket and is also the "first socket". Number of sockets = number of enabled streams (1-3).

* Reverse: server does `connect()` x N, client does `accept()` x N **in the same order** - identity of a socket is *by arrival order only*; there is no per-socket handshake telling you which is which (`DesktopConnection.java:91-101`, `server.c:604-627`).
* Forward: server `accept()` x N sequentially, client `connect()` x N in the same order (`DesktopConnection.java:64-90`, `server.c:639-681`).
* Control socket: client sets `TCP_NODELAY` on it (`server.c:684-690`).

### B.4 Dummy byte

* Sent **only** in forward mode, **once**, on the **first socket accepted** (video if enabled, else audio, else control): the server does `socket.getOutputStream().write(0)` right after `accept()` and sets `sendDummyByte=false` (`DesktopConnection.java:64-90`). Controlled by `send_dummy_byte` (default true).
* Why: with `adb forward` the client's TCP `connect()` to the local port succeeds immediately even if nothing listens on the device ("the connection may succeed even if the server behind the adb tunnel is not listening, so read one byte to detect a working connection", `server.c:466-483`; `doc/develop.md:333-336`).
* Client behaviour: connect, then `recv(1)`; if that fails (connection closed by adb because nothing is listening yet) -> close socket, sleep, retry (`server.c:466-483,485-516`). Only the first socket reads the dummy byte; the audio/control sockets are plain `connect()` (`server.c:651-681`).

### B.5 Detecting that the server is ready (client-side timing)

* **Reverse:** no polling. Client already listens; `accept()` blocks until the device connects or until the server process dies - `sc_server_on_terminated()` calls `sc_intr_interrupt()` so the blocking `accept()` returns (`server.c:744-757`, `net_intr.c:32-42`). **There is no timeout in stock scrcpy** for this accept. (**[INFERENCE]** a Qt client should add its own, e.g. 10-15 s, since a hung `adb shell` would otherwise wait forever.)
* **Forward:** retry loop `connect_to_server(attempts=100, delay=100 ms)` => up to ~10 s (+ per-attempt latency) (`server.c:639-641,485-516`). Each attempt uses a fresh socket; between attempts it sleeps 100 ms via a condvar that is also woken by stop/server-death (`server.c:91-103,506-513`). Loop aborts immediately if interrupted (`server.c:501-504`).

---

## C. Handshake bytes (first bytes after sockets are up)

Order of bytes on the **first socket** (normally video):

```
[dummy 0x00]          1 byte   forward mode only, first socket only      (B.4)
[device name]        64 bytes  if send_device_meta                      (C.1)
[codec meta]         12 bytes  (video) or 4 bytes (audio)  if send_codec_meta   (C.2)
[frame header+payload]*        repeated                                  (D)
```

Control socket, and audio socket when it is not first, carry **no** preamble: audio socket starts directly with its 4-byte codec id; control socket is empty until the first message in either direction.

### C.1 Device meta (64 bytes)

| Offset | Size | Field | Meaning | Source |
|---|---|---|---|---|
| 0 | 64 | `device_name` | UTF-8 `Build.MODEL`, truncated on a UTF-8 boundary to <= 63 bytes, NUL-padded | `J/device/DesktopConnection.java:155-165`, `J/device/Device.java:51-53`; client reads exactly 64 and force-terminates byte 63: `app/src/server.c:572-586`, `server.h:16` |

**There are no width/height in the 3.3.4 device meta** (older scrcpy had them; only the name remains - `doc/develop.md:338-340`). Written *after* all sockets are connected (`J/Server.java:104-108`), on `getFirstSocket()` (`DesktopConnection.java:118-126`). The client reads it from the first socket *after* closing the adb tunnel (`server.c:692-704`).

### C.2 Codec meta

**Video socket, 12 bytes** (`J/device/Streamer.java:47-56`; read by `app/src/demuxer.c:54-78,144-199`):

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 4 | `codec_id` u32 BE | see table below; **special: `0` = stream disabled by device, `1` = configuration error on device** (`Streamer.java:58-67`, `demuxer.c:152-164`) |
| 4 | 4 | `width` u32 BE | initial video width in pixels |
| 8 | 4 | `height` u32 BE | initial video height |

Width/height are sent **once**. If the device rotates / size changes, **no new codec meta is sent**; the encoder is reconfigured and a new CONFIG packet (new SPS) arrives (`J/video/SurfaceEncoder.java:76-92` - `headerWritten` guard, size re-read each loop). The decoder must re-detect size from the stream: stock client reads `AVFrame` size (`app/src/screen.c:624-652`).

**Audio socket, 4 bytes**: only `codec_id` u32 BE (`Streamer.java:38-45`; `J/audio/AudioEncoder.java:118`). `0` = audio disabled by device (e.g. Android < 11), `1` = config error (`AudioEncoder.java:207-211,269-276`, `AudioRawRecorder.java:30,42`). The C client treats audio failure as non-fatal unless `--require-audio` (`app/src/scrcpy.c:289-305`). Video demuxer asserts DISABLED can't happen (`scrcpy.c:279-280`).

### C.3 Codec id constants (u32 BE = 4 ASCII bytes)

| Codec | Value | ASCII | Source |
|---|---|---|---|
| H.264 | `0x68323634` | `h264` | `J/video/VideoCodec.java:9`, `app/src/demuxer.c:21` |
| H.265 | `0x68323635` | `h265` | `VideoCodec.java:10`, `demuxer.c:22` |
| AV1 | `0x00617631` | `\0av1` | `VideoCodec.java:12`, `demuxer.c:23` |
| Opus | `0x6f707573` | `opus` | `J/audio/AudioCodec.java:8`, `demuxer.c:24` |
| AAC | `0x00616163` | `\0aac` | `AudioCodec.java:9`, `demuxer.c:25` |
| FLAC | `0x666c6163` | `flac` | `AudioCodec.java:10`, `demuxer.c:26` |
| RAW (PCM s16le) | `0x00726177` | `\0raw` | `AudioCodec.java:11`, `demuxer.c:27,46-47` |

(Reserved: `0x00000000` disabled, `0x00000001` error - `demuxer.c:152-164`.)

---

## D. Video (and audio) packet framing (`send_frame_meta=true`, default)

Each packet is `12-byte header + payload`. Server: `J/device/Streamer.java:92-109`; client: `app/src/demuxer.c:12-17,80-135`.

| Offset | Size | Field | Layout |
|---|---|---|---|
| 0 | 8 | `pts_and_flags` u64 BE | bit **63** = **CONFIG**, bit **62** = **KEY_FRAME**, bits 61..0 = PTS in microseconds (`MediaCodec` `presentationTimeUs`). `Streamer.java:17-18`, `demuxer.c:14-17` (`PTS_MASK = (1<<62)-1`) |
| 8 | 4 | `packet_size` u32 BE | payload byte count (server never sends 0: `SurfaceEncoder.java:206`; client asserts non-zero, `demuxer.c:110`) |
| 12 | `packet_size` | payload | one `MediaCodec` output buffer |

* **CONFIG packet:** header word is exactly `0x8000000000000000` (PTS = 0, KEY flag never set on a config packet): `Streamer.java:95-98`. Client maps it to `pts = AV_NOPTS_VALUE` (`demuxer.c:123-127`). Non-config: `pts = word & PTS_MASK`, `KEY` bit -> keyframe flag (`demuxer.c:123-133`); `dts = pts` (`demuxer.c:133`).
* **H.264/H.265 config packet** = Annex-B parameter sets (SPS+PPS / VPS+SPS+PPS) from `BUFFER_FLAG_CODEC_CONFIG`. It is **not a frame**: the client **stores it and prepends it to the next non-config packet** (the following IDR) so the decoder gets SPS/PPS and the keyframe in one buffer (`app/src/packet_merger.c:19-52`; applied only for H.264/H.265 - `demuxer.c:226-258`). A newer config packet replaces a stored un-consumed one (`packet_merger.c:23-33`). This repeats after every encoder restart (rotation, size change, `RESET_VIDEO`, retry), each time with new SPS - a fresh decoder or SPS re-parse is needed when size changes.
* Non-H.26x codecs: config packets are *not* merged; the stock decoder simply drops config packets (`app/src/decoder.c:36-42`). Opus/FLAC config packets are trimmed server-side to the codec extradata first (`Streamer.java:69-76,111-189`). **[UNVERIFIED]** how AV1 decodes without the config packet (sequence header OBU is presumably in-band in the keyframe); not tested here - stay on H.264 for v1.
* Decoder setup mirrored from stock client: `AV_CODEC_FLAG_LOW_DELAY`, `pix_fmt=YUV420P`, width/height from codec meta (`demuxer.c:188-200`). Server encoder facts: repeat-previous-frame after 100 ms, I-frame interval 10 s, declared 60 fps (`SurfaceEncoder.java:31-32,261-268`) - so a static screen still produces a frame about every 100 ms and a keyframe at least every 10 s; there is **no** way to request a keyframe except `RESET_VIDEO` (E.18).

**`raw_stream=true`** (or the four `send_*=false`): no dummy byte, no device name, no codec id/size, no 12-byte headers - the video socket is a bare Annex-B elementary stream (H.264 with in-band SPS/PPS) that must be parsed with a stream parser (`Options.java:506-514`, `doc/develop.md:410-439`). Not recommended for this client: you lose PTS, device name, initial size and the config/keyframe flags.

---

## E. Control socket (client -> server)

Framing: each message is `type:u8` followed by a type-specific body; **no length prefix** and no terminator. Server reads with `DataInputStream` (`J/control/ControlMessageReader.java:25-62`). Client serializer: `app/src/control_msg.c:103-197`. A short/garbled message desynchronises the stream permanently; an **unknown type byte throws `ControlProtocolException`** (`ControlMessageReader.java:59-60`, ends the controller, which terminates the server - see H).

Limits: `CONTROL_MSG_MAX_SIZE = 1<<18` (256 KiB), `INJECT_TEXT_MAX_LENGTH = 300` bytes, `CLIPBOARD_TEXT_MAX_LENGTH = (1<<18) - 14` (`app/src/control_msg.h:15-19`, `ControlMessageReader.java:14-17`). Client truncates strings on a UTF-8 boundary (`control_msg.c:75-84`).

### E.0 Type table

| Type | Name (client enum / server const) | Body bytes | Source |
|---|---|---|---|
| **0** | INJECT_KEYCODE | 13 | `control_msg.h:28`, `ControlMessage.java:10` |
| **1** | INJECT_TEXT | 4+len | `control_msg.h:29`, `ControlMessage.java:11` |
| **2** | INJECT_TOUCH_EVENT | 31 | `...:30`, `:12` |
| **3** | INJECT_SCROLL_EVENT | 20 | `...:31`, `:13` |
| **4** | BACK_OR_SCREEN_ON | 1 | `...:32`, `:14` |
| **5** | EXPAND_NOTIFICATION_PANEL | 0 | `...:33`, `:15` |
| **6** | EXPAND_SETTINGS_PANEL | 0 | `...:34`, `:16` |
| **7** | COLLAPSE_PANELS | 0 | `...:35`, `:17` |
| **8** | GET_CLIPBOARD | 1 | `...:36`, `:18` |
| **9** | SET_CLIPBOARD | 13+len | `...:37`, `:19` |
| **10** | SET_DISPLAY_POWER (3.x name; formerly SET_SCREEN_POWER_MODE) | 1 | `...:38`, `:20` |
| **11** | ROTATE_DEVICE | 0 | `...:39`, `:21` |
| **12** | UHID_CREATE | variable | `...:40`, `:22` |
| **13** | UHID_INPUT | 4+size | `...:41`, `:23` |
| **14** | UHID_DESTROY | 2 | `...:42`, `:24` |
| **15** | OPEN_HARD_KEYBOARD_SETTINGS | 0 | `...:43`, `:25` |
| **16** | START_APP | 1+len | `...:44`, `:26` |
| **17** | RESET_VIDEO | 0 | `...:45`, `:27` |

Messages 0-17 are all the types in 3.3.4 (reader switch `ControlMessageReader.java:27-61`).

### E.1 INJECT_KEYCODE (type 0) - 14 bytes total

`control_msg.c:107-112`, `ControlMessageReader.java:64-70`

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | type = 0 | |
| 1 | 1 | `action` u8 | `0` DOWN, `1` UP (`2` MULTIPLE exists in the enum, not used) - `app/src/android/input.h:95-109` |
| 2 | 4 | `keycode` i32 | Android `AKEYCODE_*` (E.19) |
| 6 | 4 | `repeat` u32 | stock client: 0 for first press; increments on held-key repeats if `forward_key_repeat` (default true): `keyboard_sdk.c:281-288`, `options.c:90` |
| 10 | 4 | `metastate` i32 | Android `META_*` flags (E.20) |

Each key press = a DOWN message and, later, a separate UP message.

### E.2 INJECT_TEXT (type 1)

`control_msg.c:113-117`, `ControlMessageReader.java:98-101`

| Off | Size | Field |
|---|---|---|
| 0 | 1 | type = 1 |
| 1 | 4 | `len` u32 (<= 300) |
| 5 | len | UTF-8 text (no NUL) |

Server injects char-by-char through `KeyCharacterMap.VIRTUAL_KEYBOARD`, with a small accent-decomposition table; chars it cannot map are skipped with a warning (`Controller.java:349-376`, `control/KeyComposition.java`). **Not an IME**: effectively ASCII + a few accented chars; CJK etc. will not work (`FAQ.md:167-178`). Stock "mixed" key mode sends letters/space as keycodes and everything else as text (`keyboard_sdk.c:172-176,298-328`; default `options.c:84`).

### E.3 INJECT_TOUCH_EVENT (type 2) - 32 bytes total

`control_msg.c:118-127`, `ControlMessageReader.java:103-111`

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | type = 2 | |
| 1 | 1 | `action` u8 | Android `MotionEvent` action: `0` DOWN, `1` UP, `2` MOVE, `3` CANCEL, `7` HOVER_MOVE (others legal; values E.21) |
| 2 | 8 | `pointer_id` u64 | see section G (`-1` mouse, `-2` generic finger, `-3` virtual finger, or a real finger id) |
| 10 | 4 | `x` i32 | in **video frame pixels** (not device pixels) |
| 14 | 4 | `y` i32 | in video frame pixels |
| 18 | 2 | `screen_width` u16 | **current decoded video width** |
| 20 | 2 | `screen_height` u16 | current decoded video height |
| 22 | 2 | `pressure` u16 | unsigned fixed point: `u = f * 65536`, clamped to 0xFFFF for f=1.0 (`binary.h:66-78`); server decodes `0xFFFF -> 1.0f else v/65536` (`J/util/Binary.java:22-26`). Stock: DOWN/MOVE 1.0, UP 0.0 (`mouse_sdk.c:75,96`, `input_manager.c:345`) |
| 24 | 4 | `action_button` i32 | `MotionEvent.BUTTON_*` of the button that changed (0 for finger) |
| 28 | 4 | `buttons` i32 | current button state bitmask (0 for finger) |

**Position rule (important):** the server compares `(screen_width, screen_height)` with its current video size and **silently drops the event if they differ** (`J/control/PositionMapper.java:34-40`, used from `Controller.java:386-397`). So always send the size of the most recently decoded frame, and after a rotation events built from the old frame size are discarded - this is by design.

`BUTTON_*` bits: PRIMARY `1<<0`, SECONDARY `1<<1`, TERTIARY `1<<2`, BACK `1<<3`, FORWARD `1<<4` (`app/src/android/input.h:693-703`). Server maximum simultaneous pointers = **10**; the 11th gets "Too many pointers" and is ignored (`J/control/PointersState.java:12,97-106`, `Controller.java:419-423`). Server maps each `pointer_id` to the lowest free local id in [0,9] (`PointersState.java:84-116`) and converts DOWN/UP on non-first pointers into `POINTER_DOWN/UP | index<<8` itself (`Controller.java:445-456`) - **the client sends plain DOWN/UP/MOVE for every finger**.

### E.4 INJECT_SCROLL_EVENT (type 3) - 21 bytes total

`control_msg.c:128-141`, `ControlMessageReader.java:113-120`

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | 1 | type = 3 | |
| 1 | 4 | `x` i32 | frame pixels |
| 5 | 4 | `y` i32 | |
| 9 | 2 | `screen_width` u16 | same size-match rule as E.3 |
| 11 | 2 | `screen_height` u16 | |
| 13 | 2 | `hscroll` i16 | signed fixed point: client clamps the float to [-16,16], divides by 16 to [-1,1], then `i = f * 32768` capped at 0x7FFF (`control_msg.c:130-139`, `binary.h:80-93`); server `value==0x7FFF ? 1 : v/32768`, then `* 16` (`ControlMessageReader.java:115-117`, `Binary.java:34-37`) |
| 15 | 2 | `vscroll` i16 | same encoding. Stock client passes SDL's precise wheel delta unchanged: positive = scroll up (`input_manager.c:897-905`, `mouse_sdk.c:112-120`) |
| 17 | 4 | `buttons` i32 | current mouse button mask |

Server builds an `ACTION_SCROLL` with `AXIS_HSCROLL/VSCROLL` (`Controller.java:519-542`).

### E.5 BACK_OR_SCREEN_ON (type 4) - 2 bytes

`control_msg.c:142-144`. Body: `action` u8 (0 DOWN, 1 UP). Server: if screen on (or virtual display) inject BACK with that action; if screen off, on DOWN press+release POWER, ignore UP (`Controller.java:554-571`). Stock right-click default sends DOWN then UP of this message (`input_manager.c:755-758`).

### E.6/E.7/E.8 EXPAND_NOTIFICATION_PANEL (5), EXPAND_SETTINGS_PANEL (6), COLLAPSE_PANELS (7)

1 byte each (type only) - `control_msg.c:185-192`, handled `Controller.java:293-301`. Stock: button-5 click = expand notification panel, double-click = settings panel (`input_manager.c:770-778`).

### E.9 GET_CLIPBOARD (type 8) - 2 bytes

`control_msg.c:145-147`. Body `copy_key` u8: `0` NONE, `1` COPY, `2` CUT (`control_msg.h:48-52`, `ControlMessage.java:31-33`). Server (Android >= 7) injects COPY/CUT first when asked, then - **only if `clipboard_autosync=false`** - replies with a CLIPBOARD device message; with autosync on, the reply arrives through the normal clipboard-listener push (`Controller.java:573-591`).

### E.10 SET_CLIPBOARD (type 9) - 14 + len bytes

`control_msg.c:148-153`, `ControlMessageReader.java:132-137`

| Off | Size | Field |
|---|---|---|
| 0 | 1 | type = 9 |
| 1 | 8 | `sequence` u64 (0 = no ack wanted; stock starts at 1: `input_manager.c:48`) |
| 9 | 1 | `paste` u8 (0/1): if 1 and Android >= 7, device presses PASTE after setting |
| 10 | 4 | `len` u32 (<= 262130) |
| 14 | len | UTF-8 text |

Server sets clipboard, optionally injects `KEYCODE_PASTE`, then if `sequence != 0` replies ACK_CLIPBOARD(sequence) (`Controller.java:593-613`). The ack lets the stock client delay a following Ctrl+V (`input_manager.c:564-591`; SDK mode does not wait, `keyboard_sdk.c:274-277`).

### E.11 SET_DISPLAY_POWER (type 10) - 2 bytes

`control_msg.c:154-156`. Body `on` u8 (1 = display on, 0 = off). Turns the *physical display* off/on while mirroring continues; if turned off, the server tells the CleanUp helper to restore it on exit (`Controller.java:736-749`). While off, UP of POWER/WAKEUP key re-schedules display-off after 200 ms (`Controller.java:341-347,547-552`). Stock: MOD+o (off) / MOD+Shift+o (on) (`input_manager.c:431-436`).

### E.12 ROTATE_DEVICE (type 11) - 1 byte

`control_msg.c:188`; `Controller.java:313-315` (`Device.rotateDevice(displayId)`). **[UNVERIFIED]** exact Android mechanism (not read).

### E.13-E.15 UHID (types 12, 13, 14)

`control_msg.c:157-180`, reader `ControlMessageReader.java:144-162`.

UHID_CREATE (12): `[0]type; [1..2] id u16; [3..4] vendor_id u16; [5..6] product_id u16; [7] name_len u8 (<=127); [8..] name bytes; then report_desc_size u16; report_desc bytes`. Stock client sends `vendor_id=0, product_id=0, name=NULL (len 0)` (`app/src/uhid/keyboard_uhid.c:149-154`, `mouse_uhid.c:88-93`, `control_msg.c:76-80,95-101`).
UHID_INPUT (13): `[0]type; [1..2] id u16; [3..4] size u16; [5..] data` (stock `SC_HID_MAX_SIZE = 15`, `hid/hid_event.h:9`).
UHID_DESTROY (14): `[0]type; [1..2] id u16`.
Stock ids: keyboard `1`, mouse `2`, gamepads `3..` (`hid_keyboard.h:18`, `hid_mouse.h:9`, `hid_gamepad.h:13`). Server opens `/dev/uhid` (`J/control/UhidManager.java:58-86`). CREATE and DESTROY must never be dropped, even under queue pressure (`control_msg.c:327-335`). UHID gives physical-keyboard semantics (no text-injection limit) but needs `/dev/uhid` access on the device (`UhidManager.java:58-60`); minimum Android level **[UNVERIFIED]**; out of scope for v1.

### E.16 OPEN_HARD_KEYBOARD_SETTINGS (type 15) - 1 byte

Server starts intent `android.settings.HARD_KEYBOARD_SETTINGS` (`Controller.java:325-326,615-618`).

### E.17 START_APP (type 16) - 2 + len bytes

`control_msg.c:181-184`, `ControlMessageReader.java:164-167`. Body: `[1] name_len u8 (<=255); [2..] UTF-8 name`. Name grammar (server): optional leading `+` = force-stop before start; then either a package name, or `?` + substring to search app labels (must match exactly one app) (`Controller.java:653-694`). Runs on a worker thread (`Controller.java:644-651`). Stock enumerates with `list_apps=true`.

### E.18 RESET_VIDEO (type 17) - 1 byte

`control_msg.c:190`; `Controller.java:331-333,751-756` -> `surfaceCapture.requestInvalidate()` -> capture reset -> `signalEndOfInputStream()` on the running encoder (`J/video/CaptureReset.java:18-36`, `ScreenCapture.java:216-218`) -> encode loop restarts (`SurfaceEncoder.java:76-142`) -> **new CONFIG packet + fresh keyframe**. This is the client's resync/keyframe-request primitive. (Last inference step "a new IDR follows" is **[INFERENCE]** from MediaCodec restart; not separately asserted in source.)

### E.19 Android keycodes the client must send (`app/src/android/keycodes.h`)

| Name | Value | Line | Name | Value | Line |
|---|---|---|---|---|---|
| UNKNOWN | 0 | 28 | DEL (backspace) | 67 | 181 |
| HOME | 3 | 41 | ESCAPE | 111 | 303 |
| BACK | 4 | 43 | FORWARD_DEL | 112 | 306 |
| 0..9 | 7..16 | 49..67 | MOVE_HOME / MOVE_END | 122 / 123 | 328 / 332 |
| DPAD_UP/DOWN/LEFT/RIGHT/CENTER | 19/20/21/22/23 | 74-86 | PAGE_UP / PAGE_DOWN | 92 / 93 | 236 / 238 |
| VOLUME_UP / VOLUME_DOWN | 24 / 25 | 89 / 92 | INSERT | 124 | 335 |
| POWER | 26 | 94 | ALT_LEFT / SHIFT_LEFT | 57 / 59 | 157 / 161 |
| A..Z | 29..54 | 101..151 | CTRL_LEFT / CTRL_RIGHT | 113 / 114 | 308 / 310 |
| TAB | 61 | 165 | META_LEFT | 117 | 316 |
| SPACE | 62 | 167 | NUMPAD_ENTER | 160 | 412 |
| ENTER | 66 | 178 | APP_SWITCH | 187 | 491 |
| MENU | 82 | 215 | SLEEP / WAKEUP | 223 / 224 | 580 / 584 |
| SEARCH | 84 | 219 | CUT / COPY / PASTE | 277 / 278 / 279 | 728 / 730 / 732 |

The stock SDL->Android key map is `app/src/keyboard_sdk.c:29-194` (special keys + nav keys always; letters/space unless in text-only mode; digits/punctuation only in "raw" mode).

### E.20 Meta-state flags (`app/src/android/input.h:26-80`)

`SHIFT_ON 0x1`, `ALT_ON 0x2`, `SYM_ON 0x4`, `FUNCTION_ON 0x8`, `ALT_LEFT_ON 0x10`, `ALT_RIGHT_ON 0x20`, `SHIFT_LEFT_ON 0x40`, `SHIFT_RIGHT_ON 0x80`, `CTRL_ON 0x1000`, `CTRL_LEFT_ON 0x2000`, `CTRL_RIGHT_ON 0x4000`, `META_ON 0x10000`, `META_LEFT_ON 0x20000`, `META_RIGHT_ON 0x40000`, `CAPS_LOCK_ON 0x100000`, `NUM_LOCK_ON 0x200000`, `SCROLL_LOCK_ON 0x400000`. The stock client also sets the generic `*_ON` bit whenever a left/right bit is set (`keyboard_sdk.c:196-251`).

### E.21 Motion-event action values (`app/src/android/input.h:200-278`)

`DOWN 0`, `UP 1`, `MOVE 2`, `CANCEL 3`, `OUTSIDE 4`, `POINTER_DOWN 5`, `POINTER_UP 6`, `HOVER_MOVE 7`, `SCROLL 8`, `HOVER_ENTER 9`, `HOVER_EXIT 10`, `BUTTON_PRESS 11`, `BUTTON_RELEASE 12`; action mask `0xFF`, pointer-index mask `0xFF00`, shift 8 (`input.h:195-208`). A client should only ever emit `0,1,2,7` (+`3`).

### E.22 Client-side queueing facts worth copying

Send thread + queue: limit 60 messages; above that **droppable** messages are discarded, UHID_CREATE/DESTROY are never dropped (`app/src/controller.c:7-8,92-124`, `control_msg.c:327-335`). Each message is serialised into one buffer and written with a single `send_all` (`controller.c:126-144`).

---

## F. Device -> client messages (control socket)

Same socket, opposite direction. Framing is type byte + body, big-endian. Server writer: `J/control/DeviceMessageWriter.java:22-52`; client parser (incremental, returns 0 = "need more bytes", -1 = fatal): `app/src/device_msg.c:10-78`. Types: `DeviceMessage.java:5-7`, `app/src/device_msg.h:107-111`. Max size 256 KiB (`device_msg.h:103-105`); the client keeps a 256 KiB accumulation buffer and re-parses from the head (`receiver.c:180-200`). Unknown type -> `-1`, "cannot recover" (`device_msg.c:74-77`).

| Type | Name | Layout | Source |
|---|---|---|---|
| **0** | CLIPBOARD | `[0]=0; [1..4] len u32; [5..] UTF-8 text (<= 262139 bytes)`. Pushed when device clipboard changes (if `clipboard_autosync`) or on GET_CLIPBOARD (autosync off) | `device_msg.c:19-40`, `DeviceMessageWriter.java:26-32`, `Controller.java:119-132,573-591` |
| **1** | ACK_CLIPBOARD | `[0]=1; [1..8] sequence u64` (echo of the SET_CLIPBOARD sequence; only sent when sequence != 0) | `device_msg.c:41-48`, `DeviceMessageWriter.java:33-35`, `Controller.java:606-610` |
| **2** | UHID_OUTPUT | `[0]=2; [1..2] id u16; [3..4] size u16; [5..] data` (HID output report, e.g. keyboard LEDs) | `device_msg.c:49-73`, `DeviceMessageWriter.java:36-40`, `UhidManager.java:96-103,120-` |

The server also suppresses echoing a clipboard it just set itself (`isSettingClipboard`, `Controller.java:122-126,593-599`), so there is no clipboard ping-pong. Client side: stock sets the computer clipboard only if different (`receiver.c:44-61`).

---

## G. Pointer ids and mouse->touch mapping

### G.1 Constants

| Constant | Value (u64) | Meaning | Source |
|---|---|---|---|
| `POINTER_ID_MOUSE` | `0xFFFFFFFFFFFFFFFF` (-1) | real mouse | `control_msg.h:21`, server `Controller.java:69` |
| `POINTER_ID_GENERIC_FINGER` | `0xFFFFFFFFFFFFFFFE` (-2) | a mouse acting as a finger | `control_msg.h:22` |
| `POINTER_ID_VIRTUAL_FINGER` | `0xFFFFFFFFFFFFFFFD` (-3) | the extra pinch/rotate finger | `control_msg.h:24-25` |
| real touch | SDL `fingerId` (any other value) | passed through unchanged | `input_manager.c:683-692` |

Server only special-cases `-1`; every other id is just a key for its pointer table (`PointersState.java:64-72,97-116`).

### G.2 Server rule: finger vs mouse (`Controller.java:428-442`)

* `pointer_id == -1` **and** (`action == HOVER_MOVE` **or** `(action_button|buttons)` contains any button other than PRIMARY): inject as `TOOL_TYPE_MOUSE` / `SOURCE_MOUSE` (with BUTTON_PRESS/RELEASE synthesis for API >= 23, `Controller.java:458-512`).
* Otherwise (plain left button via id -1, id -2, id -3, real fingers): inject as `TOOL_TYPE_FINGER` / `SOURCE_TOUCHSCREEN`; `buttons` forced to 0 (`Controller.java:435-441`).

So a plain left-click is just DOWN/MOVE/UP with `pointer_id=-1` and behaves like a finger on the server. What the stock client puts in the button fields: DOWN has `action_button=PRIMARY`, `buttons=PRIMARY` (state is updated *before* sending a press, `input_manager.c:808-811`); MOVE has `buttons=PRIMARY`, `action_button=0` (`mouse_sdk.c:68-78`); UP has `action_button=PRIMARY`, `buttons=0` (state is cleared *before* sending a release, `input_manager.c:733-736`).

### G.3 Stock client mouse mapping (SDK mouse mode)

* **Left button down/up** -> INJECT_TOUCH DOWN/UP, `pointer_id=-1` (or `-2` when a virtual finger is active, G.4), pressure 1.0 / 0.0, `action_button`=PRIMARY, `buttons`=current state (`mouse_sdk.c:85-105`, `input_manager.c:808-828`).
* **Move with a button down** -> MOVE, pressure 1.0, `buttons`=state; **move with no button** -> `HOVER_MOVE` (action 7), id -1, `buttons=0` (hover is on by default, `options.c:109`, `mouse_sdk.c:58-83`, `cli.c:2442` `--no-mouse-hover`).
* **Wheel** -> INJECT_SCROLL at the *current* mouse position (E.4; `input_manager.c:883-912`).
* **Secondary clicks are shortcuts by default in SDK mode** (`cli.c:2964-2996`, `input_manager.c:697-714,742-783`), swapped when Shift is held (secondary binding set is "forward all clicks"):

| Click | Default (no Shift) | With Shift |
|---|---|---|
| right (button 3) | BACK_OR_SCREEN_ON DOWN/UP (E.5) | forwarded as a real mouse click (`pointer_id=-1`, `action_button=SECONDARY`) |
| middle (2) | `INJECT_KEYCODE HOME` DOWN/UP | forwarded (`TERTIARY`) |
| X1 / "4th" | `INJECT_KEYCODE APP_SWITCH` DOWN/UP | forwarded (`BACK`) |
| X2 / "5th" | EXPAND_NOTIFICATION_PANEL on DOWN (EXPAND_SETTINGS_PANEL if `clicks>=2`) | forwarded (`FORWARD`) |

Android button mapping: left `PRIMARY`, right `SECONDARY`, middle `TERTIARY`, X1 `BACK`, X2 `FORWARD` (`mouse_sdk.c:15-34`). Shortcut keys send `metastate=0, repeat=0` (`input_manager.c:51-69`).

### G.4 Ctrl/Shift + left-click "virtual finger" (pinch / rotate / tilt)

When the left button goes down with Ctrl or Shift held (and no vfinger active), the stock client (`input_manager.c:813-880`, comment block 836-855, helper `333-366`):

1. Sends the real click with `pointer_id = -2` (GENERIC_FINGER) instead of `-1`.
2. Immediately sends a second DOWN with `pointer_id = -3`, pressure 1.0, `action_button=0`, `buttons=0`, at the point mirrored through the frame centre: `x' = invert_x ? W - x : x`, `y' = invert_y ? H - y : y` (`W,H` = frame size).
3. On every mouse motion until left-up, sends MOVE for id `-2` (the real pointer, `input_manager.c:640-650`) **and** MOVE for id `-3` at the mirrored point (`input_manager.c:655-664`).
4. On left-up sends UP for id `-2` (real) and UP for id `-3` (pressure 0.0).

Mirror table (`input_manager.c:861-868`):

| Ctrl | Shift | invert_x | invert_y | Gesture |
|---|---|---|---|---|
| 0 | 0 | 0 | 0 | (not a vfinger) |
| 0 | 1 | 1 | 0 | vertical tilt |
| 1 | 0 | 1 | 1 | rotate / pinch (point mirror about centre) |
| 1 | 1 | 0 | 1 | horizontal tilt |

Vfinger is never used in "relative mouse mode" (`input_manager.c:830-834`). Real touchscreen events use SDL finger ids and normalised pressure (`input_manager.c:667-695`, `mouse_sdk.c:127-146`).

### G.5 Coordinate conversion in the stock client

`window pixels -> frame pixels`: subtract the letterbox rect origin, scale by `content_size / rect size`, then apply the inverse of the client-side display orientation (0/90/180/270/flips) (`app/src/screen.c:875-929`). No clamping is done by the client; **[UNVERIFIED]** whether the server clamps out-of-range points (AffineMatrix not read) - clamp on your side to `[0, W-1] x [0, H-1]`.

---

## H. Cleanup and shutdown

### H.1 What the server does when sockets die

* Controller thread: `controlChannel.recv()` throwing `IOException` is "expected on close" -> loop ends -> `finally` closes UHID devices and calls `listener.onTerminated(true)` (**fatal**) (`Controller.java:223-240,258-265`). Video thread: broken pipe is expected; `finally` -> `listener.onTerminated(true)` (**fatal**) (`SurfaceEncoder.java:288-310`). Audio threads report non-fatal (`AudioEncoder.java:169`, `AudioRawRecorder.java:80`).
* `Completion.addCompleted(fatal)` quits the main Looper as soon as **any** fatal termination arrives or all processors finish (`J/Server.java:47-64`). Then: `cleanUp.interrupt()`, stop each processor, `connection.shutdown()` (shutdownInput/Output on each socket), join, `connection.close()`, and finally `System.exit(status)` (`Server.java:169-194,212-225`).
* **Consequence: closing either the video socket or the control socket tears down the entire server session.** Closing only the audio socket does not.

### H.2 Device-side restoration (`cleanup=true`, default)

Performed by the helper process after the server dies (`CleanUp.java:188-270`): (a) if `show_touches` had been turned on by us and was previously off -> set `show_touches=0`; (b) if `stay_awake` changed `stay_on_while_plugged_in` -> restore old value; (c) restore `screen_off_timeout`; (d) restore display IME policy; (e) then, **if the screen is on**: if `power_off_on_close` -> power the screen off, else if the display had been turned off by SET_DISPLAY_POWER(off) -> turn it back on (`CleanUp.java:257-267`, flag fed by `Controller.java:744-747` through `CleanUp.java:169-173`); finally `System.exit(0)`. The helper also deletes the pushed jar (`CleanUp.java:195`). Applies/restores happen only if the option was requested - see A.4 note 1.

### H.3 What the stock client does (`app/src/scrcpy.c:958-1068`, `server.c:1100-1147`)

1. Stop controller, recorder, screen; `sc_server_stop()` (`scrcpy.c:983-999`).
2. Server thread wakes, **interrupts the sockets**: `net_interrupt()` = `shutdown(SHUT_RDWR)` on Linux, or `close()` on Windows/macOS where shutdown does not wake blocked `accept/read` (`server.c:1107-1122`, `app/src/util/net.c:240-252`, `net.h:20-30`). Order: video, audio, control.
3. Watchdog: wait **1 s** (`WATCHDOG_DELAY`, `server.c:1124-1127`) for the `adb shell` process to exit by itself; if not, **kill the local `adb shell` process** (`sc_process_terminate`, `TerminateProcess` on Windows - `server.c:1129-1138`, `sys/win/process.c:221-223`). It never sends a kill to `app_process` on the device (**[UNVERIFIED]** whether adbd then kills it; the CleanUp helper survives by design via `setsid()`).
4. Join threads; free sockets (`sc_server_destroy` closes sockets, `server.c:1181-1200`); optionally `adb kill-server` if `--kill-adb-on-close` (`server.c:931-938,1145`).

**Recommended Qt shutdown order** (derived): close control + video sockets (graceful), wait <= 1 s for the `adb shell` QProcess to finish, then `kill()` it; `adb forward/reverse --remove` was already done at connect time (B.2).

---

## I. Audio (brief, later phase)

* Socket opened second (after video, before control); handshake = 4-byte codec id only (C.2). Frames use the same 12-byte header with the same CONFIG/KEY bits (`Streamer.java:78-82`; client demuxer is shared, `demuxer.c`). Server sends audio only on Android >= 11 (else writes codec id 0, `AudioEncoder.java:207-211`).
* Fixed format: **48000 Hz, stereo, 16-bit PCM** input to the encoder (`J/audio/AudioConfig.java:5-16`); the client **hard-codes** 48 kHz stereo (and `S16` for FLAC) in the decoder context because codec meta has no audio parameters (`demuxer.c:201-215`).
* Default codec **opus**, default bitrate **128000** (`Options.java:31,36`). Opus config packet is trimmed to the `OpusHead` extradata (`Streamer.java:111-152`); FLAC similarly (`154-189`). AAC supported. `raw` = uncompressed PCM s16le packets (client maps to `AV_CODEC_ID_PCM_S16LE`, `demuxer.c:46-47`; raw recorder `J/audio/AudioRawRecorder.java:46-55`).
* Opus/FLAC encoder PTS are regenerated from wall-clock time (`AudioEncoder.java:222-226`) - do not assume PTS == sample count.
* Sources: `output` default (REMOTE_SUBMIX, mutes device speaker on some Androids), `playback` (+`audio_dup`), `mic`, ... (`AudioSource.java:8-18`).
* Android 11 requires the device unlocked / app foreground to start capture (`J/audio/AudioDirectCapture.java:57-90`, `doc/audio.md:7`).

---

## J. What QtScrcpy does differently

Cloned for reference: `reference/QtScrcpy` (`f90e2259ea6745c30fc242f501a0210771288f8a`, 2026-09-24) and its submodule `reference/QtScrcpyCore` (`9e388b8aa48e4e1c2cfdef408ef00c4c6b45c921` = the exact pin in `QtScrcpy/QtScrcpyCore`, `git ls-tree`, `2026-08-08 "feat: flex"`). All the protocol code lives in **QtScrcpyCore**.

**Verdict: QtScrcpy targets a different, newer ("scrcpy 4.x") protocol and ships a custom server build. It is NOT a drop-in reference for stock server 3.3.4 handshake/video framing. It is a decent cross-check only for the control-message wire layouts that are unchanged.**

| Topic | Stock 3.3.4 (this doc) | QtScrcpyCore | Evidence |
|---|---|---|---|
| Version string sent to server | `3.3.4` | **`"4.1"`** | `QtScrcpyCore/include/QtScrcpyCoreDef.h:40`, `src/device/server/server.h:47`, `server.cpp:138` |
| Server jar | stock release jar (90,980 B, SHA-256 `8588238c...303079e`, contains `send_codec_meta`) | bundled `src/third_party/scrcpy-server`, 733,706 B, **custom/forked**: option strings in `classes.dex` include `flex_display`, `keep_active`, `send_stream_meta`, `camera_torch`, `camera_zoom`, `ignore_video_encoder_constraints`; it has **no** `send_codec_meta` | binary inspected with a zip/regex scan of `classes.dex` (stock jar from `third_party/scrcpy-server/scrcpy-server-v3.3.4`) |
| Extra server options it passes | - | `flex_display=true`, `keep_active=true` (non-upstream) | `server.cpp:181,208` |
| Handshake after dummy byte | 64-byte name, then 12-byte codec meta `[codec][w][h]` | 64-byte name + **16 bytes** `[codec u32][flags u32][width u32][height u32]` ("scrcpy 4.x ... session metadata (flags, width, height)") | `server.cpp:11-12,371-398` (`VIDEO_META_LENGTH 16`, w/h read at +8/+12) |
| Frame header flag bits | CONFIG=bit63, KEY=bit62, PTS 62 bits | **SESSION=bit63, CONFIG=bit62, KEY=bit61**, PTS 61 bits; a header with SESSION set is an in-stream *size-change record* (`width`=bytes 4..7, `height`=bytes 8..11, not a packet) | `src/device/demuxer/demuxer.cpp:10-14,218-247` |
| Codec | multi-codec (h264/h265/av1) | hard-coded H.264 + `av_parser`, own packet re-assembly | `demuxer.cpp:124-150,277-300` |
| Dummy byte | first socket only | (forward mode) reads 1 byte on **video and control** sockets | `server.cpp:462,481` |
| Pointer ids | `-1 mouse, -2 finger, -3 virtual finger` | `-1 mouse, -2 finger, -3 VIRTUAL_MOUSE, -4 VIRTUAL_FINGER`; `InputConvertNormal` uses GENERIC_FINGER | `controller/inputconvert/controlmsg.h:21-26`, `inputconvertnormal.cpp:48-59` |
| Extra control types | 0-17 | adds `CAMERA_SET_TORCH=18`, `CAMERA_ZOOM_IN=19`, `CAMERA_ZOOM_OUT=20`, `RESIZE_DISPLAY=21`, `SCAN_FILE=22` (not in 3.3.4; a stock 3.3.4 server would throw on these) | `controlmsg.h:32-55`, `controlmsg.cpp:228-256` |
| Audio | supported | `audio=false` hard-coded | `server.cpp:220` |
| Tunnel/connect logic | per this doc | same reverse/forward idea; forward retry timer is 300 ms (the comment says 100 ms), max 30 tries; reverse accept-timeout timer 1 s | `server.cpp:14,403,417,429-500` |

Control message **layouts** for types 0-11 and 15-17 (keycode, text, touch, scroll, back-or-screen-on, clipboard, display power, start_app) match 3.3.4 byte-for-byte (`controlmsg.cpp:167-256` vs `control_msg.c:103-197`), including u16 fixed-point pressure and i16 scroll. UHID types 12-14 are reserved (enum jumps to 15 at `controlmsg.h:47`).

**License:** QtScrcpy and QtScrcpyCore are Apache-2.0 (`QtScrcpy/LICENSE:1-3,189-190` "Copyright (C) 2019-2025 Rankun"; README states "it uses the same license as scrcpy", `QtScrcpy/README.md:304-319`; `QtScrcpyCore/LICENSE`). scrcpy itself is Apache-2.0 (`reference/scrcpy/LICENSE`, "Copyright (C) 2018-2025 Romain Vimont"). Note QtScrcpyCore also bundles FFmpeg DLLs, adb and a modified server jar under their own licenses - do not copy those.

---

## K. Open questions / things not verified

1. AV1 end-to-end (config packet is discarded by the stock decoder; assumed in-band sequence header) - **[UNVERIFIED]**.
2. Whether the server clamps out-of-range touch coordinates (client should clamp) - `AffineMatrix`/`Device.injectEvent` not read.
3. Exact semantics of `ROTATE_DEVICE` on all Android versions; whether killing the host `adb shell` process terminates `app_process` on the device.
4. Whether the device-side `adb reverse` connect is visible as an error to the client when nothing listens (client has no timeout on `accept()`).
5. The upstream master branch (post-3.3.4) protocol - only inferred from QtScrcpy's usage; never read upstream master.
6. No live device was used; everything is from source reading plus a static scan of two jars.
