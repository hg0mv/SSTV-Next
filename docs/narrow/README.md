# NDS-500 - Narrow Digital SSTV in 500 Hz (draft 0.2, Dec 2026)

A proposed digital picture mode that fits a 500 Hz channel (IARU R1 30 m narrow-band segment):
11-carrier OFDM (445 Hz at 99 %, 475 Hz at -26 dB), K=7 convolutional code, 7.92 s blocks each
with its own sync, Cauchy Reed-Solomon erasure code across blocks, repeat requests with fresh
parity blocks. The full specification for discussion is published as a document by HG0MV.

## Changes from draft 0.1 to draft 0.2

The PDF here still describes draft 0.1; the program (`nds*.c`) follows draft 0.2. The two do not
understand each other's data. The version field of the Block Info stays 0, because draft 0.1 was
never on the air.

1. **Scrambler.** The information bits of a block (payload, CRC-32 and padding, but not the
   6 zero tail bits) are XORed with the LFSR sequence of seed 0x1A7, started again in every
   block, before the convolutional code; the receiver does the same after the Viterbi decoder.
   The CRC-32 is computed over the unscrambled payload. The Block Info is not scrambled.
   Test vector, first 24 bits: `111001011100101110010111`.
   Reason: constant data gave steady carriers instead of a noise-like signal. Good blocks in
   the C receiver (AWGN, SNR in 2500 Hz, 30 to 45 blocks each):

   | Block | SNR | Draft 0.1 | Draft 0.2 |
   | --- | --- | --- | --- |
   | repeat request | -6 dB | 16 % | 96 % |
   | XR, all zeros | 0 dB | 0 % | 100 % |
   | R, all zeros | +20 dB | 0 % | 100 % |
   | F, all ones | +20 dB | 0 % | 100 % |

   With random data there is no loss. The Python simulations use random bits, so their results
   stay valid; they do not contain the scrambler.
2. **The UTC time of a file sent again must not change.** The file ID does not cover the time in
   the header, so the same file with another time would have the same ID but a different first
   block and different parity: blocks of the two do not fit together.
3. **"Blocks sent n"** is the index after the last block of the transmission, also when only
   fresh parity blocks are sent, so that a receiver knows when the transmission ends.

## Files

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
