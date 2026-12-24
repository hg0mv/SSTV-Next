# Testing NDS-500 with SSTV Next 1.2-test2

NDS-500 is an experimental digital picture mode in 500 Hz. This test version has it built in.
It has been tested on simulated channels only: your test may be the first one on the air.
**The signal may still change**, so both stations need the same test version.
All other modes work as in 1.1.1.

**New in test2** (the NDS-500 signal is the same as in test1, the two work together):

- The TX mode follows the received picture, also *NDS-500*. Switch: *Auto: same as received*
  at the bottom of the Mode list (on by default).
- Right click on an analog picture being received: *Stop and discard*.
- Scan: after a fragment or a false start it goes on after 6 s of quiet.
- The program asks before quitting.
- Messages in the TRANSMIT panel no longer overprint the folder name or the settings.

## Before you transmit

- The transmission takes 1 to 7 minutes at a steady level. Use reduced power if your radio is
  not rated for continuous digital modes.
- Set the drive so that the ALC just does not act. Switch off the speech processor, and on
  receive the noise reduction, noise blanker and auto notch.
- USB on every band, receive filter 500 Hz or wider around 1500 Hz audio.
- Check that your licence and band plan allow a 500 Hz wide data signal on the frequency.
  Listen first. Proposed on 30 m: dial 10.132 MHz USB.

## Sending

1. Enter your callsign (top right).
2. Mode: *NDS-500 (test)*. Level *R* is the normal one (3 kB in about 2 minutes); *F* is twice
   as fast but needs about 7 dB more signal; *XR* is for weak signals and takes twice as long.
3. *Send*. Sending the same unchanged picture again fills in the blocks the other station lost.

## Receiving

Leave *RX mode* on *Auto (all modes)*. The picture appears from the first blocks and gets sharper.
If blocks are missing at the end, *Ask repeat* sends a request (8 seconds). At the sender a
*Fix* button appears; it sends the missing number of blocks and one more. Nothing is transmitted
without pressing a button.

## What to report

To qsl@hg0mv.hu or https://github.com/hg0mv/SSTV-Next/issues:

- date, UTC, band, distance or path, both radios, power, Windows or Linux
- level (XR, R, F), blocks received ("blocks 11 / 13"), the SNR and offset shown
- whether *Ask repeat* and *Fix* worked
- **most useful: a WAV recording of the received signal**, also when nothing was decoded
  (mono, 8000 Hz or more, not MP3)

`nds_dec -v recording.wav` lists every block of a recording. The mode is described in the
specification (draft 0.2) in `docs/narrow` of the source code.
