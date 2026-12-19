#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""EMPTY-32's sound bank (bank_qx.bin) and GM hybrid tables (gm_hybrid.bin) as one image that the firmware uses in place
from flash, with the engine's own structure layouts (ESP32-S3: 32-bit, little-endian; la_wave_t is 28 bytes).

    make_bank_image.py bank_qx.bin gm_hybrid.bin out.e32

Layout (all offsets from the image start, every section 16-aligned):
    header (64 bytes): "E32B", u32 version (2), u32 n_waves, u32 waves_off, u32 code_off, u32 code_bytes,
                       u32 hyb_n, u32 hyb_t_off, u32 hyb_on_off, u32 hyb_att_off, u32 total
    la_wave_t[n_waves]   {u32 offset, length, loop_start, loop_len; i32 root_pitch, gain; u8 codec; 3 pad}
    hyb timbres          hyb_n x 246 bytes
    hyb on               hyb_n bytes
    hyb level_att        hyb_n x i16
    code                 the QOAX streams, then 16 zero bytes (the readers look ahead)
    loop states          assets/bank_loops.bin (tools/make_loop_states.c): index and la_qx_state_t, code as offsets
The header's u32 total is followed by u32 loops_off and u32 loops_bytes.
"""
import struct
import sys

MAGIC, VERSION, HDR = b"E32B", 2, 64
TIMBRE = 246


def align(buf, n=16):
    buf.extend(b"\0" * (-len(buf) % n))


def main():
    bank_path, hyb_path, loops_path, out_path = sys.argv[1:5]
    b = open(bank_path, "rb").read()
    magic, ver, nw, _pcm_off, n_pcm, code_off, code_bytes = struct.unpack_from("<8sIIIIII", b)
    if magic != b"LA32BANK" or ver != 2:
        sys.exit(f"{bank_path}: not a version 2 LA32BANK (QOAX) bank")
    if n_pcm:
        sys.exit(f"{bank_path}: PCM16 waves are not supported (only QOAX)")
    waves = [struct.unpack_from("<IIIIiiB7x", b, 32 + 32 * i) for i in range(nw)]
    code = b[code_off:code_off + code_bytes]

    h = open(hyb_path, "rb").read()
    rec = 3 + TIMBRE
    if len(h) % rec:
        sys.exit(f"{hyb_path}: size is not a multiple of {rec}")
    k = len(h) // rec
    on = bytes(h[rec * i] for i in range(k))
    att = b"".join(h[rec * i + 1:rec * i + 3] for i in range(k))
    timbres = b"".join(h[rec * i + 3:rec * (i + 1)] for i in range(k))

    img = bytearray(HDR)
    waves_off = len(img)
    for w in waves:
        img += struct.pack("<IIIIiiB3x", *w)
    align(img)
    hyb_t_off = len(img); img += timbres; align(img)
    hyb_on_off = len(img); img += on; align(img)
    hyb_att_off = len(img); img += att; align(img)
    code_at = len(img); img += code + b"\0" * 16; align(img)
    lp = open(loops_path, "rb").read()
    if lp[:4] != b"E32L" or struct.unpack_from("<I", lp, 8)[0] != nw:
        sys.exit(f"{loops_path}: not the loop states of this bank (tools/make_loop_states.c)")
    loops_off = len(img); img += lp; align(img)
    struct.pack_into("<4sIIIIIIIIIIII", img, 0, MAGIC, VERSION, nw, waves_off, code_at, code_bytes,
                     k, hyb_t_off, hyb_on_off, hyb_att_off, len(img), loops_off, len(lp))
    open(out_path, "wb").write(img)
    loops = sum(1 for w in waves if w[6] == 4 and w[3])
    print(f"{out_path}: {len(img)} bytes, {nw} waves ({loops} looped), {k} GM hybrid records")


if __name__ == "__main__":
    main()
