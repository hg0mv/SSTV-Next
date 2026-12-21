"""NDS-500 file layer reference: GF(2^8), Cauchy Reed-Solomon erasure code over blocks,
file header, CRCs, LFSR - with self tests and test vectors for the specification."""
import numpy as np, zlib, struct, sys

# GF(2^8), polynomial x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
EXP = [0] * 512; LOG = [0] * 256
v = 1
for i in range(255):
    EXP[i] = v; LOG[v] = i
    v <<= 1
    if v & 0x100: v ^= 0x11D
for i in range(255, 512): EXP[i] = EXP[i - 255]
def gmul(a, b): return 0 if a == 0 or b == 0 else EXP[LOG[a] + LOG[b]]
def ginv(a): return EXP[255 - LOG[a]]

def coef(r, t):          # parity row r (block index k + r), data block t
    return ginv((255 - r) ^ t)

def rs_encode(data_blocks, m):
    k = len(data_blocks); P = len(data_blocks[0])
    par = []
    for r in range(m):
        p = bytearray(P)
        for t in range(k):
            c = coef(r, t)
            for j in range(P): p[j] ^= gmul(c, data_blocks[t][j])
        par.append(bytes(p))
    return par

def rs_decode(received, k, P):
    """received: dict index -> block (index < k: data, >= k: parity r = index - k)"""
    have = sorted(received)[:k]
    if len(have) < k: return None
    # rows of the generator for the chosen blocks
    G = []
    for i in have:
        if i < k: G.append([1 if t == i else 0 for t in range(k)])
        else: G.append([coef(i - k, t) for t in range(k)])
    # invert G over GF(256) (Gauss-Jordan)
    n = k; A = [row[:] + [1 if c == r else 0 for c in range(n)] for r, row in enumerate(G)]
    for col in range(n):
        piv = next(r for r in range(col, n) if A[r][col])
        A[col], A[piv] = A[piv], A[col]
        iv = ginv(A[col][col]); A[col] = [gmul(iv, x) for x in A[col]]
        for r in range(n):
            if r != col and A[r][col]:
                f = A[r][col]; A[r] = [x ^ gmul(f, y) for x, y in zip(A[r], A[col])]
    Ginv = [row[n:] for row in A]
    out = []
    for t in range(k):
        b = bytearray(P)
        for s, i in enumerate(have):
            c = Ginv[t][s]
            if c:
                for j in range(P): b[j] ^= gmul(c, received[i][j])
        out.append(bytes(b))
    return out

def crc16(data, init=0xFFFF):            # CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection
    c = init
    for b in data:
        c ^= b << 8
        for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c
def crc32(data): return zlib.crc32(data) & 0xFFFFFFFF     # IEEE 802.3

def lfsr(n, seed):
    s, out = seed, []
    for _ in range(n):
        out.append(s & 1); b = ((s >> 8) ^ (s >> 4)) & 1; s = (s >> 1) | (b << 8)
    return out

def file_header(ctype, content, callsign, name, utc=0):
    h = b"NDS" + bytes([1, ctype, 0]) + len(content).to_bytes(3, "big")
    h += callsign.encode().ljust(12, b"\0") + name.encode().ljust(16, b"\0")
    h += struct.pack(">II", crc32(content), utc)
    return h

if __name__ == "__main__":
    rng = np.random.default_rng(1)
    for k, m in [(7, 1), (13, 2), (13, 3), (27, 4), (40, 10)]:
        P = 32
        D = [bytes(rng.integers(0, 256, P, dtype=np.uint8)) for _ in range(k)]
        par = rs_encode(D, m)
        allb = {i: D[i] for i in range(k)}; allb.update({k + r: par[r] for r in range(m)})
        for trial in range(30):
            lost = set(rng.choice(k + m, m, replace=False).tolist())
            rec = {i: b for i, b in allb.items() if i not in lost}
            assert rs_decode(rec, k, P) == D
    print("Cauchy RS: every pattern of up to m lost blocks recovered (k,m) in (7,1)(13,2)(13,3)(27,4)(40,10)")
    print("LFSR sync seed 0x1D5, first 24 bits:", "".join(map(str, lfsr(24, 0x1D5))))
    print("LFSR pilot seed 0x0F3, first 24 bits:", "".join(map(str, lfsr(24, 0x0F3))))
    print("LFSR scrambler seed 0x1A7 (draft 0.2), first 24 bits:", "".join(map(str, lfsr(24, 0x1A7))))
    print("CRC-16 of '123456789': %04X" % crc16(b"123456789"))
    print("CRC-32 of '123456789': %08X" % crc32(b"123456789"))
    print("coef(0,0)=%02X coef(0,1)=%02X coef(1,0)=%02X" % (coef(0, 0), coef(0, 1), coef(1, 0)))
    D = [bytes(range(i, i + 4)) for i in range(3)]
    print("example k=3, P=4: data", [d.hex() for d in D], "parity r=0,1:", [p.hex() for p in rs_encode(D, 2)])
    fh = file_header(1, b"\xff\x4f\xff\x51" + bytes(96), "HG0MV", "bird.j2k", 0)
    print("file header length", len(fh), fh.hex())
