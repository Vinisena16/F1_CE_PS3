"""GTF textures (PS3) <-> DDS, for editing the game's textures in GIMP / Paint.NET / Photoshop.

  python -I tools/gtf.py info <file.gtf>...
  python -I tools/gtf.py export <file.gtf> <out.dds>
  python -I tools/gtf.py import <original.gtf> <edited.dds> <out.gtf>
  python -I tools/gtf.py build <any.dds> <out.gtf> [like.gtf]    new GTF of the DDS's own size/format/mips
  python -I tools/gtf.py png <file.gtf> <out.png> [mip level]
  python -I tools/gtf.py frompng <in.png> <out.gtf> [like.gtf]    any size; format and mipmaps of like.gtf (DXT5)

GTF: u32 version (0x00090701), u32 data size, u32 texture count (always 1 in this game), then per texture
{u32 id, u32 data offset, u32 data size, CellGcmTexture: u8 format, u8 mip count, u8 dimension, u8 cubemap,
u32 remap, u16 width, u16 height, u16 depth, u8 location, u8 pad, u32 pitch, u32 offset}, big endian.
Formats used by the game: 0x86 DXT1, 0x87 DXT3, 0x88 DXT5 (block data as on PC), 0x85 A8R8G8B8 swizzled
(Z-order per mip level), 0xA5 = 0x85 | 0x20 linear. Mip levels follow each other; cube maps hold 6 faces, each
128-byte aligned.
Import keeps the original's format, size and mip count: the DDS must match them (save DXT1/3/5 with mipmaps as the
original had). Build makes a new header from the DDS instead (DXT1/3/5 or 32-bit BGRA, any size, any mip count),
taking the channel remap from like.gtf when given. Embedded copies (textures inside .sg models) start the data at
0x80; the header's size field is the data size rounded up to 128 bytes.
"""
import array
import functools
import struct
import sys
import zlib
from operator import mul

LN = 0x20
FORMATS = {0x86: ('DXT1', 8), 0x87: ('DXT3', 16), 0x88: ('DXT5', 16), 0x85: ('A8R8G8B8', 4)}


