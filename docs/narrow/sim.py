#!/usr/bin/env python3
"""Feasibility simulation: a narrow (< 500 Hz) OFDM picture mode on HF.
Complex baseband at 8 kHz. 11 carriers, 41.67 Hz spacing (Tu 24 ms) + 6 ms guard,
scattered pilots (1 in 4), convolutional code K=7 r=1/2 (or punctured 2/3) with soft Viterbi,
random interleaver over the whole picture. Channels: AWGN, Watterson CCIR moderate
(2 paths, 1 ms, 0.5 Hz) and poor (2 ms, 1 Hz). SNR is given in 2500 Hz, as for SSTV/WSJT."""
import numpy as np, sys, json

FS = 8000
N, NG = 192, 48            # Tu = 24 ms, guard 6 ms
K = 11                     # carriers -> 11 * 41.67 = 458 Hz
DF = FS / N
rng = np.random.default_rng(1)

# ---------- convolutional code K=7 (133, 171) ----------
G = [0o133, 0o171]
NS = 64
def parity(x): return bin(x).count("1") & 1
OUT = np.array([[[parity((s << 1 | b) & G[i]) if False else parity(((b << 6) | s) & G[i]) for i in range(2)] for b in range(2)] for s in range(NS)])
NEXT = np.array([[((b << 6) | s) >> 1 for b in range(2)] for s in range(NS)])

def conv_encode(bits):
    s, out = 0, []
    for b in np.concatenate([bits, np.zeros(6, int)]):
        out += [parity(((b << 6) | s) & G[0]), parity(((b << 6) | s) & G[1])]
        s = ((b << 6) | s) >> 1
    return np.array(out, int)

# predecessor tables for vectorised Viterbi
PREV = [[] for _ in range(NS)]
for s in range(NS):
    for b in range(2):
        PREV[NEXT[s, b]].append((s, b))
P0 = np.array([PREV[t][0][0] for t in range(NS)]); B0 = np.array([PREV[t][0][1] for t in range(NS)])
P1 = np.array([PREV[t][1][0] for t in range(NS)]); B1 = np.array([PREV[t][1][1] for t in range(NS)])
O0 = OUT[P0, B0]; O1 = OUT[P1, B1]       # (64, 2) expected bits
S0 = 1 - 2 * O0; S1 = 1 - 2 * O1          # +1 for bit 0

def viterbi(llr):                         # llr > 0: bit 0 likely; erased = 0
    n = len(llr) // 2
    L = llr.reshape(n, 2)
    pm = np.full(NS, -1e9); pm[0] = 0
    dec = np.zeros((n, NS), np.uint8)
    for t in range(n):
        m0 = pm[P0] + (S0 * L[t]).sum(1)
        m1 = pm[P1] + (S1 * L[t]).sum(1)
        c = m1 > m0
        dec[t] = c
        pm = np.where(c, m1, m0)
        pm -= pm.max()
    s = 0; bits = np.zeros(n, int)
    for t in range(n - 1, -1, -1):
        c = dec[t, s]
        p, b = (P1[s], B1[s]) if c else (P0[s], B0[s])
        bits[t] = b; s = p
    return bits[:-6]

PUNCT = {"1/2": np.array([1, 1]), "2/3": np.array([1, 1, 1, 0])}   # 2/3: drop every 4th coded bit

# ---------- modulation ----------
def qpsk_map(b): return ((1 - 2 * b[0::2]) + 1j * (1 - 2 * b[1::2])) / np.sqrt(2)
def qam16_map(b):
    def lv(a, c): return (1 - 2 * a) * (2 - (1 - 2 * c))   # a: sign, c: inner/outer (gray)
    return (lv(b[0::4], b[1::4]) + 1j * lv(b[2::4], b[3::4])) / np.sqrt(10)
def demap(y, h2, nv, mod):
    # y already equalised; nv: noise variance after equalisation per symbol
    if mod == "qpsk":
        s = np.sqrt(2)
        l = np.empty(len(y) * 2)
        l[0::2] = 2 * s * y.real / nv * 1; l[1::2] = 2 * s * y.imag / nv
        return l
    a = 1 / np.sqrt(10)
    out = np.empty(len(y) * 4)
    for i, comp in enumerate([y.real, y.imag]):
        x = comp / a
        sign = x                                  # max-log LLRs for gray 4-PAM (-3,-1,1,3)
        inner = 2 - np.abs(x)
        out[2 * i::4] = sign * 4 * a * a / nv * 1
        out[2 * i + 1::4] = inner * 4 * a * a / nv
    return out

# ---------- channel ----------
def watterson(n, delay_ms, spread_hz):
    if spread_hz == 0: return None
    paths = []
    fs_c = 50.0                                   # tap processes at 50 Hz, then interpolated
    nc = int(n / FS * fs_c) + 50
    for _ in range(2):
        w = (rng.standard_normal(nc) + 1j * rng.standard_normal(nc)) / np.sqrt(2)
        sig = spread_hz / 2 / fs_c                # 2-sigma spread
        f = np.fft.fftfreq(nc)
        Hf = np.exp(-f ** 2 / (2 * (sig / 1) ** 2 + 1e-12))
        g = np.fft.ifft(np.fft.fft(w) * np.sqrt(Hf))
        g /= np.sqrt(np.mean(np.abs(g) ** 2))
        t = np.arange(n) / FS * fs_c
        gi = np.interp(t, np.arange(nc), g.real) + 1j * np.interp(t, np.arange(nc), g.imag)
        paths.append(gi / np.sqrt(2))
    return paths, int(round(delay_ms * FS / 1000))

