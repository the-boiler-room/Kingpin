"""Synthetic audio files for the validator corpus and the engine's audio tests: WAV files of every layout and a minimal Ogg Vorbis encoder,
written from scratch (nothing here comes from game data or from an encoder library). Standard library only.

The Vorbis encoder is deliberately simple and valid, not efficient: one block size (256), one mode, floor type 1 with no partitions (a flat
floor per block and channel, two 6-bit values), residue type 1 with two classes (silent / coded) and one scalar codebook of 4096 equal-length
codewords (12-bit values), no channel coupling. Files are about 12 bits per coded MDCT coefficient; the decoded signal is the input to about
-60 dB. That is all the tests need: tones of known frequency and level, mono or stereo, at any sample rate.

    python synthaudio.py OUT.ogg [--rate 44100] [--channels 2] [--seconds 2] [--freq 440] [--level 0.5]    (a tone, for manual tests)
"""
import math
import struct
import sys

# ------------------------------------------------------------------------------------------------------------------- WAV

def pcm_bytes(samples, bits, fmt=1):
    """samples: interleaved floats -1..1 -> little-endian bytes (PCM 8/16/24/32 or float 32)"""
    out = bytearray()
    for s in samples:
        s = max(-1.0, min(1.0, s))
        if fmt == 3:
            out += struct.pack("<f", s)
        elif bits == 8:
            out.append(max(0, min(255, int(round(s * 127)) + 128)))
        elif bits == 16:
            out += struct.pack("<h", max(-32768, min(32767, int(round(s * 32767)))))
        elif bits == 24:
            v = max(-8388608, min(8388607, int(round(s * 8388607))))
            out += struct.pack("<i", v)[:3]
        else:
            out += struct.pack("<i", max(-2147483648, min(2147483647, int(round(s * 2147483647)))))
    return bytes(out)


def wav(samples=None, channels=1, rate=22050, bits=16, fmt=1, extensible=False, cue=None, mark=None, data=None, fmt_override=None,
        data_len_override=None, extra_chunks=b"", truncate=None, align_override=None):
    """a RIFF/WAVE file. samples: interleaved floats; data: raw sample bytes instead. cue: loop start (a cue chunk); mark: loop length (a LIST
    chunk with a 'mark' label after the cue chunk, as Cool Edit wrote it). The *_override arguments make malformed files."""
    if data is None:
        data = pcm_bytes(samples or [0.0] * channels * 64, bits, fmt)
    align = channels * bits // 8 if align_override is None else align_override
    if extensible:
        guid_tail = bytes([0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71])
        f = struct.pack("<HHIIHHHHI", 0xfffe, channels, rate, rate * align, align, bits, 22, bits, 0) + struct.pack("<H", fmt) + guid_tail
    else:
        f = struct.pack("<HHIIHH", fmt, channels, rate, rate * align, align, bits)
    if fmt_override is not None:
        f = fmt_override
    body = b"fmt " + struct.pack("<I", len(f)) + f + (b"\0" if len(f) & 1 else b"")
    body += extra_chunks
    dl = len(data) if data_len_override is None else data_len_override
    body += b"data" + struct.pack("<I", dl) + data + (b"\0" if len(data) & 1 else b"")
    if cue is not None:
        c = struct.pack("<I", 1) + struct.pack("<II4sIII", 1, cue, b"data", 0, 0, cue)
        body += b"cue " + struct.pack("<I", len(c)) + c
        if mark is not None:
            # LIST 'adtl' with an 'ltxt' sub-chunk: length at LIST+24, the purpose 'mark' at LIST+28 (the 1999 loader's reading)
            sub = b"ltxt" + struct.pack("<I", 20) + struct.pack("<II", 1, mark) + b"mark" + b"\0" * 8
            lst = b"adtl" + sub
            body += b"LIST" + struct.pack("<I", len(lst)) + lst
    out = b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WAVE" + body
    if truncate is not None:
        out = out[:truncate]
    return out


def tone(seconds=0.5, rate=22050, freq=440.0, level=0.5, channels=1, freqs=None):
    """interleaved float samples of a sine tone (freqs: one frequency per channel)"""
    n = int(seconds * rate)
    fs = freqs or [freq] * channels
    out = []
    for i in range(n):
        for c in range(channels):
            out.append(level * math.sin(2 * math.pi * fs[c] * i / rate))
    return out


# ------------------------------------------------------------------------------------------------------------------- Ogg

def _crc_table():
    t = []
    for i in range(256):
        r = i << 24
        for _ in range(8):
            r = ((r << 1) ^ 0x04c11db7) if r & 0x80000000 else (r << 1)
        t.append(r & 0xffffffff)
    return t


_CRC = _crc_table()


def ogg_crc(data):
    c = 0
    for b in data:
        c = ((c << 8) & 0xffffffff) ^ _CRC[((c >> 24) & 0xff) ^ b]
    return c


