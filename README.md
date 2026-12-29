# SSTV Next

A standalone SSTV transceiver for Linux and Windows: all 29 common analog modes and the
6 MMSSTV narrow modes, plus
digital SSTV (HamDRM, compatible with EasyPal and QSSTV), with rig control through Hamlib,
a template editor and an ADIF log.

The radio control (rigctld), sound card handling and ADIF log come from
[DigiPan Next](https://github.com/hg0mv), the BPSK31 program by the same author.

**Status:** 1.1.1 (released 2026-12-21). Tested with recordings and
simulated channels; on-air reports are welcome.
This is the test version 1.2-test2 with the experimental NDS-500 mode: see
[docs/narrow/TESTING.md](docs/narrow/TESTING.md).

![Main window](sstv_next_main_window.png)

**How SSTV Next is made:** HG0MV designs the program and tests it on the air. Much of the
code is written by an AI coding assistant (Anthropic's Claude) under his direction; the
commits show it as co-author. Every change is checked with simulated and recorded signals
and by testers in real QSOs. The full source is here under the GPLv3, so anyone can review
it.

## Features

- **Analog SSTV, 29 modes**: Robot (colour, and B/W 8 s, 12 s, 24 s, 36 s), Scottie, Martin, PD, Wraase, Pasokon, FAX480.
- **Narrow SSTV (MMSSTV compatible)**: MP73-N, MP110-N, MP140-N, MC110-N, MC140-N, MC180-N.
  The whole signal stays between 1900 and 2300 Hz (sync 1900 Hz, picture 2044-2300 Hz), so
  it fits a 500 Hz filter - for narrow bands such as 30 m. They have their own (FSK) header
  instead of the VIS, which is sent and recognised, and are received with a separate,
  narrower discriminator.
  Automatic mode detection from the VIS header, or from the sync pulses when the VIS was
  missed. Robust against QRM on the header, slant correction, QRM speck filter.
- **Weak-signal pictures**: where the signal is weak the picture is demodulated through a
  narrower filter (less noise, slightly softer edges), line by line by the measured SNR.
- **Weak-signal reception**: the VIS header and the sync pulses are also detected with
  narrow-band (matched) filters, not only with the FM discriminator, so reception starts
  and holds down to about 0 dB SNR (2.5 kHz bandwidth), well below where the picture
  becomes readable - if you can hear it, it starts.
- **Digital SSTV (HamDRM)**: own implementation from the DRM standard, bit-identical
  signal to QSSTV. Robustness modes A/B/E, 4/16/64-QAM, Reed-Solomon protected files
  (`.rs1`-`.rs4`), repeat requests (BSR), JPEG and JPEG 2000 pictures.
- **Repeated pictures are combined**: when the same picture is received again (ISS events
  and nets send it many times, every copy damaged somewhere else by noise, QSB or QRM),
  the copies are recognised, aligned and merged row by row into one cleaner picture
  (`..._combined.png`), which improves with every reception. Different pictures in the
  same frame (an ISS series, a template with another callsign) are not mixed.
- **Signal report**: every received picture carries its SNR, mistuning and the other
  station's sound card clock error (stored in the PNG, shown in the gallery and when
  viewing), and the reply can quote it: `%S` `%O` `%K` `%Q` in the templates, e.g.
  *SNR 5dB QRG +39Hz CLK +117ppm*. A slanted picture usually means a sound card clock
  error at the sender - now they can be told how much.
- **SSTV scanner**: goes round the SSTV frequencies with the radio in DATA mode (D-L on
  80/40 m, D-U above), stays where it finds a picture, analog or digital, and when the
  frequency has gone quiet after it, offers to send (F1). It never transmits by itself.
- **Automatic reception**: analog and digital decoding run side by side, nothing to switch.
- **FSK ID**: the other station's callsign (sent after the picture, MMSSTV / QSSTV style,
  or the digital station label) is filled into the log; your own callsign is sent after
  your pictures.
- **Template editor** (similar to MMSSTV): text, shapes and pictures with macros
  (`%M` my call, `%C` his call, `%R` RST, `%T` time, `%D` date, `%F` frequency, `%Q` the
  signal report).
- **3D pictures**: one ordinary photo is turned into a red-cyan anaglyph for sending - the
  depth is estimated from the picture (sharp subject in front of the blurred background).
- **Webcam pictures**: a live camera picture in the transmit preview (with the template),
  **Snap** keeps one, **Send** sends it - Linux (V4L2) and Windows (Media Foundation).
- **Rig control** via Hamlib rigctld (CAT frequency, PTT), own ADIF log.
- **Wavelog upload** (off by default): every QSO you log also goes to your Wavelog server
  (*List* in the log bar, then *Wavelog...*: server address, a read and write API key and the
  number of your station location; *Test* checks them). Without a network the QSO waits and is
  sent later. QSOs logged before you switched it on are not uploaded, and deleting one here
  does not delete it in Wavelog.
