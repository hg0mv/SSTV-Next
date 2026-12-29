# Changelog

## 1.2 (not released yet)

### Added
- **RX on / RX off button** next to the audio input: off, nothing is received, decoded or saved
  (for example while the radio is switched off and the sound card delivers noise). Sending
  still works. It ends the scan; starting the scan switches the receiver on again, and a scan
  ended while still searching switches it off again if it was off before. The program
  always starts with the receiver on.
- **Scanner: 10.132 MHz** (USB, 30 m, narrow mode MP73-N only) and **27.700 MHz** (USB) in the
  frequency list. In a new installation 27.700 is ticked, 10.132 is not; saved ticks are kept.
- **Better pictures from weak signals**: the picture is taken through a narrower filter
  (+-750 Hz) where the measured SNR of the lines is low, and through the normal one (+-1100 Hz)
  where it is good, with a smooth change between 14 and 22 dB, so that a fade (QSB) is handled
  line by line. On the simulated channel (white noise) the gain is about 2 dB PSNR from 3 to
  15 dB SNR; fine edges are a little softer there. Automatic, nothing to set; also in *sstv_dec*.
- **Wavelog upload** (off by default): every logged QSO is also sent to your Wavelog server.
  *Log list* > *Wavelog...*. A QSO that cannot be sent waits in a queue, also over a restart.
- **New release notice**: the header says when a newer stable release is out, and a click
  opens the download page. Nothing is downloaded or installed. It asks GitHub at most once a
  day; switch: *Update check* in the *Radio* window.
- **1750 Hz tone** to open an FM repeater: *Radio* window, *Repeater* row: off (the default),
  0.5 s or 1 s. It is sent after the PTT and before every transmission of a picture (and of a
  digital repeat request or fix), followed by a short pause; not before the tune and level tones.
- **Quit question**: the window's close button (Alt+F4) and Ctrl+Q ask *Quit SSTV Next?* first,
  so that a stray click cannot end a reception or a transmission. Enter quits, Esc cancels.
- **NDS-500, narrow digital SSTV in 500 Hz** (experimental, draft 0.2; `docs/narrow`):
  new transmit mode *NDS-500 (test)* in the mode menu (level XR, R or F, picture of 2 to 5 kB)
  and automatic reception next to the other modes. The picture appears from the first blocks
  and sharpens as more arrive; lost blocks are filled in when the same picture is sent again.
  Command line tools: `nds_enc` and `nds_dec`. The receiver has an automatic notch against steady carriers. `nds_enc`
  makes a JPEG 2000 picture of a chosen size (3 kB by default) from any picture.
  *Ask repeat* sends a repeat request for the missing blocks; the sender's program shows *Fix*,
  which sends that many new parity blocks (and one more).
- **Stop and discard**: right click on the picture being received drops a false reception
  (nothing is saved); the scanner goes on at once.
- **The TX mode follows the received picture** (also *Digital DRM* and *NDS-500*), so that the reply goes
  out in the same mode: at a clean VIS header, or when a whole picture without one is in.
  A fragment or noise does not change it. Switch: *Auto: same as received* at the bottom of
  the Mode list (on by default). (Asked by David KI6ZHD.)

### Fixed
- **Scanner: no visible way to stop it.** While scanning, the button now reads *Stop* and the
  frequency. A click also ends the scan from the pause after a transmission (before, it
  started the scan again).
- **Scanner: the radio stayed in DATA mode.** Stop (or quitting) while the scanner is still
  searching gives the radio the mode it had before. On a station (being received, just
  received, or after your transmission) the mode stays, so that you can answer.
- **Ask repeat of a digital (HamDRM) picture opened a reply** when RECEIVED had pictures: the
  hidden *Reply* button in the same place took the click.
- **The scanner could stay on one frequency for ever** when short false receptions came
  less than about 50 s apart: each one started the waiting again. Only a whole picture (or a
  digital signal) now gets the 45 s *F1: send* offer, and a later fragment does not extend
  it; after a fragment alone the scanner goes on after 6 s of quiet.
- **Messages in the TRANSMIT panel were printed over the folder name** and neither could be read.

## 1.1.1 (2026-12-21)

### Changed
- **HG0MV logo on the main window**: small in the header next to the version, and large
  in the empty picture area while waiting for the first picture (`data/hg0mv-logo.png`,
  `logo.h` made from it with `data/mklogo.py`).
