"""NDS-500 preamble: 8 OFDM symbols, all 11 carriers BPSK with a fixed sequence (240 ms).
Detector: coherent correlation over a frequency grid (+-110 Hz, 2 Hz steps), parabolic refinement."""
import numpy as np, sys, json
sys.path.insert(0, '.')
from nds import *

def lfsr_bits(n, seed=0x1D5):
    s, out = seed, []
    for _ in range(n):
        b = ((s >> 8) ^ (s >> 4)) & 1          # x^9 + x^5 + 1
        out.append(s & 1); s = (s >> 1) | (b << 8)
    return np.array(out)

NP = 8
PRE = (1 - 2 * lfsr_bits(NP * K)).reshape(NP, K).astype(complex)
REF = ofdm_mod(PRE)[: NP * (N + NG)]
REF_E = np.sum(np.abs(REF) ** 2)
FGRID = np.arange(-110, 111, 2.0)

def detect(r):
    n = len(r); L = len(REF)
    t = np.arange(n) / FS
    nfft = 1 << int(np.ceil(np.log2(n + L)))
    Rf = np.conj(np.fft.fft(REF, nfft))
    e = np.convolve(np.abs(r) ** 2, np.ones(L), 'valid')          # window energy
    best = (0, 0, 0); grid = []
    for f in FGRID:
        c = np.fft.ifft(np.fft.fft(r * np.exp(-2j * np.pi * f * t), nfft) * Rf)[: n - L + 1]
        m = np.abs(c) ** 2 / (e * REF_E + 1e-20)
        i = int(np.argmax(m)); grid.append(m[i])
        if m[i] > best[0]: best = (m[i], i, f)
    j = list(FGRID).index(best[2])
    if 0 < j < len(FGRID) - 1:                                     # parabolic frequency refinement
        a, b, c3 = grid[j - 1], grid[j], grid[j + 1]
        d = 0.5 * (a - c3) / (a - 2 * b + c3 + 1e-20)
        f = best[2] + 2.0 * np.clip(d, -0.5, 0.5)
    else: f = best[2]
    return best[0], best[1], f

if __name__ == "__main__":
    rng = np.random.default_rng(int(sys.argv[2]) if len(sys.argv) > 2 else 3)
    what = sys.argv[1]
    if what == "noise":                                            # metric on noise only (false alarms)
        ms = []
        for _ in range(int(sys.argv[3])):
            r = rng.standard_normal(3 * FS) + 1j * rng.standard_normal(3 * FS)
            ms.append(detect(r)[0])
        print(json.dumps({"noise_max": sorted(ms)[-10:], "median": float(np.median(ms))}))
    else:
        chan = what; thr = float(sys.argv[3])
        for snr in [float(s) for s in sys.argv[4].split(",")]:
            ok = 0; ferr = []; trials = int(sys.argv[5])
            for _ in range(trials):
                g = (1 - 2 * rng.integers(0, 2, (20, K))) * np.exp(1j * np.pi / 4)
                x = np.concatenate([ofdm_mod(PRE)[: NP * (N + NG)], ofdm_mod(g)])
                ps = np.mean(np.abs(x) ** 2)
                off = rng.integers(2000, 6000); fo = rng.uniform(-100, 100)
                sig = np.concatenate([np.zeros(off, complex), x, np.zeros(3000, complex)])
                sig = sig * np.exp(2j * np.pi * fo * np.arange(len(sig)) / FS)
                y, _ = channel(rng, sig, chan, snr, ps)
                m, i, f = detect(y)
                dl = {"awgn": 0, "moderate": 8, "poor": 16}[chan]
                if m > thr and -8 <= i - off <= dl + 8 and abs(f - fo) < 3: ok += 1; ferr.append(f - fo)
            print(json.dumps({"chan": chan, "snr": snr, "pd": ok / trials,
                              "ferr_rms": float(np.sqrt(np.mean(np.square(ferr)))) if ferr else None}), flush=True)
