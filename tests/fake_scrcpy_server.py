"""Fake scrcpy 3.3.4 server for tests: replays a captured video stream over TCP.

  python fake_scrcpy_server.py <port> <fixture> [--forward] [--control] [--rate N]
         [--send-clipboard TEXT] [--dump-control PATH] [--exit-after N] [--audio MODE]

Listens on 127.0.0.1:<port> (0 = any free port) and prints "fake_scrcpy_server: listening on
<port>" with the bound port once ready.
The first connection is the video socket: --forward writes the dummy byte 0x00 first, then the
fixture is streamed from byte 0 (64-byte device name + 12-byte codec meta + 12-byte-header
packets), paced at --rate packets/s (config packets go out immediately; rate <= 0 = unpaced).
After the last packet the socket stays open (an idle device) until the peer closes it.
--control accepts a second connection, discards what it reads (--dump-control appends the raw
bytes to PATH), and answers SET_CLIPBOARD (type 9) with seq != 0 with ACK_CLIPBOARD
(01 <seq u64 BE>); --send-clipboard sends CLIPBOARD (00 <len u32 BE> <utf8>) 500 ms after it.
--audio raw|disabled|error|opus|aac accepts the audio connection after the video one (before
control) and sends that codec id; raw is followed by 20 packets of 960 stereo frames whose
bytes count 0..255 over and over (the whole stream is 76800 bytes), 10 ms apart; opus by
fixtures/scrcpy-audio-opus.bin (OpusHead, then 51 frames of 20 ms: a 440 Hz tone left, 660 Hz
right), 10 ms apart. Audio timestamps start at the first video packet's and advance 20 ms a packet.
--exit-after N closes the video socket after N packets (simulates a server death).
--audio-linger S keeps the audio socket open S seconds after the video one ended (a real server
only notices a closed video socket at its next write, and is killed by the client after that).
Exits when the video peer closes (exit 1 if no client connects within 30 s). Import-safe:
fake_adb.py runs it in-process via runpy, so: no os._exit, daemon threads only.
"""
import argparse
import os
import socket
import struct
import sys
import threading
import time

PREFIX_LEN = 64 + 12  # device name + codec meta
HEADER_LEN = 12
CONFIG_FLAG = 1 << 63

# Fixed control message sizes by type byte (PROTO section E); variable ones are parsed below.
FIXED_SIZES = {0: 14, 2: 32, 3: 21, 4: 2, 5: 1, 6: 1, 7: 1, 8: 2, 10: 2, 11: 1, 14: 3, 15: 1, 17: 1}


def parse_args(argv):
    p = argparse.ArgumentParser(prog="fake_scrcpy_server")
    p.add_argument("port", type=int)
    p.add_argument("fixture")
    p.add_argument("--forward", action="store_true")
    p.add_argument("--control", action="store_true")
    p.add_argument("--rate", type=float, default=30.0)
    p.add_argument("--send-clipboard", default=None)
    p.add_argument("--dump-control", default=None)
    p.add_argument("--exit-after", type=int, default=0)
    p.add_argument("--audio", choices=["raw", "disabled", "error", "opus", "aac"], default=None)
    p.add_argument("--audio-linger", type=float, default=0.0)
    return p.parse_args(argv)


def split_packets(data):
    """[(bytes incl. header, is_config)] after the name + codec meta prefix."""
    packets, pos = [], PREFIX_LEN
    while pos + HEADER_LEN <= len(data):
        word, size = struct.unpack_from(">QI", data, pos)
        end = pos + HEADER_LEN + size
        packets.append((data[pos:end], bool(word & CONFIG_FLAG)))
        pos = end
    return packets


def message_length(buf):
    """Length of the first complete control message in buf, 0 if incomplete, -1 if unknown."""
    t = buf[0]
    if t in FIXED_SIZES:
        n = FIXED_SIZES[t]
    elif t == 1 and len(buf) >= 5:  # INJECT_TEXT: len u32 + text
        n = 5 + struct.unpack_from(">I", buf, 1)[0]
    elif t == 9 and len(buf) >= 14:  # SET_CLIPBOARD: seq u64, paste u8, len u32, text
        n = 14 + struct.unpack_from(">I", buf, 10)[0]
    elif t == 12 and len(buf) >= 8 and len(buf) >= 8 + buf[7] + 2:  # UHID_CREATE
        name_end = 8 + buf[7]
        n = name_end + 2 + struct.unpack_from(">H", buf, name_end)[0]
    elif t == 13 and len(buf) >= 5:  # UHID_INPUT: id u16, size u16, data
        n = 5 + struct.unpack_from(">H", buf, 3)[0]
    elif t == 16 and len(buf) >= 2:  # START_APP: len u8, name
        n = 2 + buf[1]
    elif t in (1, 9, 12, 13, 16):
        return 0
    else:
        return -1
    return n if len(buf) >= n else 0


