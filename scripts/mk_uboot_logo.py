#!/usr/bin/env python3
# Replace the StarFive logo BMPs embedded in the VisionFive 2 U-Boot payload
# with the Jauria logo, keeping the exact BMP headers/dimensions and file size
# so the FIT image layout and U-Boot binary are unchanged.
import struct
import sys

from mk_boot_logo import read_png_rgba


def scale_onto_white(width, height, bpp, rows, dst_w, dst_h, margin=4):
    # Fit the transparent PNG into the destination BMP, compositing onto white.
    x0, y0, x1, y1 = width, height, 0, 0
    for y, row in enumerate(rows):
        if bpp == 4:
            alpha = row[3::4]
            if any(alpha):
                x0 = min(x0, next(i for i, a in enumerate(alpha) if a))
                x1 = max(x1, width - next(i for i, a in enumerate(reversed(alpha)) if a))
                y0 = min(y0, y)
                y1 = max(y1, y + 1)
        else:
            x0, y0, x1, y1 = 0, 0, width, height
            break
    if x0 >= x1 or y0 >= y1:
        raise ValueError("logo is fully transparent")
    src_w, src_h = x1 - x0, y1 - y0
    avail_w = max(1, dst_w - 2 * margin)
    avail_h = max(1, dst_h - 2 * margin)
    scale = min(avail_w / src_w, avail_h / src_h)
    out_w = max(1, int(round(src_w * scale)))
    out_h = max(1, int(round(src_h * scale)))
    ox = (dst_w - out_w) // 2
    oy = (dst_h - out_h) // 2

    # Area-average each destination pixel from the source rectangle, composited
    # over white.
    logo = []
    for dy in range(out_h):
        sy0 = y0 + dy * src_h / out_h
        sy1 = y0 + (dy + 1) * src_h / out_h
        py0 = max(y0, int(sy0))
        py1 = min(y1, max(py0 + 1, int(sy1 + 0.999999)))
        line = []
        for dx in range(out_w):
            sx0 = x0 + dx * src_w / out_w
            sx1 = x0 + (dx + 1) * src_w / out_w
            px0 = max(x0, int(sx0))
            px1 = min(x1, max(px0 + 1, int(sx1 + 0.999999)))
            sr = sg = sb = n = 0
            for yy in range(py0, py1):
                row = rows[yy]
                for xx in range(px0, px1):
                    if bpp == 4:
                        r, g, b, a = row[xx * 4:xx * 4 + 4]
                        sr += (r * a + 255 * (255 - a) + 127) // 255
                        sg += (g * a + 255 * (255 - a) + 127) // 255
                        sb += (b * a + 255 * (255 - a) + 127) // 255
                    else:
                        r, g, b = row[xx * 3:xx * 3 + 3]
                        sr += r
                        sg += g
                        sb += b
                    n += 1
            line.append((sr // n, sg // n, sb // n))
        logo.append(line)

    pixels = [[(255, 255, 255)] * dst_w for _ in range(dst_h)]
    for dy in range(out_h):
        for dx in range(out_w):
            pixels[oy + dy][ox + dx] = logo[dy][dx]
    return pixels


def bmp_pixels(width, height, pixels):
    rowbytes = (width * 3 + 3) & ~3
    out = bytearray()
    for y in range(height - 1, -1, -1):
        row = bytearray()
        for r, g, b in pixels[y]:
            row += bytes((b, g, r))
        row += b"\x00" * (rowbytes - len(row))
        out += row
    return bytes(out)


def main():
    if len(sys.argv) != 4:
        print("usage: mk_uboot_logo.py <visionfive2_fw_payload.img> <logo.png> <out.img>",
              file=sys.stderr)
        return 2
    src_fw, logo_path, dst_fw = sys.argv[1:4]
    data = bytearray(open(src_fw, "rb").read())
    lw, lh, lbpp, lrows = read_png_rgba(logo_path)

    patched = 0
    pos = 0
    # Both embedded BMP buffers are large enough for a 120x160 24-bit logo
    # (57,600 pixel bytes): the normal logo's 200x96 buffer is exactly that
    # size, so the U-Boot and kernel splash can use the same medium logo.
    out_w, out_h = 120, 160
    while True:
        pos = data.find(b"BM", pos)
        if pos < 0 or pos + 54 > len(data):
            break
        fsize, _, pixoff = struct.unpack_from("<III", data, pos + 2)
        dib = struct.unpack_from("<I", data, pos + 14)[0]
        w, h = struct.unpack_from("<ii", data, pos + 18)
        bpp, comp = struct.unpack_from("<HI", data, pos + 28)
        ah = abs(h)
        if (pixoff >= 54 and dib >= 40 and fsize <= len(data) - pos and
                bpp == 24 and comp == 0 and w in (200, 372) and ah == 96):
            old_rowbytes = (w * 3 + 3) & ~3
            old_pxbytes = old_rowbytes * ah
            pixels = scale_onto_white(lw, lh, lbpp, lrows, out_w, out_h, margin=0)
            raw = bmp_pixels(out_w, out_h, pixels)
            if pixoff + len(raw) > old_pxbytes + pixoff:
                raise ValueError("new logo does not fit U-Boot BMP buffer")
            hdr = bytearray(data[pos:pos + pixoff])
            struct.pack_into("<I", hdr, 2, pixoff + len(raw))
            struct.pack_into("<ii", hdr, 18, out_w, out_h)
            struct.pack_into("<I", hdr, 34, len(raw))
            data[pos:pos + pixoff] = hdr
            data[pos + pixoff:pos + pixoff + len(raw)] = raw
            # Keep any unused tail of the old BMP buffer untouched; the new
            # header's bfSize stops the decoder at the new pixel data.
            print("patched U-Boot BMP at 0x%x: %dx%d -> %dx%d (%d-byte header)" %
                  (pos, w, ah, out_w, out_h, pixoff))
            patched += 1
        pos += 2
    if patched == 0:
        print("no matching U-Boot logo BMPs found", file=sys.stderr)
        return 1
    with open(dst_fw, "wb") as f:
        f.write(data)
    print("wrote %s (%d logo%s patched)" %
          (dst_fw, patched, "" if patched == 1 else "s"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