- **New release notice**: the header shows *New version: x.y* when a newer stable release is
  out; a click opens the download page. Nothing is downloaded or installed.

## Installing on Ubuntu

Ubuntu 24.04 (noble): from the PPA, with automatic updates:

    sudo add-apt-repository ppa:hg0mv74/sstv-next
    sudo apt update
    sudo apt install sstv-next

This installs the program with its menu entry, the command line tools and the man pages,
together with Hamlib's `rigctld` for CAT control. SSTV Next then starts from the
application menu, or with `sstv_next` in a terminal. Remove it with
`sudo apt remove sstv-next`.

**Without the PPA**: every release, with its `.deb` for Ubuntu 24.04, the Windows zip and
the source, is on the [Releases page](https://github.com/hg0mv/SSTV-Next/releases).
Download the `.deb` and install it with apt, which also fetches what it needs
(ALSA, X11, fonts, and the recommended Hamlib `rigctld`, OpenJPEG and curl):

    sudo apt install ./sstv-next_1.1.1-1.ppa1.noble_amd64.deb

(`sudo dpkg -i` works too, but does not install the dependencies; `sudo apt -f install`
afterwards does.) A `.deb` installed this way is not updated automatically.

**Test builds**: every change on `main` and every pull request is built by GitHub Actions:
the Ubuntu 24.04 and 26.04 packages and the Windows zip. Open the
[Actions tab](https://github.com/hg0mv/SSTV-Next/actions/workflows/test-builds.yml), pick a
run and download from *Artifacts* at the bottom (a GitHub login is needed; kept 30 days).
They are untested development versions.

## Building on Linux

Needs `libx11-dev`, `libasound2-dev`, `libssl-dev` (Debian/Ubuntu package names), gcc and make.
The stb libraries for PNG/JPEG and TrueType fonts are in `third_party/` (public domain).
Fonts come from `/usr/share/fonts` (Ubuntu, DejaVu or Liberation); another UI font can be
set with `SSTV_UI_FONT=/path/to/font.ttf`.

    make

This builds eight programs:

| program     | purpose |
|-------------|---------|
| `sstv_next` | the X11 transceiver |
| `sstv_dec`  | command line decoder: pictures from a WAV recording |
| `sstv_combine` | merges several receptions of the same picture into one |
| `sstv_enc`  | command line encoder: picture to WAV (for tests, with simulated errors) |
| `drm_dec`   | digital (HamDRM) decoder: received files from a WAV recording |
| `drm_enc`   | digital (HamDRM) encoder: file to WAV |
| `nds_dec`   | NDS-500 (narrow digital, experimental) decoder: received files from a WAV recording |
| `nds_enc`   | NDS-500 encoder: file to WAV |

JPEG 2000 pictures (QSSTV sends these by default) are shown with the system `libopenjp2`
library, loaded at run time (Ubuntu package `libopenjp2-7`, normally installed). Without it
the received file is still saved, just not displayed.

Rig control needs Hamlib (`sudo apt install libhamlib-utils`).

To install the programs, the man pages and the menu entry with its icon:

    sudo make install                   # into /usr/local
    sudo make uninstall                 # removes them again

`PREFIX` and `DESTDIR` work as usual (`make install PREFIX=/usr DESTDIR=/tmp/pkg`).
Debian/Ubuntu packaging is in `packaging/debian`, see [docs/PACKAGING.md](docs/PACKAGING.md).

## Windows

Windows releases are a zip file: unpack and run `sstv_next.exe` (Windows 10/11, 64-bit).
Hamlib, OpenJPEG and fallback fonts are included. See `win/README-Windows.txt`.

The Windows version is cross-compiled on Linux with MinGW-w64 / llvm-mingw:

    make win WINCC=x86_64-w64-mingw32-gcc WINRES=x86_64-w64-mingw32-windres

The result goes to `win/dist/SSTVNext`. Windows-specific code is in `win/` (`winx.c`: the
small part of Xlib the program uses, on top of Win32; `glob.c`; replacement headers), the
sound (`audio.c`: WinMM) and rig control (`rig.c`: Winsock, starting the bundled
`rigctld.exe`) are in `#ifdef _WIN32` branches. The third-party files of the package (Hamlib
Windows release, OpenJPEG `openjp2.dll` with `vcruntime140.dll`) are copied from
`win/bundle`, which is not part of the repository: download them from the official
[Hamlib](https://github.com/Hamlib/Hamlib/releases) and
[OpenJPEG](https://github.com/uclouvain/openjpeg/releases) releases.

## Usage

    ./sstv_next

- **Audio input**: choose the sound card connected to the radio (`plughw:N,0` or `default`).
  Under the devices: **Channel** - *Both* (mixed to mono, the default), *Left* or *Right*,
  e.g. two receivers on the two channels of one sound card, or an SDR that puts two
  frequencies on its left and right output. A mono device simply gives its one channel.
  **Decode recording (WAV, MP3)...** at the bottom of the menu feeds a recording to the
  receiver instead of the sound card, as fast as the computer can: any sample rate, mono or
  stereo (the Channel setting applies), all modes and HamDRM. Besides WAV it takes MP3, AAC
  (M4A) and other compressed files: Windows decodes them itself, Linux needs `ffmpeg`. The pictures go to the gallery, named
  after the time in the recording; afterwards the sound card is opened again. The file
  dialog is zenity or kdialog on Linux, Windows' own on Windows. `sstv_next recording.wav`
  does the same at start.
  The program works at 11025 Hz; plughw converts on any card. A busy card (held by
  PulseAudio or PipeWire) does not freeze the program: the status says so; choose
  `pipewire` or `default` then. With PipeWire the transmit stream stays open, so a move to
  the radio's card in pavucontrol is kept.
- **Audio from an SDR**: `sstv_next --stdin 48000` reads raw 16-bit mono audio (here at
  48000 Hz) from standard input, e.g.
  `rtl_fm -M usb -f 14.230M -s 48k - | sstv_next --stdin 48000`. It appears as the input
  *stdin (SDR pipe)* for that run only.
- **Radio**: rig model, serial port and speed. On the first start the callsign and rig
  settings are taken from DigiPan Next. The program runs its own rigctld on port 14533,
  so it can run together with DigiPan Next. PTT: **VOX / manual** (no CAT - the radio's
  VOX keys it; takes effect at once and stops rigctld) or **CAT (rigctld)** (choose the
  model and port, then Apply). The toolbar button reads "Radio: VOX" when CAT is off.
  **List** next to the port shows the serial ports found (`/dev/ttyUSB*`, `/dev/ttyACM*` and
  the stable `/dev/serial/by-id/...` names; COM ports on Windows); a path can also be
  pasted into the field with **Ctrl+V** (or the middle mouse button on Linux). The model
  list scrolls with the wheel, the arrow keys or by dragging its scroll bar. With CAT on,
  the radio's frequency is read every 2 seconds: the title bar shows it and the log's
  MHz field follows it (unless a frequency was typed there).
  **CAT**: *Off*, *Hamlib* (the program's own rigctld), *rigctld* (one that is already
  running, e.g. shared with other programs: *Server* `localhost:4532`) or *flrig*
  (XML-RPC, `localhost:12345`). The dialog tells when it finds a rigctld or flrig running.
  **PTT**: *VOX*, *CAT*, *RTS*, *DTR*, *CM108* or *GPIO*. **PTT on** names a port for the
  PTT when it is not the CAT port: another serial port for RTS/DTR, `/dev/hidrawN` for a
  CM108 USB interface (`/dev/hidrawN:pin` for another GPIO pin than 3), a pin number
  (`17`) or `gpiochip4:17` for GPIO (CM108 and GPIO on Linux). With RTS PTT the DTR line
  stays low (and the other way round), unless **Keep on** holds it high.
- **Waterfall**: the TUNING title row sets its speed (*Slow* / *Normal* / *Fast*), range
  (*24* / *36* / *48 dB*) and **Big** (the waterfall grows taller; the panels below it move
  down). Buttons with a small corner mark do more on a right click. The round
  button left of *Support* switches to a light theme.
- **Keys**: **Esc** stops a transmission or closes a picture view, but never closes the
  program; **Ctrl+Q** and the window's close button ask before quitting. Ctrl+V pastes into the text
  field being edited.
- **Reception** is automatic. The mode comes from the VIS code; if the VIS was missed
  (weak signal, QSB, switched on in the middle of a picture), from the timing of the sync
  pulses after about 10 lines, with the mistuning measured from the sync pulses as well.
  The picture is drawn line by line, the slant is corrected on the fly, and the result is
  saved as PNG (`~/sstv/rx`). If the signal is lost for 8 seconds (a fade), the picture
  waits until its expected end: when the same mode comes back in step, it continues in the
  same picture (the faded lines stay as a band of noise). If it does not come back, or a new
  VIS arrives (another station starts), the partial picture is not saved: only whole
  pictures are saved by themselves (**Save now** saves a partial one).
  - **RX mode**: "Auto (all modes)" by default; a fixed mode can be chosen (click: a list of
    all modes; right click / wheel: step back / forward).
  - **Save now**: closes and saves the picture being received, even a partial one (marked
    `_part`), also one waiting for its signal after a fade.
  - **Reply** (or **F2**): gets the answer to the picture being viewed - or, when none is
    open, to the last one received - ready to send: the callsign from the picture (FSK ID
    or DRM label; if it has none, the Call field waits for it), an RSV report from its
    measured SNR, the *Report* template and the mode it came in. Nothing is sent: check
    the preview and press **Send**. The RSV: R 5 from 10 dB, S from 3 (below 0 dB) to 9
    (25 dB), V 5 from 20 dB.
  - **Upload (FTP)**: the small *Upload off / FTP on* button in the RECEIVED header opens
    the settings. With it on, every complete received picture (analog and digital, also
    combined ones; partial `_part` pictures saved with Save now stay on the computer only) is uploaded in the background to your own web space: server, port,
    user, password and folder (created when missing). With *latest.png* the newest picture
    is also stored as `latest.png` (through a temporary name, so a web page never shows a
    half-written file) - an `<img src="latest.png">` on your page always shows the last
    picture. **Test** logs in and shows the folder the pictures really go to on the
    server; if it had to create the folder, it says so in yellow. An FTP account made for
    one folder (e.g. `sstv@yourdomain`) usually starts right in it: then leave *Folder*
    empty, else a `public_html/...` is created inside it, out of the web's sight. When the server cannot be reached the
    pictures wait and are sent later (up to 64). **Security**: *Plain FTP*, **FTPS** (FTP
    over TLS, explicit: `AUTH TLS` on the normal port 21) or **Implicit FTPS** (TLS from the
    first byte, port 990). With FTPS the password and the pictures go encrypted (the data
    connections too, `PROT P`, continuing the control connection's TLS session as most
    servers require). **Cert check** (on by default) accepts only a certificate that is
    valid for the server name you gave; if your web host's certificate carries its own
    name (e.g. `*.hosting-company.com`) instead of yours, either enter that name as the
    server or turn the check off - the connection is still encrypted then, only the
    server's identity is not proven. Linux uses OpenSSL, Windows its own TLS (SChannel)
    and the certificates Windows trusts. The password is kept in the settings file, which
    is readable only by you.
  - **Contest calendar**: the bottom of the RECEIVED panel lists the running and coming
    SSTV contests and events (times in UTC, "NOW - 18 h left", "in 4 d"); the **UTC /
    Local time** switch in its header shows the times (also of the DX spots) in the
    computer's own time zone. A click on a name opens its rules page. The list is downloaded in the background from
    `contests_url` in the settings (default `https://hg0mv.hu/sstv/contests.txt`, every
    12 hours; Linux uses libcurl when installed) and kept for offline use. The
    **web list: on / off** switch in the calendar's header stops the download (no
    connection is made then; the last downloaded list stays). Without a web list the
    built-in list of the traditional contests is shown, marked *(unverified)*. Your own
    events go into `~/.config/sstvnext/contests.txt` (Windows: next to the settings), one
    per line, times in UTC:
    ```
    2027-01-10 10:00 | 2027-01-12 18:00 | ARISS SSTV event | https://www.ariss.org/ | 145.800 FM
    @ 3 WE 03 12:00 24h | DARC SSTV Contest | https://www.darc.de/ | 80-10 m
    ```
    `@ N DAY MM HH:MM DUR` repeats every year: the Nth (1-5, L = last) MON..SUN of month
    MM, `WE` = the weekend (its Saturday); `@ MM-DD HH:MM DUR` is a fixed date. DUR is
    hours (`24h`) or days (`31d`). A note starting with `?` marks the event unverified.
  - **QRM filter**: replaces the coloured specks caused by voice QRM (SSB) from the
    neighbouring lines; thin lines and text are left alone. On by default.
  - **QRM on the header**: if voice partly covers the VIS, the program still finds the start
    of the picture from the header frame and decides the mode from the sync pulses of the
    first ~6 seconds ("VIS damaged by QRM ..."). A correct-looking VIS is also checked
    against the sync pulses, and if two bits flipped, the right mode is used.
  - **Tuning**: spectrum (top) and waterfall (below) of 1000-2600 Hz, both relative to the
    noise floor, so a signal stands out whatever the radio's AGC does. Tune the 1900 Hz
    leader of the VIS header onto the yellow line: when it is there the line turns blue and
    the title shows its offset and strength (for example `1900 Hz -12 Hz  +24 dB`). A green
    mark on the left edge of the waterfall shows where a picture was being received.
  - **RX on / RX off** (next to the audio input): off, nothing is received, decoded or saved,
    for example while the radio is switched off. Sending still works. The program starts
    with the receiver on.
  - **Scan** (needs CAT): the radio goes round the selected frequencies (right click on
    the button: 3.730 3.735 7.165 7.171 10.132 14.230 14.233 18.160 21.340 24.975 27.700 28.680 MHz),
    in DATA mode (Hamlib PKTLSB below 10 MHz, PKTUSB above; on the FT-891 D-L / D-U),
    12 s on each. On 10.132 (30 m) use only MP73-N. Where an analog or digital picture is found
    it stays; 6 s after a whole picture (or a digital signal), if nothing else comes, it shows
    *quiet now - F1: send* for 45 s, then goes on. After a fragment or a false start it goes on
    after those 6 s.
    A false reception can be stopped with a right click on the picture, *Stop and
    discard*; the scanner then moves on at once. Sending pauses the scanner on that frequency (a QSO).
    While it runs the button reads *Stop*: a click ends the scan. Stopped while still
    searching, the radio gets back the mode it had before; on a station it stays in the
    scanner's mode, so that you can answer. The same for the receiver: if it was *RX off* before
    the scan, a stop while searching switches it off again. For a radio wired to the mic input choose *SSB*
    instead of *DATA* at the bottom of the list (right click on the button).
    The scanner never transmits by itself: is the frequency really free, is the antenna
    right for that band - that is the operator's decision.
  - **Other radios**: the scanner is not FT-891 specific; it works with any radio Hamlib
    (rigctld) can control, with CAT set up in the Radio dialog. It sends two commands:
    - *set frequency* - practically every CAT radio can do it;
    - *set mode* `PKTLSB` / `PKTUSB`, the radio's DATA mode, which every maker names
      differently (Yaesu D-L / D-U, Icom LSB-D / USB-D, Kenwood LSB-D / USB-D,
      Elecraft DATA); Hamlib knows them all by the same name.

    Where it can go wrong:
    - *Older radios without a DATA mode* (Hamlib does not know `PKTUSB` for them): the
      mode command fails and is ignored - the frequency changes, but the radio stays in
      its last mode, so the sideband (LSB / USB) is not switched either.
    - *Audio through the microphone socket in plain USB / LSB*: here the DATA mode can
      even be harmful, as the radio then takes the audio from the rear (data) socket and
      nothing goes out. For such a setup choose **Mode: SSB** at the bottom of the
      frequency list (right click on Scan): the scanner, and a click on a spot, then set
      plain `USB` / `LSB`.
    - *No CAT, VOX only*: no scanning; the program says that CAT is needed (Radio).
  - Click a picture in the gallery to view it large; **Live** goes back. Right click on a
    picture: **View** or **Delete picture** (deletes the file, e.g. a false start). Below
    the viewed picture: its mode, the time it came (UTC), the sender's callsign (FSK ID), SNR, mistuning, clock error, lines - stored in the PNG
    (text chunk `SSTVNext`), so they stay with the file. The gallery shows the SNR on every
    picture, and `Nx` on combined ones.
  - **Signal report** (SNR, offset, clock): measured on the sync pulses of every line. The
    SNR is in 2.5 kHz bandwidth (as in WSJT-X / fldigi), so it can be below 0 dB.
  - **Own sound card clock**: the slant of a picture is the sender's clock error *and*
    ours. The program learns its own from the good receptions (the median of the last 16;
    most stations are close to right, so what all of them seem to have is ours) and takes
    it off: after 5 pictures the status shows *clock* (the sender's) instead of *slant*.
    The **Clock** button next to FSK ID shows the value; switched on (**Clock fix**) the
    transmission is resampled by it, so the others receive straight pictures at the right
    speed (the same sound card is assumed for receiving and transmitting). Right click on
    it forgets the measurements (e.g. after changing the sound card).
  - **The same picture again**: the last 8 analog receptions (of the last 3 hours) are kept.
    When a new one shows the same picture (in the same mode), all copies are aligned
    (a copy started without VIS or a partial one sits some lines away) and merged: every
    row is weighted by its own noise in that copy, so a fade (QSB) in one copy is filled
    from the others, and FM clicks are rejected pixel by pixel. The result is shown
    ("COMBINED FROM 3 RECEPTIONS") and saved as `<first copy>_combined.png`; the single
    receptions are saved as before. Pictures of an ISS series (same frame, other photo) or
    a template with only another callsign are recognised as different.
- **Transmission**: choose a background from the pictures in `~/sstv/tx` (`<` `>` or the
  arrow keys), PNG/JPEG/BMP/PPM. The picture is cropped to the mode's size (from the centre).
  **Mode**: click for a list of all modes, right click / wheel steps back / forward. With
  *Auto: same as received* (at the bottom of the list, on by default) it follows the mode of
  the received picture, so that the reply goes out in it. **Templ**
  selects the template put on the picture. **Send / F1** starts, **Esc** stops. PTT handling
  and the safety cut-offs are the same as in DigiPan Next.
  **FM repeater**: in the *Radio* window, *Repeater* row, a **1750 Hz tone** of 0.5 or 1 s
  can be sent before each transmission to open the repeater (off by default).
  **Tune** sends a steady 1500 Hz tone for 10 s at the same level as a picture, for the
  antenna tuner and for setting the drive (ALC) and power; click it again (**Stop**) or
  press Esc to end it earlier.
- **Webcam** (the **Cam** button at the end of the picture row, or **F3**): the camera's
  live picture goes into the transmit preview, cropped to the mode's size and with the
  template on it (about 8 pictures a second). **Snap** (or F3 again) keeps the current
  picture; **Send / F1** while the camera is live sends the newest picture. **Cam** goes
  live again, `<` `>` go back to the files. With more than one camera, right click on the
  button for the next one (the choice is kept, setting `camera`). Linux: any V4L2 camera
  (`/dev/video*`) with MJPEG or YUYV pictures - the user has to be in the `video` group,
  as on Ubuntu by default. Windows: Media Foundation (Windows 7 and later; the "N" editions
  need the Media Feature Pack), and camera access has to be allowed for desktop apps in
  Settings > Privacy > Camera. The camera is opened only while the preview is live.
- **3D** (the button in the corner of the transmit preview): the background photo is turned
  into a red-cyan anaglyph - look at it with red-cyan glasses, red filter on the left eye.
  Click for the next depth (**3D 1** weak, **3D 2**, **3D 3** strong, off), right click /
  wheel for the previous one. The depth is estimated from the one photo: the sharp subject
  is cut out of the blurred background and put into the screen plane, the bottom of the
  picture comes forward, the background goes behind. Works best with a sharp subject in
  front of a blurred background (birds, flowers, portraits). Template texts stay flat in the
  screen plane. Best in the RGB modes (Scottie, Martin): the red and cyan pictures stay
  exactly aligned, the depth is still visible at about 10 dB SNR; PD and Robot 36 work too.
  Not in the B/W modes. In digital mode the JPEG keeps the full colour resolution (4:4:4)
  while 3D is on, so the red-cyan offset is not smeared.
- **Template editor** (Templ → **Edit**), similar to MMSSTV templates:
  - Objects: **text** (TrueType fonts, outline, shadow), **rectangle**, **ellipse**,
    **line**, **picture**. Clicking a received picture in the gallery inserts it (for a reply
    picture); the *Picture* button inserts the latest one.
  - Mouse: click = select, drag = move, drag the blue corner = resize (font size for text),
    the two end points for a line. Keys: Del delete, arrows move by 1 pixel, Esc leaves.
  - Text fields (here and everywhere in the program): click in the text or use the arrows,
    Home and End to put the caret anywhere; typing inserts there, BackSpace / Delete remove
    the character before / after it.
  - Toolbar: text, font (`<` `>`), outline/shadow/fill, fill and line colour (Fill/Line),
    size, line width, opacity, layer order (Up/Down), copy, delete.
  - Macros in the text, filled in at transmission: `%M` my callsign, `%C` the other station
    (from the Call field of the log bar), `%R` RST (S field), `%T` UTC time, `%D` date,
    `%F` frequency, and the report on the last received picture (or the one being viewed):
    `%S` SNR, `%O` mistuning, `%K` clock error, `%Q` all three in one line.
  - Templates: name + **Save** (saving under a new name makes a copy), **New**,
    **Delete tpl**, `<` `>` to switch. **Done** saves and returns. Four templates are
    created on the first start: *Call*, *CQ*, *QSO reply* and *Report* (QSO reply with
    the signal report). They are stored in
    `~/.config/sstvnext/templates/*.tpl` (text files).
  - Reception keeps running in the background while editing; its state is shown below the picture.
- **FSK ID** (callsign after the picture, MMSSTV / QSSTV standard):
  - On reception the program listens for the FSK ID after a picture (2100/1900 Hz,
    45.45 baud) and shows it ("FSK ID: HA5XYZ"). Digital stations send their callsign in
    the signal; it is recognised as well. If the **Call** field of the log is empty (and
    you are not typing in it), the callsign is filled in and the QSO time starts. A callsign
    already typed is never overwritten.
  - On transmission (analog modes) it is switched with the **FSK ID on/off** button below
    the Mode row (on by default): your callsign is sent in about 2 seconds after the picture.
  - Works down to about 8 dB SNR and ±100 Hz mistuning.
- **Log**: Call, RST (595 by default), MHz (read from the radio) → **Log QSO**. It writes its
  own `~/sstvnext_log.adi` (`-l` for another file), MODE=SSTV, with the exact mode in the
  COMMENT field. Up to 0.12 the QSOs went into DigiPan Next's `~/digipan_log.adi`; on the
  first start of 0.13 the SSTV QSOs found there are copied into the new log (DigiPan's
  file is left as it is).

## Digital SSTV (HamDRM)

The digital mode used by EasyPal, QSSTV and WinDRM, in an own implementation (from the DRM
standard, with a signal bit-identical to QSSTV's).

- **Reception** is automatic and runs in parallel with the analog decoder. When a digital
  signal is found, a `DIGITAL` badge, the mode (A/B/E, QAM, protection, bandwidth) and the
  sender's callsign are shown; below the picture the received segments, the SNR and the
  frequency offset. The picture builds up during reception (JPEG). Mistuning up to
  ±150 Hz, sound card clock errors up to about ±2000 ppm (the receiver tracks the
  clock, starting from the own clock error the program has learned) and HF fading
  (multipath) are handled. The received file is saved as it was sent in `~/sstv/rx/digital`, and the
  picture as PNG in the gallery. If the signal goes and some segments are missing, the part
  received is shown but not saved.
- **Transmission**: after the analog modes (the narrow ones last), the **Mode** button offers **Digital DRM**,
  with two extra rows:
  - `DRM`: robustness mode (**A** for good signals, **B** general, **E** weak / fading
    signals), modulation (**4/16/64-QAM**), protection (**High**/**Norm**), bandwidth
    (**2.3k**/**2.5k**). Click: next value, right click / wheel: previous.
  - `Pic`: picture size (320x240 ... 800x600) and the JPEG size limit (6 ... 64 kB); the
    best JPEG quality that fits is chosen. The label next to Mode shows the expected
    transmission time and the actual file size.
  - **RS** (end of the `Pic` row): Reed-Solomon protection (**no RS**, **RS1** ... **RS4**).
    The file gets longer (RS1 +14 %, RS2 +33 %, RS3 +60 %, RS4 +100 %), but the receiver
    can rebuild the whole picture even if some segments were lost (with RS4 up to half).
    `.rs1`-`.rs4` files from QSSTV and EasyPal are received as well.
  - Templates are put on the picture just as in analog mode. Esc stops the transmission.
  - Tip: the most common setting is **B / 16-QAM / Norm / 2.5k**; with poor propagation
    **E / 4-QAM / High**.
  - Keep the ALC low (OFDM signal): set the level so that the ALC just does not move.
- **Repeat requests (BSR)**, as in EasyPal / QSSTV:
  - If segments of a received digital picture are missing, an **Ask repeat** button appears
    below the picture. It sends the list of missing segments (`bsr.bin`) with the current
    DRM settings. When the sender answers, the missing parts are added to the picture.
  - When someone asks for missing parts of *your* picture, the message line shows it
    ("BSR from ...") and a **Fix N** button replaces **Rescan** (N = segments asked for).
    It resends only those segments, with the original settings. The last 6 pictures sent
    are remembered (until the program is restarted).

### Testing without a radio

    ./sstv_next recording.wav             # decode a recording (as Audio input > Decode recording...)
    rtl_fm -M usb -f 14.230M -s 48k - | ./sstv_next --stdin 48000   # audio from an SDR
    ./sstv_next -f recording.wav -s 10    # feed a WAV recording to the receiver, 10x speed
    ./sstv_next -x tx.wav                 # transmission goes to a WAV file instead of the sound card
    ./sstv_dec tx.wav                     # decode for checking (-r: without the QRM filter)
    ./sstv_dec -P -o pass2 iss.wav        # PNG with the reception data (SNR of every line)
    ./sstv_combine -o best.png pass1_1.png pass2_1.png pass3_1.png   # merge the copies
    ./drm_enc -m B -q 16 -c HG0MV pic.jpg drm.wav    # digital transmission to WAV
    ./drm_dec -v -o /tmp drm.wav                      # digital reception from WAV
    ./drm_enc -r 2 pic.jpg drm.wav                    # with Reed-Solomon protection (pic.rs2)
    ./drm_dec -b bsr.txt drm.wav                      # repeat request for the missing segments
    ./drm_enc -F bsr.txt pic.jpg fix.wav              # answer to a repeat request
    ./nds_enc -l R -c HG0MV -b 3000 pic.jpg nds.wav   # NDS-500, 500 Hz wide (docs/narrow)
    ./nds_dec -v -o /tmp nds.wav

## Privacy

SSTV Next collects nothing about you and has no telemetry. What it stores and sends:

- **On your computer only:** received and sent pictures (file names: time and mode), the
  QSO log (`~/sstvnext_log.adi`: callsign, time, band, mode, reports, comment) and the
  settings. The settings file is readable only by you, as it may hold the FTP password and the
  Wavelog key.
- **Wavelog** (off by default): each logged QSO (the record of your log, with your callsign)
  goes to the server you set up. QSOs not yet sent are kept in `wavelog.queue` beside the
  settings. An address without `http://` is used with HTTPS.
- **New release check** (on by default, switch: *Update check* in the *Radio* window): at
  most once a day a request to GitHub for the latest release. It carries no callsign,
  setting or identifier; GitHub sees your IP address.
- **Contest list** (on by default, **web list: off** in the calendar stops it): every 12
  hours a plain download of `https://hg0mv.hu/sstv/contests.txt`. The request carries no
  callsign, setting or identifier, only the program name ("SSTV-Next"); like any web
  request, the server sees your IP address.
- **Picture upload** (off by default): when you switch it on, complete received pictures
  go to the FTP server you set up, and from there to your web page. A received picture
  may show other people's callsigns, names or photos: if you publish them on the web,
  you are responsible for that page (in the EU, the GDPR applies to it), so add a privacy
  notice and remove a picture when its sender asks. Plain FTP is not encrypted; choose
  FTPS if your host offers it.
- **Webcam**: opened only after you press **Cam**, and closed on **Snap**; its pictures
  stay in the program until you send one.
- **Rig control** talks only to rigctld or flrig, by default on this computer (a different
  *Server* can be set). The Support button
  and the contest links only open your web browser.

## Supported analog modes

| family | modes |
|--------|-------|
| Robot | Robot 36, Robot 72; black and white: Robot 8 B/W (8 s), Robot 12 B/W (12 s), 160x120; Robot 24 B/W (24 s), Robot 36 B/W (36 s), 320x240 |
| Scottie | S1, S2, S3, S4, DX |
| Martin | M1, M2, M3, M4 |
| PD | PD50, PD90, PD120, PD160, PD180, PD240, PD290 |
| Wraase | SC2-60, SC2-120, SC2-180 |
| Pasokon | P3, P5, P7 |
| other | FAX480 (black and white) |
| MMSSTV narrow | MP73-N, MP110-N, MP140-N (YCrCb, 320x256), MC110-N, MC140-N, MC180-N (RGB, 320x256) |

Without a VIS, S3/S4 and M3/M4 cannot be told apart from S1/S2 and M1/M2 (same timing);
the full-height variant is shown then. The other MMSSTV-specific modes (MP, MR, ML, extended
16-bit VIS) are not supported yet.

The narrow modes follow the MMSSTV source code (sstv.cpp, Main.cpp): sync 1900 Hz, black
2044 Hz, white 2300 Hz; MP-N lines are sync 9 ms, porch 1 ms, Y, R-Y, B-Y, Y (two picture
rows, BT.601 studio-range YCrCb), MC-N lines sync 8 ms, porch 0.5 ms, R, G, B. Instead of the
VIS: 1900 Hz 300 ms, 2100 Hz 100 ms, then the FSK characters 0x2D 0x15, the mode (MP73-N 02,
MP110-N 04, MP140-N 05, MC110-N 14, MC140-N 15, MC180-N 16, hex) and its checksum, 22 ms a
bit (1900 Hz = 1, 2100 Hz = 0). The FSK ID after a narrow picture starts from 1900 Hz, and the
Tune button sends 2100 Hz in a narrow mode, so nothing leaves the 500 Hz.

## Source files

| file | contents |
|------|----------|
| `modes.c` | mode table (a new mode is one line) |
| `demod.c` | FM discriminator (instantaneous frequency) |
| `tones.c` | sliding DFT tone powers (weak-signal VIS detection) |
| `combine.c` | recognising, aligning and merging repeated receptions of a picture |
| `rx.c` | VIS search, sync tracking, robust slant fit, picture building |
| `tx.c` | encoder (phase-continuous FM, VIS header) |
| `tpl.c` | templates: objects, TrueType text (stb_truetype), drawing, saving |
| `live.c` | live receiver engine (own thread), analog + digital |
| `drm_common.c` | HamDRM tables, cell map, convolutional code, Viterbi, CRC |
| `drm_tx.c` / `drm_rx.c` | digital transmitter (OFDM) / receiver (sync, channel estimation, decoding) |
| `mot.c` | picture transfer in packets (MOT objects, segments, BSR) |
| `rsfile.c` | Reed-Solomon protected files (.rs1-.rs4): encoder, error-correcting decoder |
| `nds_common.c`, `nds_tx.c` / `nds_rx.c` | NDS-500 narrow digital mode: coding and file layer, transmitter / receiver |
| `nds_pic.c` | pictures of a chosen file size for NDS-500 |
| `fskid.c` | FSK ID (callsign after the picture): decoder and encoder |
| `jp2.c` | JPEG 2000 loading and saving with the system OpenJPEG library |
| `audio.c`, `rig.c`, `adif.c` | sound card, rigctld, ADIF log (from DigiPan Next) |
| `config.c` | settings (`~/.config/sstvnext/config`) |
| `ftp.c` | background FTP / FTPS upload of received pictures |
| `tls.c` | TLS client for FTPS: OpenSSL (Linux), SChannel (Windows) |
| `contests.c` | SSTV contest calendar: list format, web download, built-in list |
| `anaglyph.c` | 3D: depth estimated from one photo, stereo views, red-cyan anaglyph |
| `camera.c` | webcam: V4L2 (Linux), Media Foundation (Windows), own thread |
| `ui.c` | drawing layer: framebuffer, anti-aliased shapes, TrueType text |
| `sstv_next.c` | the user interface |
| `version.h` | the version number |
| `win/` | Windows port |

## Support

SSTV Next is free and always will be. It is written by one radio amateur in his spare
time; if you enjoy it, you can support its development on Ko-fi:
[ko-fi.com/hg0mv](https://ko-fi.com/hg0mv). The **Support** button in the top right
corner of the program opens the same page.

## License

Copyright (C) 2026 HG0MV

This program is free software: you can redistribute it and/or modify it under the terms of
the GNU General Public License as published by the Free Software Foundation, either version 3
of the License, or (at your option) any later version. See [LICENSE](LICENSE).

Third-party code: the stb libraries in `third_party/` (public domain / MIT). The Windows
package also contains Hamlib (LGPL/GPL), OpenJPEG (BSD 2-clause) and the DejaVu fonts, each
with its own license file.

73 de HG0MV
