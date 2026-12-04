# NDS-500 - Narrow Digital SSTV in 500 Hz (draft 0.1, Dec 2026)

A proposed digital picture mode that fits a 500 Hz channel (IARU R1 30 m narrow-band segment):
11-carrier OFDM (445 Hz at 99 %, 475 Hz at -26 dB), K=7 convolutional code, 7.92 s blocks each
with its own sync, Cauchy Reed-Solomon erasure code across blocks, repeat requests with fresh
parity blocks. The full specification for discussion is published as a document by HG0MV.

Simulation and reference code (Python 3, numpy):

| File | What |
| --- | --- |
| `nds.py` | common parameters, windowed OFDM modulator, Watterson channel |
| `preamble.py` | sync symbols, detector, detection / false alarm simulation |
| `blocks.py` | one block end to end: transmit chain with clipping, channel, pilot estimate, Viterbi |
| `sim.py` | convolutional code and soft Viterbi (also the first, simplified study) |
| `filelayer.py` | GF(2^8), Cauchy RS erasure code, CRCs, LFSR, file header; prints the test vectors |
| `spec_papr2.py`, `papr_final.py` | spectrum, peak-to-average ratio, clipping |
| `results/` | raw simulation output (JSON lines); `blk_all.json`, `file_curves.json` summaries |

Run `python3 filelayer.py` for the test vectors, `python3 blocks.py R moderate 0,1,2 80 6`
for block success rates (level, channel, SNR list, blocks, clipping dB or `none`).
