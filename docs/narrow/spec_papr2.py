import numpy as np, sys
sys.path.insert(0, '.')
from nds import *
rng = np.random.default_rng(7)
nsym = 3000
def qpsk(n): return np.exp(1j*np.pi/4*(2*rng.integers(0,4,n)+1))
def fir(edge, taps=129):
    t = np.arange(taps) - taps // 2
    h = 2 * edge / FS * np.sinc(2 * edge / FS * t) * np.kaiser(taps, 7)
    return h / h.sum()
def bw(x):
    seg = 4096; w = np.hanning(seg); acc = 0; cnt = 0
    for i in range(0, len(x) - seg, seg // 2):
        acc = acc + np.abs(np.fft.fftshift(np.fft.fft(x[i:i+seg] * w))) ** 2; cnt += 1
    P = acc / cnt; f = np.fft.fftshift(np.fft.fftfreq(seg, 1 / FS))
    c = np.cumsum(P) / P.sum()
    above = f[P > P.max() * 10 ** (-26 / 10)]
    return f[np.searchsorted(c, 0.995)] - f[np.searchsorted(c, 0.005)], above.max() - above.min(), f, P
def mer(y, x):
    L = N + NG
    D = 64   # filter delay compensation
    Y = np.array([np.fft.fft(y[n*L+NG+D:n*L+NG+N+D])[BINS % N] for n in range(nsym-2)])
    X = np.array([np.fft.fft(x[n*L+NG:n*L+NG+N])[BINS % N] for n in range(nsym-2)])
    a = (np.conj(X) * Y).sum(0) / (np.abs(X)**2).sum(0)       # per-carrier gain
    return 10 * np.log10(np.mean(np.abs(X)**2) / np.mean(np.abs(Y / a - X)**2))
g = qpsk(nsym * K).reshape(nsym, K)
x = ofdm_mod(g, window=True)
for edge in (240, 250, 260):
    h = fir(edge)
    y = np.convolve(x, h)
    b99, b26, f, P = bw(y)
    print(f"filter edge {edge} Hz: 99% {b99:.0f} Hz, -26 dB {b26:.0f} Hz, MER {mer(y, x):.1f} dB")
h = fir(250)
best = None
for target in (3, 4, 5):
    y = x.copy()
    for it in range(4):
        rms = np.sqrt(np.mean(np.abs(y) ** 2)); a = rms * 10 ** (target / 20); m = np.abs(y)
        y = np.where(m > a, y * a / np.maximum(m, 1e-12), y)
        y = np.convolve(y, h)[64:64 + len(x)]
    yy = np.concatenate([np.zeros(64, complex), y])     # keep the delay the mer() expects
    p = np.abs(y) ** 2
    b99, b26, f, P = bw(y)
    print(f"iterative clip {target} dB (4x): avg/peak(99.99%) {10*np.log10(p.mean()/np.quantile(p,0.9999)):.1f} dB, "
          f"avg/max {10*np.log10(p.mean()/p.max()):.1f} dB, MER {mer(yy, x):.1f} dB, 99% {b99:.0f} Hz, -26 dB {b26:.0f} Hz")
    if target == 4: np.save('psd.npy', np.vstack([f, 10*np.log10(P/P.max())]))
