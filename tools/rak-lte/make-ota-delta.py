#!/usr/bin/env python3
"""Generate and verify a streaming RKD1 binary delta patch for RAK4631 LTE OTA.

Stdlib only. Output format (RKD1):
  Header (16 bytes, uncompressed):
    0..3   : b"RKD1"
    4      : flags (bit 0 = raw deflate wbits=-12 / 4 KB window; 0 = raw ops)
    5..7   : reserved (0, 0, 0)
    8..11  : base_size   (uint32 LE)
    12..15 : target_size (uint32 LE)
  Payload (raw deflate wbits=-12 when flags & 1, else raw op stream):
    0x00 OP_COPY   : uleb128(len) + sleb128(seek)
    0x01 OP_ADD    : uleb128(len) + sleb128(seek) + diff[len]
    0x02 OP_INSERT : uleb128(len) + lit[len]
    0x03 OP_END    : end of stream (out_pos must equal target_size)

Where sleb128 is zigzag-encoded unsigned LEB128:
    z = (n << 1) if n >= 0 else ((-n << 1) - 1)
and base_pos starts at 0, advancing by seek before the op and by len after
OP_COPY / OP_ADD.
"""

import argparse
import hashlib
import json
import os
import struct
import sys
import zlib

MAGIC = b"RKD1"
FLAG_DEFLATE12 = 0x01
APP_MAX = 0xC7000

OP_COPY = 0x00
OP_ADD = 0x01
OP_INSERT = 0x02
OP_END = 0x03


def die(msg):
    print("make-ota-delta: " + msg, file=sys.stderr)
    sys.exit(1)


def uleb128_encode(n):
    if n < 0:
        raise ValueError("negative uleb128")
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)


def sleb128_encode(n):
    z = (n << 1) if n >= 0 else ((-n << 1) - 1)
    return uleb128_encode(z)


def uleb128_decode(buf, pos):
    val = 0
    shift = 0
    for _ in range(5):
        if pos >= len(buf):
            raise ValueError("truncated uleb128")
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            return val, pos
        shift += 7
    raise ValueError("varint overflow")


def sleb128_decode(buf, pos):
    z, pos = uleb128_decode(buf, pos)
    val = (z >> 1) ^ -(z & 1)
    return val, pos


