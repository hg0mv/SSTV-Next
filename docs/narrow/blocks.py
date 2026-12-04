"""NDS-500 data path, block by block, with the real transmit chain.
Block = SYNC (8 symbols) + BI (16 symbols, QPSK, r=1/4) + DATA (240 symbols).
TX: RC-windowed OFDM, 4x iterative envelope clipping at +5 dB with band filtering.
RX: timing from the sync (assumed found, see preamble.py), residual frequency error
(Gaussian, 0.5 Hz rms), pilot channel estimate, soft Viterbi, CRC check."""
import numpy as np, sys, json
sys.path.insert(0, '.')
from nds import *
from preamble import PRE, NP
import sim as S                     # convolutional code (K=7, 133/171) and Viterbi

NBI, NDATA = 16, 240          # BI cells are spread over the whole block (every 16th non-pilot cell)
PBOOST = np.sqrt(2)           # pilot amplitude
NSYM = NP + NBI + NDATA
MODES = {"XR": (1, 984), "R": (2, 1974), "F": (4, 3954)}     # bits per cell, info bits per block

def pilot_mask(nsym, first=0):
    n = np.arange(first, first + nsym)[:, None]; k = np.arange(K)[None, :]
    return (k + n) % 4 == 0

def interleave_perm(L):
    s = int(round(L * 0.618))
    while np.gcd(s, L) != 1: s += 1
    return (np.arange(L) * s + 13) % L

def fir(edge, taps=401, beta=8):
    t = np.arange(taps) - taps // 2
    h = 2 * edge / FS * np.sinc(2 * edge / FS * t) * np.kaiser(taps, beta)
    return h / h.sum()
H_TX = fir(250)                 # 401 taps (50 ms), Kaiser beta 8, cut-off +-250 Hz around the centre
HD = len(H_TX) // 2

def tx_chain(x, clip_db=5.0):
    if clip_db is None: return np.convolve(x, H_TX)[HD:HD + len(x)]   # filter only
    y = x.copy()
    for _ in range(4):
        rms = np.sqrt(np.mean(np.abs(y) ** 2)); a = rms * 10 ** (clip_db / 20); m = np.abs(y)
        y = np.where(m > a, y * a / np.maximum(m, 1e-12), y)
        y = np.convolve(y, H_TX)[HD:HD + len(x)]
    return y

def mapper(bits, bpc):
    if bpc == 1: return (1 - 2 * bits).astype(complex) * np.exp(1j * np.pi / 4)
    if bpc == 2: return S.qpsk_map(bits)
    return S.qam16_map(bits)

def llrs(eq, nv, bpc):
    if bpc == 1:
        z = eq * np.exp(-1j * np.pi / 4); return 4 * z.real / nv
    if bpc == 2:
        l = np.empty(len(eq) * 2); s2 = np.sqrt(2)
        l[0::2] = 2 * s2 * eq.real / nv; l[1::2] = 2 * s2 * eq.imag / nv; return l
    a = 1 / np.sqrt(10); l = np.empty(len(eq) * 4)
    for i, c in enumerate([eq.real, eq.imag]):
        x = c / a
        l[2 * i::4] = x * 4 * a * a / nv; l[2 * i + 1::4] = (2 - np.abs(x)) * 4 * a * a / nv
    return l

