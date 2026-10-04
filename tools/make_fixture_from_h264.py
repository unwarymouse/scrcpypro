#!/usr/bin/env python3
"""Turn an Annex-B H.264 elementary stream into a scrcpy 3.3.4 video-socket fixture.

Fallback tool: the real fixture tests/fixtures/scrcpy-3.3.4-h264-480p.bin was captured from a
device with tools/capture_fixture.py. Use this only when no device capture is available.

1. Make an Annex-B .h264 file (I/P only, an IDR every 30 frames). With the bundled FFmpeg:

     third_party/ffmpeg/bin/ffmpeg.exe -f lavfi -i testsrc2=size=480x864:rate=30 -t 2 \\
         -c:v h264_mf -g 30 -bf 0 -f h264 synthetic.h264

   If h264_mf is unavailable (no Media Foundation H.264 encoder), use -c:v libopenh264 instead.

2. Convert it:

     python tools/make_fixture_from_h264.py synthetic.h264
         [-o tests/fixtures/synthetic-h264.bin] [--width 480] [--height 864] [--name synthetic]

Output layout (exactly what follows the dummy byte on scrcpy's video socket, PROTO §C/§D):

  [64-byte device name, NUL padded]            "synthetic"
  [12-byte codec meta]  u32 BE codec id "h264" (0x68323634), u32 BE width, u32 BE height
  packets, each [12-byte header: u64 BE pts_and_flags, u32 BE size][payload]:
    - one CONFIG packet (header word 0x8000000000000000) = the first SPS + first PPS
    - one packet per access unit, pts = index * 33333 us, bit 62 (KEY) when the unit holds an
      IDR slice (NAL type 5)

The stream is split at Annex-B start codes (00 00 01 / 00 00 00 01) into NAL units, which are
grouped into access units: a new unit starts at an AUD/SPS/PPS/SEI (types 9/7/8/6) that follows
a slice, or at a slice (types 1/5) whose first_mb_in_slice is 0 that follows a slice. SPS, PPS
and AUD NAL units are dropped from the access units (the CONFIG packet carries the parameter
sets, like MediaCodec output), SEI and slices are kept. Every NAL is written with a 4-byte start
code. The width/height arguments only fill the codec meta; they are not checked against the SPS.

Do not commit the synthetic output: the tests use the captured fixture.
"""

import argparse
import struct
import sys
from pathlib import Path

CODEC_H264 = 0x68323634
FLAG_CONFIG = 1 << 63
FLAG_KEY = 1 << 62
PTS_STEP_US = 33333
DEVICE_NAME_LEN = 64

NAL_SLICE, NAL_IDR, NAL_SEI, NAL_SPS, NAL_PPS, NAL_AUD = 1, 5, 6, 7, 8, 9
START_CODE = b"\x00\x00\x00\x01"


def split_nals(data: bytes) -> list[bytes]:
    """NAL unit payloads (without start codes) of an Annex-B stream."""
    starts = []  # (start-code offset, payload offset)
    i = 0
    while True:
        i = data.find(b"\x00\x00\x01", i)
        if i < 0:
            break
        code = i - 1 if i > 0 and data[i - 1] == 0 else i
        starts.append((code, i + 3))
        i += 3
    nals = []
    for n, (_, payload) in enumerate(starts):
        end = starts[n + 1][0] if n + 1 < len(starts) else len(data)
        nal = data[payload:end].rstrip(b"\x00")  # trailing_zero_8bits belong to no NAL
        if nal:
            nals.append(nal)
    return nals


def nal_type(nal: bytes) -> int:
    return nal[0] & 0x1F


def is_slice(nal: bytes) -> bool:
    return nal_type(nal) in (NAL_SLICE, NAL_IDR)


def first_mb_is_zero(nal: bytes) -> bool:
    # first_mb_in_slice is ue(v); the value 0 is coded as the single bit '1'.
    return len(nal) > 1 and (nal[1] & 0x80) != 0


def access_units(nals: list[bytes]) -> list[list[bytes]]:
    units: list[list[bytes]] = []
    current: list[bytes] = []
    seen_slice = False
    for nal in nals:
        t = nal_type(nal)
        starts_unit = seen_slice and (t in (NAL_AUD, NAL_SPS, NAL_PPS, NAL_SEI)
                                      or (is_slice(nal) and first_mb_is_zero(nal)))
        if starts_unit:
            units.append(current)
            current, seen_slice = [], False
        current.append(nal)
        seen_slice = seen_slice or is_slice(nal)
    if current:
        units.append(current)
    return [u for u in units if any(is_slice(n) for n in u)]


def packet(word: int, payload: bytes) -> bytes:
    return struct.pack(">QI", word, len(payload)) + payload


def annex_b(nals: list[bytes]) -> bytes:
    return b"".join(START_CODE + n for n in nals)


def build_fixture(stream: bytes, width: int, height: int, name: str) -> tuple[bytes, int, int]:
    """Returns (fixture bytes, frame packet count, key frame count)."""
    nals = split_nals(stream)
    sps = next((n for n in nals if nal_type(n) == NAL_SPS), None)
    pps = next((n for n in nals if nal_type(n) == NAL_PPS), None)
    if sps is None or pps is None:
        raise ValueError("no SPS/PPS in the input stream")
    out = bytearray(name.encode("utf-8")[:DEVICE_NAME_LEN].ljust(DEVICE_NAME_LEN, b"\x00"))
    out += struct.pack(">III", CODEC_H264, width, height)
    out += packet(FLAG_CONFIG, annex_b([sps, pps]))
    keys = 0
    units = access_units(nals)
    for index, unit in enumerate(units):
        kept = [n for n in unit if nal_type(n) not in (NAL_SPS, NAL_PPS, NAL_AUD)]
        key = any(nal_type(n) == NAL_IDR for n in kept)
        keys += key
        out += packet(index * PTS_STEP_US | (FLAG_KEY if key else 0), annex_b(kept))
    return bytes(out), len(units), keys


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input", type=Path, help="Annex-B .h264 file")
    ap.add_argument("-o", "--output", type=Path, default=root / "tests" / "fixtures" / "synthetic-h264.bin")
    ap.add_argument("--width", type=int, default=480)
    ap.add_argument("--height", type=int, default=864)
    ap.add_argument("--name", default="synthetic")
    args = ap.parse_args()
    try:
        data, frames, keys = build_fixture(args.input.read_bytes(), args.width, args.height, args.name)
    except (OSError, ValueError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    args.output.write_bytes(data)
    print(f"{args.output}: {len(data)} bytes, 1 config + {frames} frame packets ({keys} key)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