def ogg_page(payload_segments, granule, serial, seq, flags):
    """payload_segments: list of byte strings, each at most 255 bytes (lacing values)"""
    lacing = bytes(len(s) for s in payload_segments)
    hdr = b"OggS" + bytes([0, flags]) + struct.pack("<qIII", granule, serial, seq, 0) + bytes([len(lacing)]) + lacing
    page = bytearray(hdr + b"".join(payload_segments))
    struct.pack_into("<I", page, 22, ogg_crc(page))
    return bytes(page)


def ogg_stream(packets, serial=0x4b50, max_page=4096):
    """packets: list of (bytes, granule_after or None). Headers: the first packet alone on the BOS page, the next two on the following page(s).
    The last page is flagged EOS."""
    pages = []
    seq = 0
    pending = []        # segments of the current page
    pend_granule = -1
    cont = False

    def flush(eos=False):
        nonlocal pending, pend_granule, seq, cont
        if not pending and not eos:
            return
        flags = (1 if cont else 0) | (2 if seq == 0 else 0) | (4 if eos else 0)
        pages.append(ogg_page(pending, pend_granule, serial, seq, flags))
        seq += 1
        pending = []
        pend_granule = -1

    for idx, (pkt, gran) in enumerate(packets):
        segs = [pkt[i:i + 255] for i in range(0, len(pkt), 255)]
        if len(pkt) % 255 == 0:
            segs.append(b"")
        cont = False
        for si, s in enumerate(segs):
            if len(pending) == 255:
                flush()
                cont = True
            pending.append(s)
        cont = False
        pend_granule = gran if gran is not None else pend_granule
        last = idx == len(packets) - 1
        if idx == 0 or idx == 2 or sum(len(s) for s in pending) >= max_page:
            if not last:
                flush()
    flush(eos=True)
    return b"".join(pages)


class Bits:
    """the Vorbis bit packer: least significant bit first"""

    def __init__(self):
        self.out = bytearray()
        self.nbit = 0

    def put(self, value, n):
        for i in range(n):
            if self.nbit % 8 == 0:
                self.out.append(0)
            if (value >> i) & 1:
                self.out[-1] |= 1 << (self.nbit % 8)
            self.nbit += 1

    def code(self, codeword, length):
        """a Huffman codeword: its most significant bit is read first"""
        for i in range(length - 1, -1, -1):
            self.put((codeword >> i) & 1, 1)

    def bytes(self):
        return bytes(self.out)


def _vfloat(v):
    """Vorbis float32 for the small integers used here"""
    if v == 0:
        return 0
    sign = 0x80000000 if v < 0 else 0
    m = abs(v)
    e = 0
    while m >= (1 << 21):
        m /= 2.0
        e += 1
    while m != int(m):
        m *= 2
        e -= 1
    return sign | ((e + 788) << 21) | int(m)


