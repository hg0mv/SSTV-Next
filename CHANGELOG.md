# Changelog

## 0.14 (in development)

### New
- **Tuning panel reworked**: spectrum and a scrolling waterfall (about 3.5 s), both drawn
  relative to the noise floor, so a VIS header or a picture stands out whatever the
  radio's AGC does. When the strongest tone sits on 1900 Hz the marker turns blue and the
  title shows its offset and strength (`1900 Hz -12 Hz  +24 dB`). A green mark on the
  waterfall's edge shows where a picture was being received.
- **Tune button**: a steady 1500 Hz tone for 10 s at picture level, for the antenna tuner
  and for setting the drive (ALC) and power. Tune again (Stop) or Esc ends it.
- **Linux packages**: `make install` / `make uninstall`, man pages for all six programs,
  menu entry with icon, AppStream metadata; Debian packaging in `packaging/debian`;
  Ubuntu 24.04 PPA `ppa:hg0mv74/sstv-next`.

### Planned
- Fast black-and-white modes (Robot 8 B/W first, then 12, 24, 36 B/W).
- Automatic FTP upload of every received picture to your own website.

## 0.13 (2026-11-25)

- Audio input channel: both / left / right.
- Text fields: the caret can be placed anywhere.
- Radio dialog: clear VOX / CAT choice; larger, brighter text.
- Own QSO log `~/sstvnext_log.adi` (SSTV QSOs copied once from DigiPan Next's log).
- Support (Ko-fi) button; version numbers without the "M".
- Fixes from a full review (DRM at large clock errors, Windows file replace, BSR bounds,
  WAV reader hardening and more).
