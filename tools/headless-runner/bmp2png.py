import sys, struct, zlib
for p in sys.argv[1:]:
    d = open(p,'rb').read(); off = struct.unpack_from('<I', d, 10)[0]; w, h = struct.unpack_from('<ii', d, 18)
    rows = []
    for y in range(h):
        r = d[off + (h-1-y)*w*3 : off + (h-y)*w*3]
        rows.append(b'\0' + bytes(b for i in range(0, len(r), 3) for b in (r[i+2], r[i+1], r[i])))
    def chunk(t, c): return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(b''.join(rows))) + chunk(b'IEND', b'')
    open(p[:-4] + '.png', 'wb').write(png)
    nz = sum(1 for i in range(off, len(d), 3) if d[i] or d[i+1] or d[i+2])
    print(p.split('/')[-1], 'nonblack px:', nz)
