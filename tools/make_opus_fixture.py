#!/usr/bin/env python3
"""Writes tests/fixtures/scrcpy-audio-opus.bin: what a scrcpy server sends on the audio socket
with audio_codec=opus, built from a 1 s stereo tone (440 Hz left, 660 Hz right) encoded by ffmpeg.

  python tools/make_opus_fixture.py <path to ffmpeg> <output file>

Layout: 4-byte codec id "opus"; a config packet holding the 19-byte OpusHead; then one packet per
20 ms Opus frame. Every packet has the 12-byte scrcpy header (pts/flags u64, size u32, big endian;
bit 63 = config, bit 62 = key frame)."""
import struct
import subprocess
import sys
import tempfile
import os


def ogg_packets(data):
    """The packets of an Ogg stream, in order (lacing values of 255 continue a packet)."""
    packets, current, pos = [], b"", 0
    while pos < len(data):
        if data[pos:pos + 4] != b"OggS":
            raise SystemExit("not an Ogg page at %d" % pos)
        segments = data[pos + 26]
        table = data[pos + 27:pos + 27 + segments]
        pos += 27 + segments
        for lacing in table:
            current += data[pos:pos + lacing]
            pos += lacing
            if lacing < 255:
                packets.append(current)
                current = b""
    return packets


def main():
    ffmpeg, target = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as tmp:
        ogg = os.path.join(tmp, "tone.ogg")
        subprocess.run(
            [ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
             "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=1",
             "-f", "lavfi", "-i", "sine=frequency=660:sample_rate=48000:duration=1",
             "-filter_complex", "[0:a][1:a]join=inputs=2:channel_layout=stereo[a]", "-map", "[a]",
             "-c:a", "libopus", "-b:a", "96k", "-vbr", "off", "-frame_duration", "20",
             "-bitexact", "-f", "ogg", ogg],
            check=True)
        with open(ogg, "rb") as f:
            packets = ogg_packets(f.read())
    head, frames = packets[0], packets[2:]   # packets[1] is OpusTags
    if not head.startswith(b"OpusHead") or len(head) != 19:
        raise SystemExit("unexpected OpusHead")
    out = struct.pack(">I", 0x6F707573)
    out += struct.pack(">QI", 1 << 63, len(head)) + head
    for i, frame in enumerate(frames):
        out += struct.pack(">QI", (1 << 62) | (i * 20000), len(frame)) + frame
    with open(target, "wb") as f:
        f.write(out)
    print("%s: %d bytes, %d frames" % (target, len(out), len(frames)))


if __name__ == "__main__":
    main()