def one_block(rng, mode, chan, snr, clip_db=5.0):
    bpc, ninfo = MODES[mode]
    pil = pilot_mask(NBI + NDATA)
    grid = np.zeros((NBI + NDATA, K), complex)
    pref = np.exp(1j * np.pi / 4 * (2 * rng.integers(0, 4, grid.shape) + 1))
    pref = pref * PBOOST
    grid[pil] = pref[pil]
    allc = np.argwhere(~pil)                       # all non-pilot cells, symbol by symbol
    isbi = (np.arange(len(allc)) % 16) == 0
    # BI: 60 bits -> r1/2 (132) -> repeated twice (264) -> QPSK on the 132 data cells of 16 symbols
    bi = rng.integers(0, 2, 60)
    bic = np.tile(S.conv_encode(bi), 2)
    bcells = allc[isbi]
    assert len(bcells) * 2 == len(bic), (len(bcells), len(bic))
    bperm = interleave_perm(len(bic))
    bis = S.qpsk_map(bic[bperm])
    for (n, k), s in zip(bcells, bis): grid[n, k] = s
    # DATA
    info = rng.integers(0, 2, ninfo)
    coded = S.conv_encode(info)
    dcells = allc[~isbi]
    assert len(dcells) * bpc == len(coded), (len(dcells) * bpc, len(coded))
    perm = interleave_perm(len(coded))
    ds = mapper(coded[perm], bpc)
    for (n, k), s in zip(dcells, ds): grid[n, k] = s
    full = np.vstack([PRE, grid])
    x = tx_chain(ofdm_mod(full), clip_db)
    ps = np.mean(np.abs(x) ** 2)
    fo = rng.normal(0, 0.5)
    x = x * np.exp(2j * np.pi * fo * np.arange(len(x)) / FS)
    y, n0 = channel(rng, x, chan, snr, ps)
    L = N + NG
    off = NG - NW // 2                               # FFT window placed inside the guard
    Y = np.array([np.fft.fft(y[(NP + n) * L + off: (NP + n) * L + off + N])[BINS % N] * np.sqrt(K) / N
                  for n in range(NBI + NDATA)])
    Y *= np.exp(2j * np.pi * BINS * (NG - off) / N)[None, :]   # undo the window advance (linear phase)
    Hh = np.zeros_like(Y)
    for k in range(K):
        idx = np.where(pil[:, k])[0]
        hp = Y[idx, k] / pref[idx, k]
        Hh[:, k] = np.interp(np.arange(len(Y)), idx, hp.real) + 1j * np.interp(np.arange(len(Y)), idx, hp.imag)
    Ht = Hh.copy()                                 # time smoothing, 5 symbols (+-60 ms)
    w5 = np.array([1, 2, 3, 2, 1]) / 9.0
    for k in range(K):
        Ht[2:-2, k] = np.convolve(Hh[:, k], w5, 'valid')
    Hs = Ht.copy(); Hs[:, 1:-1] = (Ht[:, :-2] + 2 * Ht[:, 1:-1] + Ht[:, 2:]) / 4
    nvar = n0 * FS * K / N * 1.25
    def dec(cells, perm_, bpc_, ncoded):
        r = np.array([Y[n, k] for n, k in cells]); h = np.array([Hs[n, k] for n, k in cells])
        h2 = np.maximum(np.abs(h) ** 2, 1e-9)
        l = np.clip(llrs(r / h, nvar / h2, bpc_), -50, 50)[:ncoded]
        d = np.zeros(ncoded); d[perm_] = l
        return d
    lb = dec(bcells, bperm, 2, len(bic))
    lb = lb[:len(bic) // 2] + lb[len(bic) // 2:]
    bi_ok = np.array_equal(S.viterbi(lb), bi)
    ld = dec(dcells, perm, bpc, len(coded))
    data_ok = np.array_equal(S.viterbi(ld), info)
    return bi_ok, data_ok

if __name__ == "__main__":
    mode, chan = sys.argv[1], sys.argv[2]
    snrs = [float(s) for s in sys.argv[3].split(",")]
    nb = int(sys.argv[4]); clip_db = None if sys.argv[5] == "none" else float(sys.argv[5])
    rng = np.random.default_rng(hash((mode, chan, sys.argv[5])) % 2**32)
    for snr in snrs:
        r = [one_block(rng, mode, chan, snr, clip_db) for _ in range(nb)]
        print(json.dumps({"mode": mode, "chan": chan, "clip": sys.argv[5], "snr": snr,
                          "bi": sum(a for a, b in r) / nb, "data": sum(b for a, b in r) / nb,
                          "both": sum(a and b for a, b in r) / nb}), flush=True)