- **Only whole pictures are saved by themselves**: a picture cut short (signal lost and
  not back by its expected end, transmit started, end of a WAV recording) is no longer
  saved as `_part.png`. The status says "Picture cut at line N of M - not saved". *Save now*
  still saves a partial picture, also one waiting for its signal after a fade. An unsaved
  partial copy still helps the combined picture when the same picture comes again in full.
  A digital (HamDRM) picture with missing segments is shown but not saved either.

### Fixed
- **Scottie pictures did not continue after a fade**: the check whether the signal came
  back in step with the cut picture missed by the 9 ms extra sync pulse of the Scottie
  modes, so the rest was taken as a new picture. Now the picture continues and is saved
  whole (tested: Scottie S2, Martin M1 and PD120 with a 12 s fade).

### Fixed (feedback from David KI6ZHD)
- **Radio dialog: List next to PTT on wrote the CAT port.** A serial port picked from the
  list of the *PTT on* field went into the CAT *Port* field (and left *PTT on* empty).
- **Waterfall speed had no effect**: the tuning panel was redrawn only every 200 ms, slower
  than any of the speeds. It is now redrawn once per waterfall row (40, 80 or 160 ms).
- **Big waterfall** makes the TUNING waterfall itself taller (the panels below move down)
  and stays so during reception, instead of a second waterfall in the picture area that gave
  way whenever a picture started.
- **Lines already received no longer change**: the picture is decoded again twice a second
  with the newest slant fit, and the earlier lines' noise pattern changed with every pass.
  Lines a few behind the newest one now stay as first shown; only a clearly different clock
  estimate redraws them. The saved picture is what was shown (measured: same quality).
- **Fewer false pictures from QRN**: a picture that started without a clean VIS and stopped
  early is saved only if it had a sync pulse on at least every fourth line and a believable
  clock; otherwise the status says "Not saved: too few sync pulses". *Save now* still saves.
- **Radio dialog: clicking CM108 keyed the radio.** The *PTT on* field still held the serial
  port of the rig, and the new PTT kind was used at once: opening the serial port raised its
  control lines, and the CM108 command was written to it. CM108 now opens only a HID device
  (`/dev/hidrawN`) and refuses anything else with a message. Switching to CM108 or GPIO
  clears a *PTT on* value of the other kind and waits for a device and *Apply*.
- **RECEIVED keeps the newest 100 pictures** (was 24); scroll the thumbnails with the wheel.
  Deleting one no longer reloads the folder.
- **Test builds (GitHub Actions)**: the downloads are the .deb and the Windows zip
  themselves, named after the version and build number, not a zip around them.

## 1.1 (2026-12-16)

### New
- **Narrow SSTV modes, MMSSTV compatible**: MP73-N, MP110-N, MP140-N (YCrCb) and MC110-N,
  MC140-N, MC180-N (RGB), 320x256. Sync 1900 Hz, picture 2044-2300 Hz: the signal fits a
  500 Hz filter, for narrow bands such as 30 m (10.132 MHz USB is used for them). Timings,
  frequencies, colour conversion and the FSK header that replaces the VIS are taken from
  the MMSSTV source code. Transmission: the Mode button (after the 29 modes). Reception:
  automatic, from the header or from the 1900 Hz sync pulses, with a separate discriminator
  for the narrow band (about 5 dB better on weak signals than the normal one). The FSK ID
  after a narrow picture starts from 1900 Hz and the Tune button sends 2100 Hz in a narrow
  mode, so the signal stays inside the 500 Hz.