BLOCK = 256           # samples per block (both block sizes)
HALF = BLOCK // 2
PART = 16             # residue partition size
VALBITS = 12
VALUES = 1 << VALBITS
VMIN = -(VALUES // 2)
FLOOR_MULT = 4
SCALE = 1.0           # calibrated against stb_vorbis: see ENC_GAIN


def _floor_db(i):
    # Vorbis floor1_inverse_dB_table: 1.0649863e-07 .. 1.0 in 256 equal steps of the logarithm (approximation of the spec's table)
    return math.exp(math.log(1.0649863e-07) * (255 - i) / 255.0)


def _window():
    return [math.sin(0.5 * math.pi * math.sin((n + 0.5) / BLOCK * math.pi) ** 2) for n in range(BLOCK)]


_W = _window()
_COS = [[math.cos(2 * math.pi / BLOCK * (n + 0.5 + BLOCK / 4) * (k + 0.5)) for n in range(BLOCK)] for k in range(HALF)]
ENC_GAIN = 2.0 / HALF   # with stb_vorbis's inverse MDCT and the window applied twice this gives unity gain (measured)


def _id_header(channels, rate):
    b = Bits()
    b.put(1, 8)
    for ch in b"vorbis":
        b.put(ch, 8)
    b.put(0, 32)
    b.put(channels, 8)
    b.put(rate, 32)
    b.put(0, 32)
    b.put(0, 32)
    b.put(0, 32)
    bs = BLOCK.bit_length() - 1
    b.put(bs, 4)
    b.put(bs, 4)
    b.put(1, 1)
    return b.bytes()


def _comment_header(comments=()):
    b = Bits()
    b.put(3, 8)
    for ch in b"vorbis":
        b.put(ch, 8)
    vendor = b"kingpin synthaudio"
    b.put(len(vendor), 32)
    for ch in vendor:
        b.put(ch, 8)
    b.put(len(comments), 32)
    for c in comments:
        c = c.encode()
        b.put(len(c), 32)
        for ch in c:
            b.put(ch, 8)
    b.put(1, 1)
    return b.bytes()


def _setup_header():
    b = Bits()
    b.put(5, 8)
    for ch in b"vorbis":
        b.put(ch, 8)
    b.put(2 - 1, 8)                      # two codebooks
    # book 0: the residue classbook, 2 entries of length 1, no lookup
    b.put(0x564342, 24)
    b.put(1, 16)
    b.put(2, 24)
    b.put(0, 1)
    b.put(0, 1)
    b.put(0, 5)
    b.put(0, 5)
    b.put(0, 4)
    # book 1: the values, 4096 entries of length 12, lookup type 1, dimension 1, value = entry + VMIN
    b.put(0x564342, 24)
    b.put(1, 16)
    b.put(VALUES, 24)
    b.put(0, 1)
    b.put(0, 1)
    for _ in range(VALUES):
        b.put(VALBITS - 1, 5)
    b.put(1, 4)
    b.put(_vfloat(VMIN), 32)
    b.put(_vfloat(1), 32)
    b.put(VALBITS - 1, 4)
    b.put(0, 1)
    for i in range(VALUES):
        b.put(i, VALBITS)
    b.put(0, 6)                          # one time-domain transform
    b.put(0, 16)
    b.put(0, 6)                          # one floor: type 1, no partitions
    b.put(1, 16)
    b.put(0, 5)
    b.put(FLOOR_MULT - 1, 2)
    b.put(HALF.bit_length() - 1, 4)      # rangebits: X list [0, HALF]
    b.put(0, 6)                          # one residue: type 1
    b.put(1, 16)
    b.put(0, 24)
    b.put(HALF, 24)
    b.put(PART - 1, 24)
    b.put(2 - 1, 6)                      # two classifications
    b.put(0, 8)                          # classbook 0
    b.put(0, 3)                          # class 0: no passes
    b.put(0, 1)
    b.put(1, 3)                          # class 1: pass 0
    b.put(0, 1)
    b.put(1, 8)                          # class 1 pass 0: book 1
    b.put(0, 6)                          # one mapping: type 0
    b.put(0, 16)
    b.put(0, 1)                          # one submap
    b.put(0, 1)                          # no coupling
    b.put(0, 2)
    b.put(0, 8)                          # submap 0: time, floor 0, residue 0
    b.put(0, 8)
    b.put(0, 8)
    b.put(0, 6)                          # one mode
    b.put(0, 1)
    b.put(0, 16)
    b.put(0, 16)
    b.put(0, 8)
    b.put(1, 1)
    return b.bytes()


def _audio_packet(blocks):
    """blocks: per channel, HALF MDCT coefficients (already scaled) or None (silent)"""
    b = Bits()
    b.put(0, 1)                          # audio packet; one mode: no mode bits; short block: no window flags
    quant = []
    for X in blocks:
        m = max(abs(v) for v in X) if X else 0.0
        if m < 1e-9:
            b.put(0, 1)
            quant.append(None)
            continue
        y = 0
        while y < 63 and _floor_db(y * FLOOR_MULT) * (VALUES // 2 - 1) < m:
            y += 1
        f = _floor_db(y * FLOOR_MULT)
        q = [max(VMIN, min(VALUES // 2 - 1, int(round(v / f)))) for v in X]
        b.put(1, 1)
        b.put(y, 6)
        b.put(y, 6)
        quant.append(q)
    parts = HALF // PART
    for p in range(parts):
        cls = []
        for q in quant:
            if q is None:
                cls.append(None)
                continue
            c = 1 if any(q[p * PART:(p + 1) * PART]) else 0
            b.code(c, 1)
            cls.append(c)
        for ci, q in enumerate(quant):
            if q is None or not cls[ci]:
                continue
            for v in q[p * PART:(p + 1) * PART]:
                b.code(v - VMIN, VALBITS)
    return b.bytes()


def vorbis(samples, channels=1, rate=44100, comments=()):
    """an Ogg Vorbis file of the interleaved float samples"""
    n = len(samples) // channels
    chans = [samples[c::channels] for c in range(channels)]
    nblocks = (n + HALF - 1) // HALF + 1     # block b covers [(b-1)*HALF, (b+1)*HALF)
    packets = [(_id_header(channels, rate), 0), (_comment_header(comments), 0), (_setup_header(), 0)]
    for blk in range(nblocks):
        start = (blk - 1) * HALF
        coeffs = []
        for c in range(channels):
            x = chans[c]
            wx = [(_W[i] * x[start + i]) if 0 <= start + i < n else 0.0 for i in range(BLOCK)]
            if not any(wx):
                coeffs.append(None)
                continue
            coeffs.append([ENC_GAIN * SCALE * sum(map(float.__mul__, row, wx)) for row in _COS])
        gran = min(n, blk * HALF)
        packets.append((_audio_packet(coeffs), gran))
    return ogg_stream(packets)


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--rate", type=int, default=44100)
    ap.add_argument("--channels", type=int, default=2)
    ap.add_argument("--seconds", type=float, default=2.0)
    ap.add_argument("--freq", type=float, default=440.0)
    ap.add_argument("--level", type=float, default=0.5)
    a = ap.parse_args()
    s = tone(a.seconds, a.rate, a.freq, a.level, a.channels, [a.freq * (1 + 0.5 * c) for c in range(a.channels)])
    with open(a.out, "wb") as f:
        f.write(vorbis(s, a.channels, a.rate))


if __name__ == "__main__":
    main()