class Control:
    def __init__(self, conn, dump_path):
        self.conn = conn
        self.dump_path = dump_path
        self.lock = threading.Lock()

    def send(self, data):
        with self.lock:
            try:
                self.conn.sendall(data)
            except OSError:
                pass

    def close(self):
        with self.lock:
            try:
                self.conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.conn.close()

    def send_clipboard_later(self, text):
        time.sleep(0.5)
        payload = text.encode("utf-8")
        self.send(b"\x00" + struct.pack(">I", len(payload)) + payload)

    def read_loop(self):
        buf = b""
        while True:
            try:
                chunk = self.conn.recv(65536)
            except OSError:
                return
            if not chunk:
                return
            if self.dump_path:
                with open(self.dump_path, "ab") as f:
                    f.write(chunk)
            buf += chunk
            while buf:
                n = message_length(buf)
                if n < 0:  # unknown type: resynchronisation is impossible, drop what we have
                    buf = b""
                elif n == 0:
                    break
                else:
                    msg, buf = buf[:n], buf[n:]
                    seq = struct.unpack_from(">Q", msg, 1)[0] if msg[0] == 9 else 0
                    if seq != 0:
                        self.send(b"\x01" + struct.pack(">Q", seq))


def start_daemon(target, *args):
    threading.Thread(target=target, args=args, daemon=True).start()


AUDIO_CODEC_IDS = {"raw": 0x00726177, "disabled": 0, "error": 1, "opus": 0x6F707573, "aac": 0x00616163}
AUDIO_PACKETS, AUDIO_PACKET_BYTES = 20, 960 * 4
PTS_MASK = (1 << 62) - 1


def first_video_pts(data):
    """The timestamp of the fixture's first picture (audio starts there too, as on a device)."""
    for chunk, is_config in split_packets(data):
        if not is_config:
            return struct.unpack_from(">Q", chunk, 0)[0] & PTS_MASK
    return 0


def opus_packets():
    """[(flags, payload)] of the Opus fixture: the config packet (OpusHead) first."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "scrcpy-audio-opus.bin")
    with open(path, "rb") as f:
        data = f.read()
    packets, pos = [], 4
    while pos + HEADER_LEN <= len(data):
        word, size = struct.unpack_from(">QI", data, pos)
        packets.append((word & ~PTS_MASK, data[pos + HEADER_LEN:pos + HEADER_LEN + size]))
        pos += HEADER_LEN + size
    return packets


def send_audio(conn, mode, base_pts):
    """Codec id, then (raw, opus) the packets; the socket stays open afterwards."""
    try:
        conn.sendall(struct.pack(">I", AUDIO_CODEC_IDS[mode]))
        if mode == "raw":
            counter = 0
            for i in range(AUDIO_PACKETS):
                payload = bytes((counter + k) & 0xFF for k in range(AUDIO_PACKET_BYTES))
                counter += AUDIO_PACKET_BYTES
                conn.sendall(struct.pack(">QI", base_pts + i * 20000, len(payload)) + payload)
                time.sleep(0.01)
        elif mode == "opus":
            index = 0
            for flags, payload in opus_packets():
                if flags & CONFIG_FLAG:
                    conn.sendall(struct.pack(">QI", CONFIG_FLAG, len(payload)) + payload)
                    continue
                conn.sendall(struct.pack(">QI", flags | (base_pts + index * 20000), len(payload)) + payload)
                index += 1
                time.sleep(0.01)
    except OSError:
        pass


def stream(video, data, rate, exit_after):
    """Sends the fixture; returns once exit_after packets went out or the peer is gone."""
    video.sendall(data[:PREFIX_LEN])
    start, paced, sent = time.monotonic(), 0, 0
    for chunk, is_config in split_packets(data):
        if not is_config and rate > 0:
            delay = start + paced / rate - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            paced += 1
        video.sendall(chunk)
        sent += 1
        if exit_after and sent >= exit_after:
            return
    while video.recv(4096):  # idle device: hold the socket until the client closes it
        pass


def main(argv):
    args = parse_args(argv)
    with open(args.fixture, "rb") as f:
        data = f.read()
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    if os.name != "nt":
        # A restarted server rebinds the port of the one that just exited (reconnect tests); POSIX
        # keeps that port in TIME_WAIT without this. (On Windows the option means something else.)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    control = None
    audio = None
    try:
        listener.bind(("127.0.0.1", args.port))
        listener.listen(3)
        port = listener.getsockname()[1]  # the real one when <port> is 0
        print("fake_scrcpy_server: listening on %d" % port, flush=True)
        listener.settimeout(30)
        video, _ = listener.accept()
        video.settimeout(None)
        if args.forward:
            video.sendall(b"\x00")
        if args.audio:
            audio, _ = listener.accept()
            audio.settimeout(None)
            start_daemon(send_audio, audio, args.audio, first_video_pts(data))
        if args.control:
            conn, _ = listener.accept()
            conn.settimeout(None)
            control = Control(conn, args.dump_control)
            start_daemon(control.read_loop)
            if args.send_clipboard is not None:
                start_daemon(control.send_clipboard_later, args.send_clipboard)
    except OSError as e:
        print("fake_scrcpy_server: %s" % e, file=sys.stderr, flush=True)
        listener.close()
        return 1
    listener.close()
    try:
        stream(video, data, args.rate, args.exit_after)
    except OSError:
        pass  # the client went away mid-stream
    finally:
        video.close()
        if control is not None:  # a dying server closes both sockets: the control peer sees EOF
            control.close()
        if audio is not None:
            if args.audio_linger > 0:
                time.sleep(args.audio_linger)
            audio.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
