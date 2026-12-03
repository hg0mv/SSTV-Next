# Narrow digital picture mode (< 500 Hz) - feasibility study, Dec 2026

Goal: a picture mode that fits the 500 Hz limit of the 30 m band (IARU R1: 10.130-10.150 MHz,
narrow band modes, 500 Hz).

Simulated design (`sim.py`, complex baseband, 8 kHz): OFDM with 11 carriers, 41.67 Hz spacing
(Tu 24 ms + 6 ms guard) = 458 Hz; scattered pilots (1 in 4); convolutional code K=7 with soft
Viterbi; interleaving over the whole picture. Perfect time and frequency sync assumed (a real
receiver loses perhaps 1-2 dB). SNR in 2500 Hz, as SSTV and WSJT quote it.

Lowest SNR with an error-free 3 kB picture (4 runs each):

| Mode        | Net rate | 3 kB picture | AWGN  | CCIR moderate (1 ms, 0.5 Hz) | CCIR poor (2 ms, 1 Hz) |
|-------------|---------:|-------------:|------:|------:|------:|
| QPSK 1/2    | 275 bps  | 90 s         | -2 dB | +1 dB | +2 dB |
| QPSK 2/3    | 366 bps  | 67 s         | -1 dB | +3 dB | +4 dB |
| 16-QAM 1/2  | 549 bps  | 45 s         | +3 dB | +7 dB | +7 dB |
| 16-QAM 2/3  | 729 bps  | 34 s         | +6 dB | +13 dB | +11 dB |

A 3 kB JPEG 2000 picture (320x256) is already well watchable; 1.5 kB is soft but recognisable.
The Reed-Solomon file layer and BSR of the HamDRM part can be reused on top.