- **Radio setup as in FreeDV**: **PTT** (*VOX*, *CAT*, *RTS*, *DTR*) and **CAT** (*Off* /
  *On (Hamlib)*) are two separate choices. RTS/DTR key the radio with that line of the serial
  port: through rigctld on the CAT port when CAT is on, by the program itself when it is off
  (FreeDV's "Serial Port PTT"). **Baud: Default** (now the default) lets Hamlib use the radio
  model's own rate (FT-857: 38400) instead of a fixed 9600. **Keep on: DTR +V / RTS +V**
  holds a line high, e.g. for a CAT interface powered from DTR. **Test PTT** keys the radio for
  one second. rigctld start and the PTT test run in the background: the window no longer
  freezes while a silent radio times out.
- **Separate audio output**: the *Audio input* menu has an **Output (TX)** column next to
  the input devices. *Same as input* keeps the old behaviour (the same sound card); any
  other playback device can be chosen for transmission (saved as `audio_out`). On Linux
  the lists show every capture or playback device of every card (`plughw:N,D`) with the
  card's name, so HDMI outputs no longer appear as inputs.
- **TX level wizard** (as in FT-8 Next): right click on **Tune**, or **TX level wizard...** in
  the Radio dialog. **Automatic** sends a steady tone and raises its level 1 dB at a time while
  it reads the radio's ALC, power and SWR meters over CAT, and stops just below the point
  where the ALC starts to act (or where the power stops growing): a clean signal at nearly the
  set power. It stops at once on high SWR and after 50 s at most. **Manual** (also with VOX):
  the tone stays on and the level is set by hand while watching the radio. The level
  (`tx_db`, -40..+6 dB, 0 = the level of earlier versions) applies to every transmission.
- **Webcam pictures**: **Cam** (F3) in the transmit panel shows the camera's live picture
  in the preview with the template; **Snap** keeps one, **Send** while live sends the newest
  picture; right click: next camera. Linux V4L2 (MJPEG or YUYV), Windows Media Foundation
  (loaded at run time, so the program still starts without it). No new libraries.
- **DX spots**: a **DX SPOTS** tab next to the contest calendar lists the SSTV spots of the
  world's DX clusters (HamQTH and DX Summit web feeds, every minute, last 3 hours), filtered
  by the comment (SSTV, PD120, Scottie, EasyPal, ...) or the SSTV calling frequencies. A
  click tunes the radio (CAT) and fills the log. **spots: on/off** stops the download; see
  the README privacy section.
- **Sending spots** (off by default, **send: on** in the DX SPOTS tab): **Spot me** while
  sending (own call, at most once per 30 minutes, never during a contest) and **Spot** in the
  log bar (the received station). Only a click sends; telnet to a cluster node
  (`cluster_node`, default dxc.ve7cc.net:23).
- **FTPS** (FTP over TLS) for the picture upload, so the password and pictures are encrypted:
  **Security** *Plain FTP* / *FTPS* (explicit, `AUTH TLS`, port 21) / *Implicit FTPS* (port
  990) in the upload dialog. The data connections are encrypted too (`PROT P`) and continue
  the control connection's TLS session (vsftpd, ProFTPD and others insist on it). **Cert
  check** (on by default) verifies the server's certificate and name; it can be turned off
  for a host whose certificate carries another name. Linux: OpenSSL (new build dependency
  `libssl-dev`); Windows: SChannel, the TLS built into Windows, so no extra DLL. Plain FTP
  works as before; the error messages hint at the right choice (e.g. a server that demands
  TLS, or implicit FTPS on the port).
- **Decode WAV file...**: at the bottom of the *Audio input* menu. A recording (any sample
  rate, 8/16/24/32-bit or float, mono or stereo - the *Channel* setting picks the side) goes
  through the same receiver as the sound card: all analog modes, the narrow ones and HamDRM,
  saved to the gallery and combined as usual, as fast as the computer can do it (an hour of
  recording in a few minutes). The pictures are named after the time in the recording (file
  time minus its length), are not uploaded by FTP and do not teach the sound card clock.
  The button shows the progress; afterwards the sound card in use before is opened again and
  the log bar says how many pictures were found. File dialog: Windows' own; on Linux zenity
  or kdialog. A WAV file given as the only argument (or dropped on the program's icon) is
  decoded the same way at start.

### Changed
- **Clearer first start**: without an audio input the status, the empty picture area and the
  Idle line say so in yellow, and the *Choose audio input* button is outlined. Without a
  callsign a yellow **Set callsign** chip in the header opens the Radio dialog.
- Transmit panel: the full file name of the picture is shown under the preview (with the
  folder), the row above shows "Picture 1 of 3". The version is no longer repeated in the
  status bar.
- The receiver works through a backlog of sound in steps of at most 93 ms, as with live
  sound (before: all at once), so a stalled moment or a fast WAV input decodes the same.

### Fixed (feedback from David KI6ZHD)
- **Esc no longer closes the program** from the main window; it still stops a transmission
  and closes a picture view. Quitting is Ctrl+Q (before: a bare q) or the window's close
  button.
- **Scanner and spot clicks in plain USB/LSB**: a new **Mode: DATA / SSB** choice under the
  scanner's frequency list (right click on Scan). DATA (PKTUSB/PKTLSB, as before) suits a
  radio fed through its data socket; SSB is for radios such as the FT-950 that get the audio
  on the microphone input and must stay in USB/LSB.
- **The radio's frequency is read every 2 s** while CAT is on (not while transmitting): the
  title bar shows it and the log's MHz field follows it, not only when a picture comes in.
- **Linux: rigctld stopped right after Apply** (1.1 development builds): it was started from a
  short-lived background thread, and the "die with the parent" signal is tied to that thread.
  A single long-lived worker thread now starts it.
- **Radio dialog**: the model list's scroll bar can be dragged (and a click on it jumps);
  **List** next to the port shows the serial ports found, including the
  `/dev/serial/by-id/...` names (replaces **Next**, which stepped through them one by one);
  text can be pasted into the fields with **Ctrl+V**, on Linux also with the middle mouse
  button (port, callsign, model search, FTP settings, log fields, template texts).
- README: a link to the Releases page and how to install the `.deb` without the PPA.
- **RX and TX mode lists**: a click on the RX mode or the transmit Mode button opens a list
  of every mode to pick from (before: a click stepped to the next one); right click and the
  wheel still step.
- **Delete a received picture**: right click on a picture in the gallery: View / Delete
  picture.
- **The viewed picture's mode and time**: the line under a picture opened from the gallery
  starts with its mode and the UTC time it came in.
- **Contest calendar in local time**: the **UTC / Local time** switch in its header (also for
  the DX spot times); saved as `cal_local`.
- **A busy sound card no longer freezes the program** (e.g. `plughw:1,0` while PulseAudio or
  PipeWire holds it): the device is opened without waiting, and the status says it is busy
  and suggests the `pipewire` / `default` device. The choice is saved even when the device
  cannot be opened at that moment, so the next start tries it again.
- **PipeWire: the transmit stream keeps its output**: the playback stream stays open between
  transmissions, so a move to the radio's sound card in pavucontrol is kept (before: every
  transmission was a new stream that went back to the speakers). The device lists also offer
  `pipewire` (or `pulse`).
- **Using a rigctld that is already running**: **CAT: rigctld** with a *Server* field
  (default `localhost:4532`). When the Radio dialog finds a rigctld or flrig already running,
  it says so (the program's own rigctld fails on a radio port that another one holds).
- **flrig**: **CAT: flrig** talks to flrig over XML-RPC (default `localhost:12345`):
  frequency, mode and PTT.
- **PTT on its own port**: **PTT on** under CAT: RTS or DTR on another serial port than the
  CAT port (e.g. a separate PTT interface), **CM108** (USB sound card interfaces with a PTT
  GPIO pin: `/dev/hidrawN`, `:pin` for another pin than 3) and **GPIO** (Raspberry Pi and
  others: `17` or `gpiochip4:17`). CM108 and GPIO are Linux only.
- **RTS-only PTT**: with RTS PTT, DTR is held low (and RTS with DTR PTT) unless *Keep on*
  asks otherwise, also through Hamlib; for interfaces where DTR also keys or powers something.
- **One bar at the top**: the audio and radio state moved from the bottom status bar into the
  title bar; the panels got the space.
- **Right-click marks**: buttons with a right-click menu or action (RX mode, Scan, TX mode,
  Tune, 3D, Cam) have a small mark in their corner.
- **Waterfall controls** in the TUNING title row: speed (*Slow* / *Normal* / *Fast*), range
  (*24* / *36* / *48 dB*, the contrast) and **Big**: a large waterfall in the picture area
  while no picture is being received (the picture takes over while one comes in).
- **Light theme**: the round button left of *Support* switches between the dark and a light
  theme (saved as `light`).
- **Audio from standard input**: `sstv_next --stdin 48000` reads raw 16-bit mono audio from
  a pipe, e.g. an SDR program (`rtl_fm -M usb -f 14.230M -s 48k - | sstv_next --stdin 48000`).
  It appears as the input *stdin (SDR pipe)* for that run.
- **MP3 and AAC recordings**: **Decode recording (WAV, MP3)...** also takes MP3, AAC (M4A)
  and other compressed recordings: Windows decodes them itself (Media Foundation), Linux with
  the `ffmpeg` program (if installed).
- **Test builds on GitHub**: every change on `main` and every pull request builds the Ubuntu
  24.04 and 26.04 packages and the Windows zip (Actions tab, *Artifacts*).

## 1.0 (2026-12-10) - the first stable release

### New
- **Privacy**: the contest list download can be switched off with the **web list: on/off**
  switch in the calendar (no connection is made then); README section on what the program
  stores and sends (nothing beyond the contest list download and the uploads you set up).
- **3D pictures (red-cyan anaglyph)**: the **3D** button in the corner of the transmit
  preview turns the background photo into an anaglyph with three depth levels. The depth is
  estimated from the one photo (sharp subject cut out of the blurred background, guided-filter
  edges, rounded body, the bottom of the picture forward), the two views are rendered from it
  and combined as a half-colour anaglyph (less rivalry than full colour). Tested through
  Scottie, PD and Robot 36 with noise; digital pictures are sent without chroma subsampling
  while 3D is on.
- **SSTV contest calendar** at the bottom of the RECEIVED panel: running and coming SSTV
  contests and events in UTC, with "NOW - x h left" / "in x d"; a click opens the rules page.
  The list comes from https://hg0mv.hu/sstv/contests.txt (downloaded in the background every
  12 h, cached for offline use; setting `contests_url`), with a built-in list of the
  traditional contests (marked unverified) as fallback; your own events go into
  `~/.config/sstvnext/contests.txt`.
- **Tuning panel reworked**: spectrum and a scrolling waterfall (about 3.5 s), both drawn
  relative to the noise floor, so a VIS header or a picture stands out whatever the
  radio's AGC does. When the strongest tone sits on 1900 Hz the marker turns blue and the
  title shows its offset and strength (`1900 Hz -12 Hz  +24 dB`). A green mark on the
  waterfall's edge shows where a picture was being received.
- **Tune button**: a steady 1500 Hz tone for 10 s at picture level, for the antenna tuner
  and for setting the drive (ALC) and power. Tune again (Stop) or Esc ends it.
- **Fast black-and-white modes**: Robot 8 B/W (8 s) and Robot 12 B/W (12 s), 160x120,
  sending and receiving, with VIS (2 and 6) or recognised from the sync pulses; timings as
  in MMSSTV and QSSTV. Robot 12 B/W goes out with the VIS byte 0x86 as MMSSTV and QSSTV
  send it (odd parity), and that byte is received as Robot 12 B/W at once. The transmit preview turns grey in these modes.
- **Robot 24 B/W and Robot 36 B/W** (320x240, 600 and 400 lines per minute, VIS 10 and 14):
  the slower black-and-white modes of the Robot 1200C, used in contests when signals are weak.
- **Fades no longer split a picture**: when the signal is lost for 8 s and the same mode
  comes back in step, the picture continues instead of starting a new, half one.
- **FTP upload**: every complete received picture (not the partial ones) is uploaded in the background to your own web
  space (folder created when missing, optional `latest.png` for a web page, retries when
  the server is down). Settings from the *Upload* button in the RECEIVED header.
- **Reply** button (F2): the answer to a received picture is prepared in one step -
  callsign from its FSK ID / DRM label, RSV report from its SNR, the Report template, the
  same mode - and waits for the operator to check it and press Send.
- **Mistuning without VIS**: measured from the spectrum of the sync pulses instead of the
  mean frequency, which noise pulled towards the middle of the band (at 0 dB it was off by
  50-200 Hz and the picture came out too dark; now typically within 10 Hz).
- **Fix**: Scottie S1 / DX and other modes without VIS could be decoded with no sync at
  all when the first pulse found was right at the start of the recording.
- **Fix**: on a weak signal a correctly read VIS could be overruled by a wrong mode
  (Scottie S2 became Wraase SC2-180 or PD90). Now only a mode whose VIS is two bits away
  can replace a VIS that passed the parity check.
- **Faster screen updates**: a key press or click redraws only the dialog or panel that
  changed, not the whole window.
- **Linux packages**: `make install` / `make uninstall`, man pages for all six programs,
  menu entry with icon, AppStream metadata; Debian packaging in `packaging/debian`;
  Ubuntu 24.04 PPA `ppa:hg0mv74/sstv-next`.

## 0.13 (2026-11-25)

- Audio input channel: both / left / right.
- Text fields: the caret can be placed anywhere.
- Radio dialog: clear VOX / CAT choice; larger, brighter text.
- Own QSO log `~/sstvnext_log.adi` (SSTV QSOs copied once from DigiPan Next's log).
- Support (Ko-fi) button; version numbers without the "M".
- Fixes from a full review (DRM at large clock errors, Windows file replace, BSR bounds,
  WAV reader hardening and more).