def build_ops(old: bytes, new: bytes, anchor_len=8, step=2):
    n_old, n_new = len(old), len(new)
    anchors = {}
    zeros = b"\x00" * anchor_len
    ones = b"\xff" * anchor_len
    for i in range(0, n_old - anchor_len + 1, step):
        k = old[i : i + anchor_len]
        if k == zeros or k == ones:
            continue
        v = anchors.get(k)
        if v is None:
            anchors[k] = i
        elif isinstance(v, int):
            anchors[k] = [v, i]
        elif len(v) < 8:
            v.append(i)

    def match_score(np, op, window=64):
        end = min(window, n_new - np, n_old - op)
        if end <= 0:
            return 0
        s = 0
        for i in range(end):
            if new[np + i] == old[op + i]:
                s += 1
        return s

    ops = []
    pos = 0
    cur_off = 0

    while pos < n_new:
        op = pos - cur_off
        if 0 <= op < n_old and match_score(pos, op, 64) >= 16:
            start_n = pos
            start_o = op
            while pos < n_new and (pos - cur_off) < n_old:
                if new[pos] == old[pos - cur_off]:
                    pos += 1
                else:
                    if match_score(pos, pos - cur_off, 64) >= 14:
                        pos += min(8, n_new - pos, n_old - (pos - cur_off))
                    else:
                        break
            while pos > start_n and new[pos - 1] != old[pos - 1 - cur_off]:
                pos -= 1
            if pos > start_n:
                ops.append(("ADD", start_o, start_n, pos - start_n))
                continue

        ins_start = pos
        found = False
        while pos + anchor_len <= n_new:
            k = new[pos : pos + anchor_len]
            v = anchors.get(k)
            if v is not None:
                cands = (v,) if isinstance(v, int) else v
                best_o, best_sc = -1, 0
                for cand in cands:
                    sc = match_score(pos, cand, 64)
                    if sc > best_sc:
                        best_sc = sc
                        best_o = cand
                if best_sc >= 16:
                    new_off = pos - best_o
                    while (
                        pos > ins_start
                        and (pos - 1 - new_off) >= 0
                        and new[pos - 1] == old[pos - 1 - new_off]
                    ):
                        pos -= 1
                    if pos > ins_start:
                        ops.append(("INS", ins_start, pos - ins_start))
                    cur_off = new_off
                    found = True
                    break
            pos += 1
        if not found:
            ops.append(("INS", ins_start, n_new - ins_start))
            pos = n_new

    stream = bytearray()
    cur_old = 0
    for op in ops:
        if op[0] == "ADD":
            _, op_old, op_new, length = op
            diff = bytes((new[op_new + i] - old[op_old + i]) & 0xFF for i in range(length))
            i = 0
            while i < length:
                if diff[i] == 0:
                    j = i
                    while j < length and diff[j] == 0:
                        j += 1
                    if j - i >= 8:
                        seek = (op_old + i) - cur_old
                        stream.append(OP_COPY)
                        stream += uleb128_encode(j - i)
                        stream += sleb128_encode(seek)
                        cur_old = op_old + j
                        i = j
                        continue
                j = i
                while j < length:
                    if diff[j] == 0:
                        k = j
                        while k < length and diff[k] == 0:
                            k += 1
                        if k - j >= 8:
                            break
                        j = k
                    else:
                        j += 1
                seek = (op_old + i) - cur_old
                stream.append(OP_ADD)
                stream += uleb128_encode(j - i)
                stream += sleb128_encode(seek)
                stream += diff[i:j]
                cur_old = op_old + j
                i = j
        else:
            _, op_new, length = op
            stream.append(OP_INSERT)
            stream += uleb128_encode(length)
            stream += new[op_new : op_new + length]

    stream.append(OP_END)
    return bytes(stream)


def make_patch(old: bytes, new: bytes, compress=True) -> bytes:
    if len(old) <= 4096 or len(old) > APP_MAX:
        die("base image size %d out of range (4096, 0x%X]" % (len(old), APP_MAX))
    if len(new) <= 4096 or len(new) > APP_MAX:
        die("target image size %d out of range (4096, 0x%X]" % (len(new), APP_MAX))
    raw_stream = build_ops(old, new)
    flags = 0
    payload = raw_stream
    if compress:
        comp = zlib.compressobj(9, zlib.DEFLATED, -12)
        deflated = comp.compress(raw_stream) + comp.flush()
        if len(deflated) < len(raw_stream):
            flags = FLAG_DEFLATE12
            payload = deflated
    header = struct.pack("<4sB3sII", MAGIC, flags, b"\x00\x00\x00", len(old), len(new))
    return header + payload