class Gtf:
    def __init__(self, data: bytes):
        ver, size, n = struct.unpack_from('>III', data, 0)
        if ver >> 8 != 0x000907 or n < 1:
            raise ValueError('not a GTF texture')
        self.raw = bytearray(data)
        self.id, self.off, self.size = struct.unpack_from('>III', data, 12)
        (self.fmt, self.mips, self.dim, self.cube, self.remap, self.w, self.h, self.depth, self.loc, _pad,
         self.pitch, _o) = struct.unpack_from('>BBBBIHHHBBII', data, 24)
        self.base = self.fmt & ~(LN | 0x40)
        self.linear = bool(self.fmt & LN)
        if self.base not in FORMATS:
            raise ValueError(f'format {self.fmt:#x} not handled')

    @property
    def kind(self):
        return FORMATS[self.base][0]

    def level_sizes(self):
        name, bpb = FORMATS[self.base]
        w, h, out = self.w, self.h, []
        for _ in range(max(1, self.mips)):
            if name.startswith('DXT'):
                out.append((w, h, max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bpb))
            else:
                out.append((w, h, w * h * 4))
            w, h = max(1, w // 2), max(1, h // 2)
        return out

    def faces(self):
        return 6 if self.cube else 1

    def face_size(self):
        return sum(s for _, _, s in self.level_sizes())

    def face_stride(self):
        n = self.face_size()
        return (n + 127) & ~127 if self.cube else n

    def data(self):
        return bytes(self.raw[self.off:self.off + self.size])


def morton_index(x, y, w, h):
    """Offset (in texels) of (x, y) in a Z-order swizzled w x h level (rectangles: the square part is swizzled,
    the longer side's high bits come on top, as on the RSX)."""
    i, bit, sx, sy = 0, 0, 1, 1
    while sx < w or sy < h:
        if sx < w:
            i |= (x & sx) and (1 << bit); bit += 1; sx <<= 1
        if sy < h:
            i |= (y & sy) and (1 << bit); bit += 1; sy <<= 1
    return i


@functools.lru_cache(maxsize=32)
def _morton(w, h):
    """morton_index split in its x and y parts: ([part of each x], [part of each y])."""
    return [morton_index(x, 0, w, h) for x in range(w)], [morton_index(0, y, w, h) for y in range(h)]


def argb_level(src: bytes, w, h, swizzled, to_dds: bool):
    """A8R8G8B8 level, GTF byte order (A R G B, Z-order if swizzled) <-> DDS (B G R A, linear rows)."""
    px = array.array('I', src)
    px.byteswap()                       # A R G B <-> B G R A
    if not swizzled:
        return px.tobytes()
    out = array.array('I', bytes(len(src)))
    xs, ys = _morton(w, h)
    for y in range(h):
        o, m = y * w, ys[y]
        if to_dds:
            out[o:o + w] = array.array('I', [px[m + x] for x in xs])
        else:
            for x, c in zip(xs, px[o:o + w]):
                out[m + x] = c
    return out.tobytes()


def _swap_red_blue(px: bytes) -> bytes:
    """R G B A <-> B G R A."""
    out = bytearray(px)
    out[0::4], out[2::4] = px[2::4], px[0::4]
    return bytes(out)


DDSD_FLAGS = 0x1 | 0x2 | 0x4 | 0x1000      # caps, height, width, pixelformat
DDSD_MIPMAPCOUNT, DDSD_LINEARSIZE, DDSD_PITCH = 0x20000, 0x80000, 0x8


def dds_header(t: Gtf):
    flags = DDSD_FLAGS | (DDSD_MIPMAPCOUNT if t.mips > 1 else 0)
    caps, caps2 = 0x1000, 0
    if t.mips > 1:
        caps |= 0x400008
    if t.cube:
        caps |= 0x8
        caps2 = 0x200 | 0xFC00
    if t.kind.startswith('DXT'):
        flags |= DDSD_LINEARSIZE
        pf = struct.pack('<II4sIIIII', 32, 0x4, t.kind.encode(), 0, 0, 0, 0, 0)
        pitch = t.level_sizes()[0][2]
    else:
        flags |= DDSD_PITCH
        pf = struct.pack('<II4sIIIII', 32, 0x41, b'\0\0\0\0', 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
        pitch = t.w * 4
    hdr = struct.pack('<4sIIIIIII44s', b'DDS ', 124, flags, t.h, t.w, pitch, 0, max(1, t.mips), b'\0' * 44)
    return hdr + pf + struct.pack('<IIIII', caps, caps2, 0, 0, 0)


def to_dds(t: Gtf) -> bytes:
    src = t.data()
    out = bytearray(dds_header(t))
    for f in range(t.faces()):
        p = f * t.face_stride()
        for w, h, n in t.level_sizes():
            lvl = src[p:p + n]
            out += lvl if t.kind.startswith('DXT') else argb_level(lvl, w, h, not t.linear, True)
            p += n
    return bytes(out)


def from_dds(t: Gtf, dds: bytes) -> bytes:
    if dds[:4] != b'DDS ':
        raise ValueError('not a DDS file')
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    fourcc = dds[84:88]
    want = t.kind.encode() if t.kind.startswith('DXT') else b'\0\0\0\0'
    problems = []
    if (w, h) != (t.w, t.h): problems.append(f'size {w}x{h}, original {t.w}x{t.h}')
    if mips != max(1, t.mips): problems.append(f'{mips} mip levels, original {max(1, t.mips)}')
    if fourcc != want: problems.append(f'format {fourcc!r}, original {t.kind}')
    if problems:
        raise ValueError('DDS does not match the original: ' + '; '.join(problems))
    p = 128
    data = bytearray(t.size)
    for f in range(t.faces()):
        q = f * t.face_stride()
        for lw, lh, n in t.level_sizes():
            lvl = dds[p:p + n]
            if len(lvl) != n:
                raise ValueError('DDS is truncated')
            data[q:q + n] = lvl if t.kind.startswith('DXT') else argb_level(lvl, lw, lh, not t.linear, False)
            p += n
            q += n
    out = bytearray(t.raw)
    out[t.off:t.off + t.size] = data
    return bytes(out)


def build_from_dds(dds: bytes, remap=0xAAE4, limit=0) -> bytes:
    """A new GTF from any DXT1/DXT3/DXT5 or 32-bit A8R8G8B8 DDS (2D, any size and mip count): the free-size
    import. A8R8G8B8 is stored swizzled (0x85) as the game's own textures are. remap: the original's channel remap.
    limit: the levels with a side over it are left out (a DDS without them raises ValueError; 0: all kept)."""
    if dds[:4] != b'DDS ':
        raise ValueError('not a DDS file')
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    if not struct.unpack_from('<I', dds, 8)[0] & DDSD_MIPMAPCOUNT:
        mips = 1
    pf_flags, fourcc, bits = struct.unpack_from('<I4sI', dds, 80)
    if struct.unpack_from('<I', dds, 112)[0] & 0x200:
        raise ValueError('cube map DDS not handled')
    if fourcc in (b'DXT1', b'DXT3', b'DXT5') and pf_flags & 0x4:
        fmt = {b'DXT1': 0x86, b'DXT3': 0x87, b'DXT5': 0x88}[fourcc]
    elif pf_flags & 0x40 and bits == 32 and struct.unpack_from('<4I', dds, 92) == \
            (0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000):
        fmt = 0x85
    else:
        raise ValueError('DDS must be DXT1, DXT3, DXT5 or 32-bit A8R8G8B8 (BGRA)')
    p = 128
    while limit and max(w, h) > limit:
        if mips == 1:
            raise ValueError(f'DDS is {w}x{h}, over {limit}x{limit}, and has no smaller mip levels')
        p += w * h * 4 if fmt == 0x85 else max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fmt == 0x86 else 16)
        w, h, mips = max(1, w // 2), max(1, h // 2), mips - 1
    hdr = bytearray(b'P' * 0x80)       # the game's converter pads the header with 'P', the data with 0xEE
    struct.pack_into('>BBBBIHHHBBII', hdr, 24, fmt, mips, 2, 0, remap, w, h, 1, 0, 0, 0, 0)
    t = Gtf(struct.pack('>IIIIII', 0x00090701, 0, 1, 0, 0x80, 0) + bytes(hdr[24:]))
    levels = t.level_sizes()
    size = sum(n for _, _, n in levels)
    data = bytearray()
    for lw, lh, n in levels:
        lvl = dds[p:p + n]
        if len(lvl) != n:
            raise ValueError('DDS is truncated')
        data += lvl if fmt != 0x85 else argb_level(lvl, lw, lh, True, False)
        p += n
    padded = (size + 127) & ~127
    struct.pack_into('>IIIIII', hdr, 0, 0x00090701, padded, 1, 0, 0x80, size)
    return bytes(hdr) + bytes(data) + bytes([0xEE]) * (padded - size)


def _rgb565(c):
    r, g, b = c >> 11, (c >> 5) & 63, c & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _dxt_colour_block(blk, out, w, x0, y0, h, alpha_opaque):
    c0, c1, bits = struct.unpack_from('<HHI', blk, 0)
    p0, p1 = _rgb565(c0), _rgb565(c1)
    if c0 > c1 or not alpha_opaque:
        pal = [p0 + (255,), p1 + (255,), tuple((2 * a + b) // 3 for a, b in zip(p0, p1)) + (255,),
               tuple((a + 2 * b) // 3 for a, b in zip(p0, p1)) + (255,)]
    else:
        pal = [p0 + (255,), p1 + (255,), tuple((a + b) // 2 for a, b in zip(p0, p1)) + (255,), (0, 0, 0, 0)]
    for i in range(16):
        x, y = x0 + (i & 3), y0 + (i >> 2)
        if x < w and y < h:
            out[(y * w + x) * 4:(y * w + x) * 4 + 4] = bytes(pal[(bits >> (2 * i)) & 3])


def decode_level(t: Gtf, level=0, face=0) -> tuple:
    """(w, h, RGBA bytes) of one mip level."""
    src = t.data()
    p = face * t.face_stride()
    sizes = t.level_sizes()
    for lw, lh, n in sizes[:level]:
        p += n
    w, h, n = sizes[level]
    lvl = src[p:p + n]
    out = bytearray(w * h * 4)
    if t.kind == 'A8R8G8B8':
        return w, h, _swap_red_blue(argb_level(lvl, w, h, not t.linear, True))
    bpb = FORMATS[t.base][1]
    q = 0
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            blk = lvl[q:q + bpb]
            q += bpb
            if t.kind == 'DXT1':
                _dxt_colour_block(blk, out, w, bx, by, h, True)
                continue
            _dxt_colour_block(blk[8:], out, w, bx, by, h, False)
            if t.kind == 'DXT3':
                a = int.from_bytes(blk[:8], 'little')
                alpha = [((a >> (4 * i)) & 15) * 17 for i in range(16)]
            else:
                a0, a1 = blk[0], blk[1]
                if a0 > a1:
                    pal = [a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)]
                else:
                    pal = [a0, a1] + [((5 - k) * a0 + k * a1) // 5 for k in range(1, 5)] + [0, 255]
                bits = int.from_bytes(blk[2:8], 'little')
                alpha = [pal[(bits >> (3 * i)) & 7] for i in range(16)]
            for i in range(16):
                x, y = bx + (i & 3), by + (i >> 2)
                if x < w and y < h:
                    out[(y * w + x) * 4 + 3] = alpha[i]
    return w, h, bytes(out)


def clear_block(t: Gtf):
    """(x, y) of the first fully transparent 4x4 block of the full-size level, None when there is none. DXT textures
    are read block by block, without decoding the picture."""
    if t.kind == 'A8R8G8B8':
        w, h, px = decode_level(t)
        a = px[3::4]
        return next(((x, y) for y in range(0, h - 3, 4) for x in range(0, w - 3, 4)
                     if not any(any(a[j * w + x:j * w + x + 4]) for j in range(y, y + 4))), None)
    src, bpb, bw = t.data(), FORMATS[t.base][1], (t.w + 3) // 4
    seen = {}
    for by in range(t.h // 4):
        for bx in range(t.w // 4):
            q = (by * bw + bx) * bpb
            blk = src[q:q + 8]
            clear = seen.get(blk)
            if clear is None:
                if t.kind == 'DXT1':
                    clear = blk[4:] == b'\xff\xff\xff\xff' and blk[:2][::-1] <= blk[2:4][::-1]
                elif t.kind == 'DXT3':
                    clear = blk == bytes(8)
                else:
                    a0, a1, bits = blk[0], blk[1], int.from_bytes(blk[2:], 'little')
                    pal = [a0, a1] + ([((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)] if a0 > a1 else
                                      [((5 - k) * a0 + k * a1) // 5 for k in range(1, 5)] + [0, 255])
                    clear = not any(pal[(bits >> (3 * i)) & 7] for i in range(16))
                seen[blk] = clear
            if clear:
                return 4 * bx, 4 * by
    return None


def flip_rows(w, h, rgba: bytes) -> bytes:
    """Upside down (the game's textures are stored bottom row first)."""
    return b''.join(rgba[y * w * 4:(y + 1) * w * 4] for y in range(h - 1, -1, -1))


def write_png(path, w, h, rgba: bytes):
    rows = b''.join(b'\0' + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))


def _average(row, up):
    """One channel of a PNG row stored with the Average filter; up: the channel in the row above."""
    a, out = 0, bytearray()
    for v, b in zip(row, up):
        a = (v + ((a + b) >> 1)) & 255
        out.append(a)
    return out


def _paeth(row, up):
    """_average for the Paeth filter."""
    if up.count(up[0]) == len(up) and not any(row):
        return up               # (an opaque picture's alpha)
    a = c = 0
    out = bytearray()
    for v, b in zip(row, up):
        if b == c:              # the left pixel is the nearest guess
            a = (v + a) & 255
        elif a == c:            # the one above
            a = (v + b) & 255
        else:
            pa, pb = b - c, a - c
            pc = pa + pb
            if pa < 0:
                pa = -pa
            if pb < 0:
                pb = -pb
            if pc < 0:
                pc = -pc
            a = (v + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        c = b
        out.append(a)
    return out


def read_png(path) -> tuple:
    """(w, h, RGBA bytes) of an 8-bit RGB / RGBA / grey / palette PNG (not interlaced); path or the file's bytes."""
    d = bytes(path) if isinstance(path, (bytes, bytearray)) else open(path, 'rb').read()
    if d[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG file')
    p, idat, plte, trns = 8, b'', b'', b''
    while p < len(d):
        n, t = struct.unpack_from('>I4s', d, p)
        body = d[p + 8:p + 8 + n]
        if t == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', body)
        elif t == b'IDAT':
            idat += body
        elif t == b'PLTE':
            plte = body
        elif t == b'tRNS':
            trns = body
        p += 12 + n
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ctype)
    if depth != 8 or ch is None or interlace:
        raise ValueError('PNG must be 8-bit RGB, RGBA, grey or palette, not interlaced')
    raw = zlib.decompress(idat)
    stride = w * ch
    full = (1 << (8 * stride)) - 1
    high = int.from_bytes(b'\x80' * stride, 'little')
    low = full ^ high

    def add(x, y):
        # byte-wise (x + y) & 255 of two rows held as integers: the low 7 bits add, the top bit is a carry-less xor
        return ((x & low) + (y & low)) ^ ((x ^ y) & high)
    prev = bytes(stride)
    rows = []
    for y in range(h):
        o = y * (stride + 1)
        f = raw[o]
        row = raw[o + 1:o + 1 + stride]
        if f == 1:
            # prefix sum per byte lane, ch bytes apart: doubling steps (Hillis-Steele) on the whole row
            s, k = int.from_bytes(row, 'little'), ch
            while k < stride:
                s = add(s, (s << (8 * k)) & full)
                k *= 2
            row = s.to_bytes(stride, 'little')
        elif f == 2:
            row = add(int.from_bytes(row, 'little'), int.from_bytes(prev, 'little')).to_bytes(stride, 'little')
        elif f in (3, 4):
            row = bytearray(row)
            unfilter = _average if f == 3 else _paeth
            for i in range(ch):
                row[i::ch] = unfilter(row[i::ch], prev[i::ch])
            row = bytes(row)
        rows.append(row)
        prev = row
    data = b''.join(rows)
    if ctype == 3:
        lut = [plte[3 * i:3 * i + 3] + (trns[i:i + 1] or b'\xff') for i in range(len(plte) // 3)]
        lut += [b'\0\0\0\xff'] * (256 - len(lut))
        return w, h, b''.join(lut[i] for i in data)
    if ch == 4:
        return w, h, data
    out = bytearray(w * h * 4)
    if ch == 3:
        out[0::4], out[1::4], out[2::4] = data[0::3], data[1::3], data[2::3]
    else:
        out[0::4] = out[1::4] = out[2::4] = data[0::ch]
    out[3::4] = data[1::2] if ch == 2 else b'\xff' * (w * h)
    return w, h, bytes(out)


def read_bmp(path) -> tuple:
    """(w, h, RGBA bytes, top row first) of an uncompressed 24 / 32-bit or 8-bit palette BMP; path or bytes."""
    d = bytes(path) if isinstance(path, (bytes, bytearray)) else open(path, 'rb').read()
    if d[:2] != b'BM':
        raise ValueError('not a BMP file')
    off, hsize, w, h, _, bpp, comp = struct.unpack_from('<I I i i H H I', d, 10)
    if bpp not in (8, 24, 32) or comp not in (0, 3) or (comp == 3 and bpp != 32):
        raise ValueError('BMP must be uncompressed 24 / 32-bit or 8-bit palette')
    top_down, h = h < 0, abs(h)
    stride = (w * bpp // 8 + 3) & ~3
    rows = [d[off + y * stride:off + y * stride + w * bpp // 8] for y in range(h)]
    data = b''.join(rows if top_down else rows[::-1])
    out = bytearray(w * h * 4)
    if bpp == 8:
        n = struct.unpack_from('<I', d, 46)[0] or 256
        pal = d[14 + hsize:14 + hsize + 4 * n]
        lut = [bytes((pal[4 * i + 2], pal[4 * i + 1], pal[4 * i], 255)) for i in range(n)]
        lut += [b'\0\0\0\xff'] * (256 - n)
        return w, h, b''.join(lut[i] for i in data)
    ch = bpp // 8
    out[0::4], out[1::4], out[2::4] = data[2::ch], data[1::ch], data[0::ch]
    # 32-bit: BGRA when the alpha is used (all zero in most writers' files: opaque)
    out[3::4] = data[3::4] if ch == 4 and any(data[3::4]) else b'\xff' * (w * h)
    return w, h, bytes(out)


def read_image(path) -> tuple:
    """read_png or read_bmp by the file's signature."""
    d = bytes(path) if isinstance(path, (bytes, bytearray)) else open(path, 'rb').read()
    return read_bmp(d) if d[:2] == b'BM' else read_png(d)


def _to565(c):
    return (min(31, (c[0] * 31 + 127) // 255) << 11) | (min(63, (c[1] * 63 + 127) // 255) << 5) | \
        min(31, (c[2] * 31 + 127) // 255)


_R5 = [min(31, (c * 31 + 127) // 255) << 11 for c in range(256)]
_G6 = [min(63, (c * 63 + 127) // 255) << 5 for c in range(256)]
_B5 = [min(31, (c * 31 + 127) // 255) for c in range(256)]
_INDEX_BITS = [1 << (2 * i) for i in range(16)]
_colour_block = struct.Struct('<HHI').pack


def _encode_opaque_block(R, G, B):
    """DXT colour block (8 bytes) for the reds, greens and blues of 16 pixels: endpoints from the pixels' extremes
    along their main colour axis (power iteration on the covariance), indices by nearest palette colour."""
    if min(R) == max(R) and min(G) == max(G) and min(B) == max(B):
        c = _R5[R[0]] | _G6[G[0]] | _B5[B[0]]
        return _colour_block(c, c, 0)
    r, g, b = sum(R), sum(G), sum(B)
    # the covariance times 16 * 16: whole numbers
    rr, rg, rb = 16 * sum(map(mul, R, R)) - r * r, 16 * sum(map(mul, R, G)) - r * g, 16 * sum(map(mul, R, B)) - r * b
    gg, gb, bb = 16 * sum(map(mul, G, G)) - g * g, 16 * sum(map(mul, G, B)) - g * b, 16 * sum(map(mul, B, B)) - b * b
    x = y = z = 1.0
    for _ in range(4):
        x, y, z = rr * x + rg * y + rb * z, rg * x + gg * y + gb * z, rb * x + gb * y + bb * z
        m = max(abs(x), abs(y), abs(z))
        if m < 1e-6:
            # (1, 1, 1) has no part along the colours' axis (magenta against cyan: red and green cancel out): the
            # covariance column of the channel that varies most
            x, y, z = (rr, rg, rb) if rr >= gg and rr >= bb else (rg, gg, gb) if gg >= bb else (rb, gb, bb)
            break
        x /= m
        y /= m
        z /= m
    along = [r * x + g * y + b * z for r, g, b in zip(R, G, B)]
    i, j = along.index(max(along)), along.index(min(along))
    c0, c1 = _R5[R[i]] | _G6[G[i]] | _B5[B[i]], _R5[R[j]] | _G6[G[j]] | _B5[B[j]]
    if c0 == c1:
        return _colour_block(c0, c1, 0)
    if c0 < c1:
        c0, c1 = c1, c0
    r0, g0, b0 = _rgb565(c0)
    r1, g1, b1 = _rgb565(c1)
    r2, g2, b2 = (2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3
    r3, g3, b3 = (r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3
    # the palette lies on a line (0, 2, 3, 1): the nearest colour follows from the pixel's place along it, between the
    # points halfway from one to the next
    x, y, z = r0 - r1, g0 - g1, b0 - b1
    to2 = x * (r0 + r2) + y * (g0 + g2) + z * (b0 + b2)
    to3 = x * (r2 + r3) + y * (g2 + g3) + z * (b2 + b3)
    to1 = x * (r3 + r1) + y * (g3 + g1) + z * (b3 + b1)
    x += x
    y += y
    z += z
    bits = 0
    for r, g, b, bit in zip(R, G, B, _INDEX_BITS):
        at = x * r + y * g + z * b
        if at < to2:
            bits += 2 * bit if at >= to3 else 3 * bit if at >= to1 else bit
    return _colour_block(c0, c1, bits)


def _encode_punch_block(px):
    """DXT1 colour block for 16 RGBA pixels, some of them transparent (3-colour mode, index 3 = transparent): as
    _encode_opaque_block, for the visible ones."""
    use = [p for p in px if p[3] >= 128]
    if not use:
        return struct.pack('<HHI', 0, 0, 0xFFFFFFFF)
    n = len(use)
    mean = [sum(p[i] for p in use) / n for i in range(3)]
    cov = [[sum((p[i] - mean[i]) * (p[j] - mean[j]) for p in use) for j in range(3)] for i in range(3)]
    axis = [1.0, 1.0, 1.0]
    for _ in range(4):
        axis = [sum(cov[i][j] * axis[j] for j in range(3)) for i in range(3)]
        m = max(abs(a) for a in axis)
        if m < 1e-9:
            # (1, 1, 1) has no part along the colours' axis (magenta against cyan: red and green cancel out): the
            # covariance column of the channel that varies most (all equal for a flat block)
            k = max(range(3), key=lambda i: cov[i][i])
            axis = [cov[i][k] for i in range(3)] if cov[k][k] > 1e-9 else [1.0, 1.0, 1.0]
            break
        axis = [a / m for a in axis]
    proj = [sum((p[i] - mean[i]) * axis[i] for i in range(3)) for p in use]
    hi, lo = use[proj.index(max(proj))], use[proj.index(min(proj))]
    c0, c1 = _to565(hi), _to565(lo)
    if c0 > c1:
        c0, c1 = c1, c0
    e0, e1 = _rgb565(c0), _rgb565(c1)
    pal = [e0, e1, tuple((a + b) // 2 for a, b in zip(e0, e1))]
    bits = 0
    for i, p in enumerate(px):
        if p[3] < 128:
            k = 3
        else:
            r, g, b = p[0], p[1], p[2]
            d = [(r - q[0]) ** 2 + (g - q[1]) ** 2 + (b - q[2]) ** 2 for q in pal]
            k = d.index(min(d))
        bits |= k << (2 * i)
    return struct.pack('<HHI', c0, c1, bits)


def _encode_alpha_block(alphas):
    a0, a1 = max(alphas), min(alphas)
    if a0 == a1:
        return bytes((a0, a1)) + bytes(6)
    pal = [a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)]
    bits = 0
    for i, a in enumerate(alphas):
        d = [abs(a - q) for q in pal]
        bits |= d.index(min(d)) << (3 * i)
    return bytes((a0, a1)) + bits.to_bytes(6, 'little')


def _encode_block(key, kind):
    """The DXT block of 16 RGBA pixels (64 bytes)."""
    R, G, B, A = key[0::4], key[1::4], key[2::4], key[3::4]
    if kind == 'DXT1':
        if min(A) < 128:
            return _encode_punch_block([tuple(key[i:i + 4]) for i in range(0, 64, 4)])
        return _encode_opaque_block(R, G, B)
    if kind == 'DXT3':
        return sum((a >> 4) << (4 * i) for i, a in enumerate(A)).to_bytes(8, 'little') + _encode_opaque_block(R, G, B)
    return _encode_alpha_block(A) + _encode_opaque_block(R, G, B)


def encode_level(w, h, rgba: bytes, kind: str, linear=False) -> bytes:
    """One level as DXT1 / DXT3 / DXT5 blocks or A8R8G8B8 (GTF byte order, swizzled unless linear)."""
    if kind == 'A8R8G8B8':
        return argb_level(_swap_red_blue(rgba), w, h, not linear, False)
    out = []
    memo = {}           # 16 pixels -> their block: flat paint and repeated patterns are encoded once
    s = w * 4
    for by in range(0, h, 4):
        # (a level smaller than its last blocks repeats its last row and column)
        rows = [rgba[y * s:(y + 1) * s] for y in (min(h - 1, by + j) for j in range(4))]
        if w % 4:
            rows = [r + r[-4:] * (4 - w % 4) for r in rows]
        r0, r1, r2, r3 = rows
        for o in range(0, s, 16):
            e = o + 16
            key = r0[o:e] + r1[o:e] + r2[o:e] + r3[o:e]
            blk = memo.get(key)
            if blk is None:
                blk = memo[key] = _encode_block(key, kind)
            out.append(blk)
    return b''.join(out)


def gtf_from_rgba(w, h, rgba: bytes, like: Gtf = None, kind=None) -> bytes:
    """A GTF of any size from RGBA pixels, in the format (DXT1/3/5 or A8R8G8B8) and with the mipmapping of `like`
    (the texture it replaces) unless kind is given; the mip chain is rebuilt down to 1x1 (box filter)."""
    kind = kind or (like.kind if like else 'DXT5')
    levels = mip_chain(w, h, rgba) if (like is None or like.mips > 1) else [(w, h, rgba)]
    fmt = {'DXT1': 0x86, 'DXT3': 0x87, 'DXT5': 0x88, 'A8R8G8B8': 0x85}[kind]
    # only power of two sizes can be swizzled; the game's own 1280x720 pictures are linear, with a pitch
    linear = kind == 'A8R8G8B8' and (w & (w - 1) or h & (h - 1)) and len(levels) == 1
    data = b''.join(encode_level(lw, lh, px, kind, linear) for lw, lh, px in levels)
    size = len(data)
    padded = (size + 127) & ~127
    hdr = bytearray(b'P' * 0x80)
    struct.pack_into('>IIIIII', hdr, 0, 0x00090701, padded, 1, 0, 0x80, size)
    struct.pack_into('>BBBBIHHHBBII', hdr, 24, fmt | (LN if linear else 0), len(levels), 2, 0, like.remap if like else 0xAAE4,
                     w, h, 1, 0, 0, w * 4 if linear else 0, 0)
    return bytes(hdr) + data + bytes([0xEE]) * (padded - size)


def packed_normal(rgba: bytes):
    """The pixels of a normal map as the game stores them: X in the alpha, Y (green, up as in OpenGL) and Z (blue) in
    place, red 0. An ordinary one (X in the red, opaque) is converted, the game's own layout is returned as it is."""
    red = rgba[0::4]
    if min(rgba[3::4], default=0) < 255 or not any(red):
        return rgba
    px = bytearray(rgba)
    px[3::4] = red
    px[0::4] = bytes(len(red))
    return bytes(px)


def half(w, h, rgba: bytes):
    """(w, h, RGBA) at half the size (at least 1x1), a 2x2 box filter."""
    nw, nh = max(1, w // 2), max(1, h // 2)
    src = array.array('I', rgba)         # one pixel per item
    rows = []
    # a whole row at a time, as two big numbers with a byte in every 16 bits: room for the sum of four
    n = 4 * nw
    low = int.from_bytes(b'\xff\0' * (n // 2), 'little')
    two = int.from_bytes(b'\2\0' * (n // 2), 'little')
    for y in range(nh):
        y0, y1 = min(h - 1, 2 * y), min(h - 1, 2 * y + 1)
        r0, r1 = src[y0 * w:(y0 + 1) * w], src[y1 * w:(y1 + 1) * w]
        # even / odd columns (a 1 pixel wide level uses its one column twice)
        ev0, ev1 = r0[0:2 * nw:2].tobytes(), r1[0:2 * nw:2].tobytes()
        od0, od1 = (ev0, ev1) if w == 1 else (r0[1:2 * nw:2].tobytes(), r1[1:2 * nw:2].tobytes())
        a, b, c, d = (int.from_bytes(r, 'little') for r in (ev0, od0, ev1, od1))
        even = (a & low) + (b & low) + (c & low) + (d & low) + two
        odd = (a >> 8 & low) + (b >> 8 & low) + (c >> 8 & low) + (d >> 8 & low) + two
        rows.append((even >> 2 & low | (odd >> 2 & low) << 8).to_bytes(n, 'little'))
    return nw, nh, b''.join(rows)


def mip_chain(w, h, rgba: bytes):
    """[(w, h, RGBA)] from the full size down to 1x1, each level a 2x2 box filter of the one before."""
    levels = [(w, h, rgba)]
    while w > 1 or h > 1:
        w, h, rgba = half(w, h, rgba)
        levels.append((w, h, rgba))
    return levels


def shrink(w, h, rgba: bytes, limit):
    """(w, h, RGBA) halved until neither side is over limit (0: unchanged). Season pack pictures are capped at 2048,
    car pictures optionally at 1024 (pack.ini max_texture_size): every car of a race shares the game's 256 MB of RSX
    memory (2026-12-12, a 2007 pack of 2048x2048 liveries: the second race load hung or faulted)."""
    while limit and max(w, h) > limit:
        w, h, rgba = half(w, h, rgba)
    return w, h, rgba


def dds_from_rgba(w, h, rgba: bytes, mips=True) -> bytes:
    """32-bit BGRA DDS with a box-filtered mip chain down to 1x1 (input for build_from_dds)."""
    levels = [(w, h, rgba)]
    while mips and (w > 1 or h > 1):
        nw, nh = max(1, w // 2), max(1, h // 2)
        src = levels[-1][2]
        dst = bytearray(nw * nh * 4)
        for y in range(nh):
            for x in range(nw):
                for c in range(4):
                    s = 0
                    for dy in (0, 1):
                        for dx in (0, 1):
                            sx, sy = min(w - 1, 2 * x + dx), min(h - 1, 2 * y + dy)
                            s += src[(sy * w + sx) * 4 + c]
                    dst[(y * nw + x) * 4 + c] = (s + 2) // 4
        w, h = nw, nh
        levels.append((w, h, bytes(dst)))
    w0, h0 = levels[0][0], levels[0][1]
    flags = DDSD_FLAGS | DDSD_PITCH | (DDSD_MIPMAPCOUNT if len(levels) > 1 else 0)
    hdr = struct.pack('<4sIIIIIII44s', b'DDS ', 124, flags, h0, w0, w0 * 4, 0, len(levels), b'\0' * 44)
    pf = struct.pack('<II4sIIIII', 32, 0x41, b'\0\0\0\0', 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    caps = 0x1000 | (0x400008 if len(levels) > 1 else 0)
    out = bytearray(hdr + pf + struct.pack('<IIIII', caps, 0, 0, 0, 0))
    for lw, lh, px in levels:
        for i in range(0, len(px), 4):
            out += bytes((px[i + 2], px[i + 1], px[i], px[i + 3]))
    return bytes(out)


def main(argv):
    if not argv:
        print(__doc__); return 1
    cmd = argv[0]
    if cmd == 'info':
        for p in argv[1:]:
            t = Gtf(open(p, 'rb').read())
            print(f'{p}: {t.kind}{"" if t.linear or t.kind != "A8R8G8B8" else " swizzled"} {t.w}x{t.h} '
                  f'mips {t.mips}{" cube" if t.cube else ""} remap {t.remap:#x}')
    elif cmd == 'export':
        t = Gtf(open(argv[1], 'rb').read())
        open(argv[2], 'wb').write(to_dds(t))
    elif cmd == 'import':
        t = Gtf(open(argv[1], 'rb').read())
        open(argv[3], 'wb').write(from_dds(t, open(argv[2], 'rb').read()))
    elif cmd == 'png':
        t = Gtf(open(argv[1], 'rb').read())
        write_png(argv[2], *decode_level(t, int(argv[3]) if len(argv) > 3 else 0))
    elif cmd == 'frompng':
        like = Gtf(open(argv[3], 'rb').read()) if len(argv) > 3 else None
        open(argv[2], 'wb').write(gtf_from_rgba(*read_png(argv[1]), like))
    elif cmd == 'build':
        remap = Gtf(open(argv[3], 'rb').read()).remap if len(argv) > 3 else 0xAAE4
        open(argv[2], 'wb').write(build_from_dds(open(argv[1], 'rb').read(), remap))
    else:
        print(__doc__); return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