def run(mod, rate, chan, snr_db, nbytes=3072):
    bpsym = 2 if mod == "qpsk" else 4
    info = rng.integers(0, 2, nbytes * 8)
    coded = conv_encode(info)
    p = PUNCT[rate]; keep = np.resize(p, len(coded)).astype(bool)
    tx = coded[keep]
    perm = rng.permutation(len(tx))
    txi = tx[perm]
    # frame grid: pilots where (k + n) % 4 == 0
    ndata_needed = int(np.ceil(len(txi) / bpsym))
    nsym = 0; cnt = 0
    while cnt < ndata_needed:
        cnt += sum(1 for k in range(K) if (k + nsym) % 4); nsym += 1
    nsym += 4                                      # tail of pilots for interpolation
    grid = np.zeros((nsym, K), complex); pil = np.zeros((nsym, K), bool)
    for n in range(nsym):
        for k in range(K):
            pil[n, k] = (k + n) % 4 == 0 or n >= nsym - 4
    bits = np.concatenate([txi, rng.integers(0, 2, (ndata_needed * bpsym - len(txi)))])
    syms = qpsk_map(bits) if mod == "qpsk" else qam16_map(bits)
    dpos = np.argwhere(~pil)[:ndata_needed]
    for (n, k), s in zip(dpos, syms): grid[n, k] = s
    pref = np.exp(1j * np.pi / 4 * rng.integers(0, 8, (nsym, K)))
    grid[pil] = pref[pil]
    # OFDM modulate: carriers centred around 0 (baseband)
    bins = np.arange(K) - K // 2
    X = np.zeros((nsym, N), complex); X[:, bins % N] = grid
    x = np.fft.ifft(X, axis=1) * N / np.sqrt(K)
    x = np.concatenate([x[:, -NG:], x], 1).reshape(-1)
    ps = np.mean(np.abs(x) ** 2)
    # channel
    if chan == "awgn": y = x.copy()
    else:
        d, sp = {"moderate": (1.0, 0.5), "poor": (2.0, 1.0)}[chan]
        (g0, g1), dly = watterson(len(x), d, sp)
        y = g0 * x + g1 * np.concatenate([np.zeros(dly), x[:-dly]])
    snr = 10 ** (snr_db / 10)
    n0 = ps / (snr * 2500)
    y = y + np.sqrt(n0 * FS / 2) * (rng.standard_normal(len(y)) + 1j * rng.standard_normal(len(y)))
    # demodulate
    Y = y.reshape(nsym, N + NG)[:, NG:]
    Y = np.fft.fft(Y, axis=1)[:, bins % N] * np.sqrt(K) / N
    H = np.zeros((nsym, K), complex)
    for k in range(K):                             # time interpolation of the pilots per carrier
        idx = np.where(pil[:, k])[0]
        hp = Y[idx, k] / pref[idx, k]
        H[:, k] = np.interp(np.arange(nsym), idx, hp.real) + 1j * np.interp(np.arange(nsym), idx, hp.imag)
    # smooth across frequency (3-tap) to reduce estimation noise
    Hs = H.copy(); Hs[:, 1:-1] = (H[:, :-2] + 2 * H[:, 1:-1] + H[:, 2:]) / 4
    H = Hs                                         # frequency smoothing on every channel
    nv_sub = n0 * FS / N * K / N * N / K          # noise variance per subcarrier sample (normalised)
    nv_sub = n0 * FS / (N / 1) * (K / 1) / K / 1  # equivalently n0 * DF * K / K
    nv_sub = n0 * DF * K / K * (N / N)
    # empirical noise variance from pilots (robust)
    rd = np.array([Y[n, k] for n, k in dpos]); hd = np.array([H[n, k] for n, k in dpos])
    eq = rd / hd
    h2 = np.abs(hd) ** 2
    nvar = n0 * FS * K / N * 1.25                  # noise per carrier (+25 % for the estimation error);
                                                   # a real receiver measures it on unused bins
    llr = demap(eq, h2, nvar / np.maximum(h2, 1e-6), mod)[:len(txi)] if False else None
    # per-symbol noise variance after equalisation
    nv_eq = nvar / np.maximum(h2, 1e-6)
    if mod == "qpsk":
        l = np.empty(len(eq) * 2); s2 = np.sqrt(2)
        l[0::2] = 2 * s2 * eq.real / nv_eq; l[1::2] = 2 * s2 * eq.imag / nv_eq
    else:
        a = 1 / np.sqrt(10); l = np.empty(len(eq) * 4)
        for i, c in enumerate([eq.real, eq.imag]):
            x_ = c / a
            l[2 * i::4] = x_ * 4 * a * a / nv_eq
            l[2 * i + 1::4] = (2 - np.abs(x_)) * 4 * a * a / nv_eq
    l = np.clip(l[:len(txi)], -50, 50)
    deint = np.zeros(len(tx)); deint[perm] = l
    full = np.zeros(len(coded)); full[keep] = deint
    dec = viterbi(full)
    ber = np.mean(dec != info)
    t_sec = len(x) / FS
    return ber, t_sec

if __name__ == "__main__":
    mod, rate, chan = sys.argv[1], sys.argv[2], sys.argv[3]
    snrs = [float(s) for s in sys.argv[4].split(",")]
    trials = int(sys.argv[5]) if len(sys.argv) > 5 else 2
    for s in snrs:
        bers = []; ts = 0
        for _ in range(trials):
            b, ts = run(mod, rate, chan, s); bers.append(b)
        print(json.dumps({"mod": mod, "rate": rate, "chan": chan, "snr": s, "ber": float(np.mean(bers)),
                          "ok": int(sum(b == 0 for b in bers)), "trials": trials, "sec_3kB": round(ts, 1)}), flush=True)
