SSTV Next - Windows version
===========================

Analog (29 modes + 6 MMSSTV narrow modes) and digital (HamDRM, EasyPal / QSSTV compatible) SSTV transceiver.

Installation
------------
No installation needed. Unpack the zip into any folder (e.g. C:\SSTVNext) and start
sstv_next.exe. Windows 10 or 11, 64-bit.

On the first start Windows SmartScreen may warn ("unknown publisher") because the program
is not digitally signed: "More info" -> "Run anyway".

Setup
-----
1. Audio input: the menu has two columns. Input (RX): choose the sound card of the radio
   (for the FT-891 usually the input called "USB Audio CODEC"). Output (TX): with
   "Same as input" (the default) the program uses the output of the same sound card (matched
   by the part of the name in brackets); if that is not the right one, or the radio is on
   another sound card, pick the output device here.
2. Radio button, as in FreeDV two choices:
   PTT: VOX, CAT (command), RTS or DTR (that line of the COM port in "Port").
   CAT: On (Hamlib) = rig model (e.g. Yaesu FT-891), COM port, Baud, then Apply; the
   program starts the included Hamlib rigctld.exe in the background (hamlib folder).
   Off = no CAT (with RTS/DTR the program opens the COM port itself, like "Use Serial
   Port PTT" in FreeDV). The COM port number is in Device Manager -> Ports (COM & LPT).
   Baud "Default" = the radio model's own rate in Hamlib (FreeDV's "Serial Rate:
   default"); otherwise it must match the CAT rate set in the radio's menu.
   Keep on "DTR +V" / "RTS +V": that line stays high all the time, e.g. when the CAT
   interface is powered from DTR (FreeDV: Force DTR). Without it such an interface
   does not answer.
   Test PTT keys the radio for 1 second. Close FreeDV first: one program per COM port.
3. In the Windows sound settings set the input level of the sound card so that the "level"
   in the TUNING panel shows about 20-50 %.
4. TX level: right click on Tune (or Radio -> TX level wizard...), then Automatic. With CAT
   the program finds the level itself, just below the point where the radio's ALC starts to
   act. Without CAT use Manual and watch the ALC meter on the radio. If even +6 dB is not
   enough, raise the output volume of the "USB Audio CODEC" in the Windows sound settings.

Where the files are
-------------------
  received pictures:     C:\Users\<name>\sstv\rx      (digital files: ...\rx\digital)
  pictures to send:      C:\Users\<name>\sstv\tx
  settings:              C:\Users\<name>\.config\sstvnext   (templates: ...\templates)
  log:                   C:\Users\<name>\sstvnext_log.adi   (SSTV QSOs copied once from
                         DigiPan Next's digipan_log.adi on the first start)

Using the program is the same as on Linux (see README.md).

Wavelog and new releases
------------------------
  List (log bar) > Wavelog... sends every logged QSO to your Wavelog server (off by
  default). The program asks GitHub at most once a day whether a newer release is out and
  only shows its number; switch it off with "Update check" in the Radio window.

Decoding a recording
--------------------
  Audio input > Decode WAV file... (at the bottom of the menu) opens a WAV recording and
  decodes it fast, as if it came from the radio: any sample rate, mono or stereo (Channel:
  Both / Left / Right), all modes and digital SSTV. The pictures appear in the gallery.
  You can also drop a WAV file on sstv_next.exe (or its shortcut) to decode it at start.

Contents
--------
  sstv_next.exe            the program
  sstv_dec.exe, sstv_enc.exe, sstv_combine.exe,
  drm_dec.exe, drm_enc.exe, nds_dec.exe, nds_enc.exe    command line tools
  NDS-500-TESTING.txt      how to test the experimental NDS-500 mode
  fonts\                   DejaVu fonts (fallback if Segoe UI is missing) - free license
  hamlib\                  Hamlib 4.6.5 (rigctld, rigctl) - LGPL/GPL,
                           source: https://github.com/Hamlib/Hamlib
  openjp2.dll, vcruntime140.dll   OpenJPEG 2.5.3 (BSD license) for JPEG 2000 pictures

Tested under Wine (reception from WAV, transmission to WAV, rig control with the Hamlib
dummy rig, digital and analog decoding) and by users on Windows 10/11 with real radios.
Problem reports are welcome: qsl@hg0mv.hu or https://github.com/hg0mv/SSTV-Next/issues

SSTV Next is free software under the GNU General Public License v3 (see LICENSE).

73 de HG0MV
