# scrcpy 3.3.4 captured fixtures (Pixel 8 Pro, Android 16)

Captured with `tools/capture_fixture.py`: `max_size=480 video_bit_rate=1000000 max_fps=30 audio=false control=true tunnel_forward=true`, forward tunnel over `adb connect 192.168.1.190:5555`. `scrcpy-3.3.4-handshake.bin` = the first 77 bytes (dummy 0x00 + 64-byte name + 12-byte codec meta) of the H.264 capture. Files contain the stream starting AFTER the dummy byte (name first), except the handshake file which includes it.

## H.264 fixture: `scrcpy-3.3.4-h264-480p.bin` (100946 bytes)
- Device name string: `Pixel 8 Pro`
- Codec id: `0x68323634` = `h264`
- Initial width x height (codec meta): 216 x 480
- Total packets: 85 (config: 3, key frames: 3)
- PTS range (non-config): 1344034052811 .. 1344042632128 us (span 8.579 s; PTS is device-uptime based, not zero-based; monotonic)
- CONFIG packets (index, payload size): [(0, 29), (13, 29), (67, 29)]
- KEY frames (index, size): [(1, 6548), (14, 136), (68, 138)]
- Trailing bytes after last whole packet: 0

First 6 packets:

| idx | config | key | pts (us) | size | first 8 payload bytes |
|---|---|---|---|---|---|
| 0 | yes | no | 0 | 29 | `000000016764001e` |
| 1 | no | yes | 1344034052811 | 6548 | `0000000165b84fb4` |
| 2 | no | no | 1344034152811 | 341 | `0000000121e2233f` |
| 3 | no | no | 1344034252811 | 1196 | `0000000121e424c4` |
| 4 | no | no | 1344034352811 | 918 | `0000000121e6254e` |
| 5 | no | no | 1344034452811 | 1203 | `0000000121e8227f` |

SPS-decoded size of each CONFIG packet (verification by parsing the SPS):
- packet 0: 216x480, payload `000000016764001eacb41c1ef2f35060606078a1550000000168ee0d8b`
- packet 13: 480x216, payload `000000016764001eacb40f0efcb35060606078a1550000000168ee0d8b`
- packet 67: 216x480, payload `000000016764001eacb41c1ef2f35060606078a1550000000168ee0d8b`

Rotation: the three CONFIG payloads differ; packet 13 (after the first ROTATE_DEVICE) is a landscape SPS, packet 67 (after the second) is back to the original portrait SPS (identical bytes to packet 0). Each config is followed immediately by a key frame (packets 1, 14, 68). Codec meta width/height is NOT re-sent; the size change is only visible in the new SPS. Rotation was honoured by the phone (server log: `Device rotation requested: landscape` / `portrait`). Capture timeline: ROTATE sent at ~4.0 s (byte offset 20261), second ROTATE at ~8.0 s (byte offset 64744), stopped ~9.0 s.
## H.265 fixture: `scrcpy-3.3.4-h265-480p.bin` (20654 bytes)
- Device name string: `Pixel 8 Pro`
- Codec id: `0x68323635` = `h265`
- Initial width x height (codec meta): 216 x 480
- Total packets: 12 (config: 1, key frames: 1)
- PTS range (non-config): 1344051244818 .. 1344052244818 us (span 1.000 s; PTS is device-uptime based, not zero-based; monotonic)
- CONFIG packets (index, payload size): [(0, 82)]
- KEY frames (index, size): [(1, 8298)]
- Trailing bytes after last whole packet: 0

First 6 packets:

| idx | config | key | pts (us) | size | first 8 payload bytes |
|---|---|---|---|---|---|
| 0 | yes | no | 0 | 82 | `0000000140010c01` |
| 1 | no | yes | 1344051244818 | 8298 | `000000012801aee0` |
| 2 | no | no | 1344051344818 | 181 | `000000010201d069` |
| 3 | no | no | 1344051444818 | 887 | `000000010201d0b9` |
| 4 | no | no | 1344051544818 | 691 | `000000010201d0f9` |
| 5 | no | no | 1344051644818 | 935 | `000000010201d139` |

## Observations vs the protocol doc (live validation)

- Everything matched the doc: forward tunnel works over `adb connect`; first socket delivers the dummy byte `0x00`, then 64-byte NUL-padded name, 12-byte codec meta (codec id u32 BE, width u32 BE, height u32 BE), then 12-byte-header packets; no device-meta width/height; config header word is exactly bit 63 with PTS 0; config packet is never flagged key; key frame follows each config.
- Control socket (opened second, plain connect, no preamble) accepted ROTATE_DEVICE (single byte 0x0B) with no reply bytes needed.
- Server log lines (stdout of `adb shell`): `[server] INFO: Device: [Google] google Pixel 8 Pro (Android 16)`, then `Device rotation requested: landscape|portrait`.
- Idle-screen cadence matches the doc: on a static screen packets arrive at exactly 100 ms PTS spacing (repeat-previous-frame), ~10 packets/s (85 packets in 8.58 s H.264; H.265: 12 packets spanning 1.0 s). Non-key P frames are only 341-1203 bytes.
- H.265 note: the 3 s capture produced only 12 packets (PTS span 1.0 s); the stream delivered only ~1 s of packets (100 ms spacing) and then went silent for the remaining ~2 s of the 3 s wall-clock capture (cause not investigated; the socket stayed open). Do not assume a steady cadence for H.265.
- Frame sizes: first IDR 6548 bytes (H.264, 216x480); post-rotation IDRs only 136-138 bytes (static screen, tiny).
- Initial size 216x480 with max_size=480: portrait phone downscaled so that the long side is 480 (width rounded to a multiple of 8).
- H.265 config packet is 82 bytes (VPS+SPS+PPS, begins `00000001 4001`), one key frame at packet 1.
