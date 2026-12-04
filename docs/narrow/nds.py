"""NDS-500 common definitions: OFDM parameters, windowed modulator, clipping, channels."""
import numpy as np

FS = 8000
N, NG = 192, 48            # Tu 24 ms, guard 6 ms
NW = 16                    # raised-cosine edge, 2 ms (taken from the guard)
K = 11
DF = FS / N                # 41.667 Hz
FC = 1500.0                # audio centre
BINS = np.arange(K) - K // 2
TS = (N + NG) / FS         # 30 ms

def rc_window():
    t = (np.arange(NW) + 0.5) / NW
    return 0.5 - 0.5 * np.cos(np.pi * t)

def ofdm_mod(grid, window=True):
    """grid: (nsym, K) complex -> complex baseband (around 0 Hz) with RC edges."""
    nsym = grid.shape[0]
    X = np.zeros((nsym, N), complex); X[:, BINS % N] = grid
    x = np.fft.ifft(X, axis=1) * N / np.sqrt(K)
    L = N + NG
    out = np.zeros(nsym * L + NW, complex)
    w = rc_window()
    for n in range(nsym):
        s = np.concatenate([x[n, -NG:], x[n], x[n, :NW]])       # prefix + symbol + suffix for the taper
        if window:
            s[:NW] *= w; s[-NW:] *= w[::-1]
        else:
            s = s[:L]
        out[n * L:n * L + len(s)] += s
    return out

def to_audio(xb):
    t = np.arange(len(xb)) / FS
    return np.real(xb * np.exp(2j * np.pi * FC * t)) * np.sqrt(2)

def clip(xb, ratio_db):
    """envelope clipping at ratio_db above rms, then band filtering (FFT mask +-260 Hz)"""
    rms = np.sqrt(np.mean(np.abs(xb) ** 2))
    a = rms * 10 ** (ratio_db / 20)
    m = np.abs(xb)
    y = np.where(m > a, xb * a / np.maximum(m, 1e-12), xb)
    Y = np.fft.fft(y); f = np.fft.fftfreq(len(y), 1 / FS)
    Y[np.abs(f) > 260] = 0
    return np.fft.ifft(Y)

def papr_ccdf(xb, levels_db):
    p = np.abs(xb) ** 2 / np.mean(np.abs(xb) ** 2)
    return [float(np.mean(p > 10 ** (l / 10))) for l in levels_db]

def watterson(rng, n, delay_ms, spread_hz):
    fs_c = 50.0
    nc = int(n / FS * fs_c) + 50
    gs = []
    for _ in range(2):
        w = (rng.standard_normal(nc) + 1j * rng.standard_normal(nc)) / np.sqrt(2)
        sig = spread_hz / 2 / fs_c
        f = np.fft.fftfreq(nc)
        Hf = np.exp(-f ** 2 / (2 * sig ** 2))
        g = np.fft.ifft(np.fft.fft(w) * np.sqrt(Hf)); g /= np.sqrt(np.mean(np.abs(g) ** 2))
        t = np.arange(n) / FS * fs_c
        gs.append((np.interp(t, np.arange(nc), g.real) + 1j * np.interp(t, np.arange(nc), g.imag)) / np.sqrt(2))
    return gs[0], gs[1], int(round(delay_ms * FS / 1000))

CHANNELS = {"awgn": None, "moderate": (1.0, 0.5), "poor": (2.0, 1.0)}

def channel(rng, x, chan, snr_db, ps=None):
    if ps is None: ps = np.mean(np.abs(x) ** 2)
    if CHANNELS[chan] is None: y = x.copy()
    else:
        g0, g1, d = watterson(rng, len(x), *CHANNELS[chan])
        y = g0 * x + g1 * np.concatenate([np.zeros(d), x[:-d]])
    n0 = ps / (10 ** (snr_db / 10) * 2500)
    return y + np.sqrt(n0 * FS / 2) * (rng.standard_normal(len(y)) + 1j * rng.standard_normal(len(y))), n0
