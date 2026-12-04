import numpy as np, sys
sys.path.insert(0, '.')
from nds import *
from blocks import tx_chain, pilot_mask, PBOOST
from preamble import PRE
rng = np.random.default_rng(5)
xs = []
for b in range(6):
    pil = pilot_mask(256); g = np.exp(1j*np.pi/4*(2*rng.integers(0,4,(256,K))+1)); g[pil] *= PBOOST
    xs.append(np.vstack([PRE, g]))
x = ofdm_mod(np.vstack(xs))
def bw(y):
    seg = 4096; w = np.hanning(seg); acc = 0; cnt = 0
    for i in range(0, len(y) - seg, seg // 2):
        acc = acc + np.abs(np.fft.fftshift(np.fft.fft(y[i:i+seg] * w))) ** 2; cnt += 1
    f = np.fft.fftshift(np.fft.fftfreq(seg, 1 / FS)); c = np.cumsum(acc) / acc.sum()
    ab = f[acc > acc.max() * 10 ** -2.6]
    return f[np.searchsorted(c, .995)] - f[np.searchsorted(c, .005)], ab.max() - ab.min(), f, 10*np.log10(acc/acc.max())
def stats(y, lab):
    p = np.abs(y) ** 2
    b99, b26, f, P = bw(y)
    L = N + NG; n = len(y) // L - 1
    X = np.array([np.fft.fft(x[i*L+NG:i*L+NG+N])[BINS % N] for i in range(n)])
    Y = np.array([np.fft.fft(y[i*L+NG:i*L+NG+N])[BINS % N] for i in range(n)])
    a = (np.conj(X) * Y).sum(0) / (np.abs(X)**2).sum(0)
    mer = 10*np.log10(np.mean(np.abs(X)**2) / np.mean(np.abs(Y/a - X)**2))
    print(f"{lab}: avg/PEP(99.99%) {10*np.log10(p.mean()/np.quantile(p,.9999)):.1f} dB, avg/max {10*np.log10(p.mean()/p.max()):.1f} dB, MER {mer:.1f} dB, 99% BW {b99:.0f} Hz, -26 dB BW {b26:.0f} Hz")
    return f, P
stats(x, "window only")
for c in (5, 6, 7):
    f, P = stats(tx_chain(x, c), f"window+clip {c} dB")
    if c == 6: np.save('psd6.npy', np.vstack([f, P]))
lv = [4,5,6,7,8,9,10]
p = np.abs(x)**2/np.mean(np.abs(x)**2)
print("CCDF unclipped:", {l: f"{np.mean(p > 10**(l/10)):.1e}" for l in lv})
