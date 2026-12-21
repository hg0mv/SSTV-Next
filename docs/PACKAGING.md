# Packaging SSTV Next for Ubuntu and Debian

The Debian packaging lives in `packaging/debian`. It is kept outside `debian/` on purpose:
the upstream tarball should not contain a `debian/` directory, and Debian keeps its own
copy of the packaging. For a build it is copied into the unpacked source as `debian/`.

What the package installs (`make install PREFIX=/usr`):

| path | content |
|------|---------|
| `/usr/bin` | `sstv_next`, `sstv_dec`, `sstv_enc`, `sstv_combine`, `drm_dec`, `drm_enc`, `nds_dec`, `nds_enc` |
| `/usr/share/man/man1` | a man page for each program (`data/man`) |
| `/usr/share/applications` | `io.github.hg0mv.SSTVNext.desktop` (menu entry) |
| `/usr/share/metainfo` | `io.github.hg0mv.SSTVNext.metainfo.xml` (software centre entry) |
| `/usr/share/icons/hicolor` | `sstv-next` icon, SVG and 48/128/256 px PNG (`data/icons`) |

The Debian build uses the stb headers of `libstb-dev` (`STB_INC=-I/usr/include/stb`)
instead of the copies in `third_party/`. Fonts come from the font packages (Depends),
rigctld from `libhamlib-utils` and JPEG 2000 support from `libopenjp2-7` and the contest-list download
from `libcurl4` (Recommends; both libraries are loaded at run time).

`packaging/debian/tests` is an autopkgtest: a picture is encoded in Scottie S2 with noise
and mistuning and decoded again, and a file goes through HamDRM and back.

## Before the first upload

1. **A release tag that contains the packaging.** The package is built from a GitHub
   release tarball (`v0.14.tar.gz` and so on), so the release must contain `data/` and
   `packaging/`.
2. **Your name and e-mail** in `packaging/debian/control` (`Maintainer:`) and
   `packaging/debian/changelog` (the `--` line): they must match your GPG key. Replace
   `CHANGE-ME@example.org`.
3. Tools (Ubuntu):

        sudo apt install devscripts debhelper dput lintian \
            libx11-dev libasound2-dev libssl-dev libstb-dev

        export DEBFULLNAME="Your Name"
        export DEBEMAIL="you@example.org"      # also in ~/.bashrc

4. **A GPG key** (`gpg --full-generate-key`, RSA 4096), sent to the Ubuntu key server:

        gpg --keyserver keyserver.ubuntu.com --send-keys <KEY-ID>

## Route 1: own PPA on Launchpad (fast, under your control)

1. Create a Launchpad account (launchpad.net), add the GPG key under
   *OpenPGP keys* and confirm it with the encrypted e-mail Launchpad sends.
   If Launchpad asks for it, sign the Ubuntu Code of Conduct.
2. On your Launchpad page: *Create a new PPA*, name `sstv-next`.
3. Build the source package (example for 0.14 and Ubuntu 24.04 "noble"):

        VER=0.14
        wget -O sstv-next_$VER.orig.tar.gz \
            https://github.com/hg0mv/SSTV-Next/archive/refs/tags/v$VER.tar.gz
        tar xzf sstv-next_$VER.orig.tar.gz
        cd SSTV-Next-$VER
        cp -r packaging/debian debian
        dch -v $VER-1~ppa1~noble -D noble "New upstream release."
        debuild -us -uc -b         # test build of the binary package
        lintian ../sstv-next_*.deb  # check
        debuild -S -sa             # signed source package for Launchpad
        cd ..
        dput ppa:<your-launchpad-name>/sstv-next sstv-next_$VER-1~ppa1~noble_source.changes

   Launchpad builds it in a few minutes to an hour and e-mails the result.
   For another Ubuntu release (for example 26.04) repeat the `dch`, `debuild -S`
   and `dput` steps with its code name in the version and in `-D`.
4. Users install it with:

        sudo add-apt-repository ppa:<your-launchpad-name>/sstv-next
        sudo apt install sstv-next

For every new release: new tarball, new `dch` entry, `debuild -S`, `dput`.

## Route 2: Debian, from there into Ubuntu automatically

Ubuntu takes the Debian packages over into its `universe` archive by itself, so a package
accepted into Debian unstable appears in the next Ubuntu release (if it arrives before
Ubuntu's Debian import freeze).

1. **Intent To Package (ITP).** Check that nobody packages it already
   (https://wnpp.debian.net), then file the bug with `reportbug wnpp`
   (choose "ITP"). Text for it:

        Package: wnpp
        Severity: wishlist
        Owner: Your Name <you@example.org>

        * Package name    : sstv-next
          Version         : 0.14
          Upstream Author : HG0MV
        * URL             : https://github.com/hg0mv/SSTV-Next
        * License         : GPL-3+
          Programming Lang: C
          Description     : SSTV transceiver for analog and digital (HamDRM) slow-scan television

        SSTV Next receives and transmits slow-scan television pictures through the
        sound card: all 29 common analog modes with automatic detection and digital
        SSTV (HamDRM, compatible with EasyPal and QSSTV). Weak-signal reception,
        combining of repeated pictures, signal reports, template editor, ADIF log,
        rig control through Hamlib's rigctld.

        Compared to qsstv it is a small native X11 program without Qt, with a
        weak-signal decoder, picture combining and command line tools.
        I am the upstream author and would like to maintain it within the Debian
        Hamradio Maintainers team.

   The bug number it gets goes into `debian/changelog`: `(Closes: #NNNNNN)`, and the
   distribution there becomes `unstable`, the version `0.14-1`.

2. **The Debian Hamradio Maintainers team** (debian-hams@lists.debian.org,
   https://wiki.debian.org/DebianHams) packages amateur radio software (qsstv, fldigi,
   hamlib ...). Write to the list, introduce the package and ask for a sponsor. With the
   team the packaging goes to salsa.debian.org/debian-hamradio-team/sstv-next, and the
   `Maintainer:` field becomes `Debian Hamradio Maintainers <debian-hams@lists.debian.org>`
   with you under `Uploaders:`.
3. **Upload for review** to https://mentors.debian.net (`dput mentors ...`), and if the
   team does not pick it up, file a "request for sponsorship" (RFS) bug against
   `sponsorship-requests`.
4. A sponsor checks and uploads it. It goes through the NEW queue (licence check by the
   ftp-masters, can take weeks), then into unstable, testing and the next Ubuntu release.

The Debian upload uses a repacked tarball, version `1.0+ds`: `uscan` (from the
`debian/watch` file) downloads the GitHub tag tarball and removes the files listed under
`Files-Excluded` in `debian/copyright` (`third_party/`, `win/fonts/`, the NDS-500 PDF).
The PPA can keep using the plain GitHub tarball.

Things a sponsor will look at: `lintian -EviIL +pedantic` clean, the copyright file
complete, no embedded library copies used (stb comes from `libstb-dev`), the autopkgtest.