def apply_patch(old: bytes, patch: bytes) -> bytes:
    if len(patch) < 16:
        raise ValueError("patch shorter than header")
    magic, flags, reserved, base_size, target_size = struct.unpack_from("<4sB3sII", patch, 0)
    if magic != MAGIC:
        raise ValueError("bad magic")
    if reserved != b"\x00\x00\x00":
        raise ValueError("nonzero reserved bytes")
    if flags not in (0, FLAG_DEFLATE12):
        raise ValueError("unsupported flags 0x%02x" % flags)
    if base_size != len(old):
        raise ValueError("base_size mismatch (%d != %d)" % (base_size, len(old)))
    if target_size <= 4096 or target_size > APP_MAX:
        raise ValueError("target_size out of range")

    payload = patch[16:]
    if flags & FLAG_DEFLATE12:
        decomp = zlib.decompressobj(-12)
        stream = decomp.decompress(payload) + decomp.flush()
        if not decomp.eof or decomp.unused_data:
            raise ValueError("incomplete or trailing deflate data")
    else:
        stream = payload

    out = bytearray()
    pos = 0
    base_pos = 0
    saw_end = False
    while pos < len(stream):
        op = stream[pos]
        pos += 1
        if op == OP_END:
            saw_end = True
            break
        elif op == OP_COPY:
            length, pos = uleb128_decode(stream, pos)
            seek, pos = sleb128_decode(stream, pos)
            base_pos += seek
            if length == 0 or base_pos < 0 or base_pos + length > base_size:
                raise ValueError("COPY out of bounds")
            if len(out) + length > target_size:
                raise ValueError("COPY exceeds target_size")
            out += old[base_pos : base_pos + length]
            base_pos += length
        elif op == OP_ADD:
            length, pos = uleb128_decode(stream, pos)
            seek, pos = sleb128_decode(stream, pos)
            base_pos += seek
            if length == 0 or base_pos < 0 or base_pos + length > base_size:
                raise ValueError("ADD out of bounds")
            if len(out) + length > target_size:
                raise ValueError("ADD exceeds target_size")
            if pos + length > len(stream):
                raise ValueError("truncated ADD diff")
            out += bytes((old[base_pos + i] + stream[pos + i]) & 0xFF for i in range(length))
            pos += length
            base_pos += length
        elif op == OP_INSERT:
            length, pos = uleb128_decode(stream, pos)
            if length == 0 or len(out) + length > target_size:
                raise ValueError("INSERT out of bounds")
            if pos + length > len(stream):
                raise ValueError("truncated INSERT data")
            out += stream[pos : pos + length]
            pos += length
        else:
            raise ValueError("unknown opcode 0x%02x" % op)

    if not saw_end or pos != len(stream):
        raise ValueError("missing OP_END or trailing bytes")
    if len(out) != target_size:
        raise ValueError("output size mismatch (%d != %d)" % (len(out), target_size))
    return bytes(out)


def main():
    p = argparse.ArgumentParser(description="Generate or verify an RKD1 binary delta OTA patch.")
    p.add_argument("base", help="old firmware .bin")
    p.add_argument("target", help="new firmware .bin (or patch file with --verify)")
    p.add_argument("-o", "--out", help="output .delta patch path")
    p.add_argument("--uncompressed", action="store_true", help="do not deflate-compress op stream")
    p.add_argument("--verify", metavar="PATCH", help="verify existing PATCH reconstructs target from base")
    p.add_argument("--json", action="store_true", help="print machine-readable JSON summary")
    args = p.parse_args()

    with open(args.base, "rb") as f:
        old = f.read()
    with open(args.target, "rb") as f:
        new = f.read()

    if args.verify:
        with open(args.verify, "rb") as f:
            patch = f.read()
        rebuilt = apply_patch(old, patch)
        if rebuilt != new:
            die("round-trip mismatch")
        print("OK: %s reconstructs %s (%d B patch -> %d B target)" % (args.verify, args.target, len(patch), len(new)))
        return

    patch = make_patch(old, new, compress=not args.uncompressed)
    rebuilt = apply_patch(old, patch)
    if rebuilt != new:
        die("internal error: generated patch did not round-trip!")

    if args.out:
        with open(args.out, "wb") as f:
            f.write(patch)

    info = {
        "from_size": len(old),
        "from_sha256": hashlib.sha256(old).hexdigest(),
        "to_size": len(new),
        "to_sha256": hashlib.sha256(new).hexdigest(),
        "delta_size": len(patch),
        "delta_sha256": hashlib.sha256(patch).hexdigest(),
        "saved_bytes": len(new) - len(patch),
        "saved_pct": round(100.0 * (1.0 - len(patch) / len(new)), 2),
    }
    if args.json:
        print(json.dumps(info, indent=2))
    else:
        print(
            "from_size=%d from_sha256=%s\n"
            "to_size=%d to_sha256=%s\n"
            "delta_size=%d delta_sha256=%s\n"
            "saved=%d bytes (%.2f%%)"
            % (
                info["from_size"],
                info["from_sha256"],
                info["to_size"],
                info["to_sha256"],
                info["delta_size"],
                info["delta_sha256"],
                info["saved_bytes"],
                info["saved_pct"],
            )
        )


if __name__ == "__main__":
    main()
