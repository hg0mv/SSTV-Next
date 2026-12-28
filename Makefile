CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra
LDLIBS  = -lm
# always needed, also when a packager sets its own CFLAGS
BASEFLAGS = -std=c11 -D_DEFAULT_SOURCE
# the stb headers: the copies in third_party/, or a system copy (Debian: STB_INC=-I/usr/include/stb)
STB_INC ?= -Ithird_party

# installation (make install PREFIX=/usr DESTDIR=...)
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
MANDIR  ?= $(DATADIR)/man
DOCDIR  ?= $(DATADIR)/doc/sstv-next
INSTALL ?= install
BINS    = sstv_next sstv_enc sstv_dec sstv_combine drm_enc drm_dec nds_enc nds_dec

CORE = modes.o wav.o image.o demod.o tones.o rx.o tx.o
DRM  = drm_common.o drm_tx.o drm_rx.o mot.o rsfile.o
NDS  = nds_common.o nds_tx.o nds_rx.o
APP  = $(CORE) $(DRM) $(NDS) nds_pic.o fskid.o jp2.o imgio.o combine.o live.o audio.o rig.o adif.o config.o tpl.o ui.o ftp.o tls.o netget.o wavelog.o relwatch.o contests.o spots.o spotpost.o anaglyph.o camera.o txlevel.o

all: $(BINS)

# the X11 transceiver
sstv_next: sstv_next.o $(APP)
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lX11 -lasound -lssl -lcrypto -lpthread -ldl $(LDLIBS)

# command line tools (no X11/ALSA needed)
sstv_enc: sstv_enc.o $(CORE)
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

sstv_dec: sstv_dec.o $(CORE) imgio.o combine.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

sstv_combine: sstv_combine.o image.o imgio.o combine.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

drm_enc: drm_enc.o $(DRM) wav.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

drm_dec: drm_dec.o $(DRM) wav.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

nds_enc: nds_enc.o nds_pic.o $(NDS) wav.o image.o imgio.o jp2.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -ldl $(LDLIBS)

nds_dec: nds_dec.o $(NDS) wav.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c *.h
	$(CC) $(BASEFLAGS) $(STB_INC) $(CPPFLAGS) $(CFLAGS) -c $<

clean:
	rm -f *.o $(BINS) txlevel_test nds_test netget_test wavelog_test relwatch_test

install: all
	$(INSTALL) -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(MANDIR)/man1 $(DESTDIR)$(DATADIR)/applications \
		$(DESTDIR)$(DATADIR)/metainfo $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps
	$(INSTALL) -m 755 $(BINS) $(DESTDIR)$(BINDIR)/
	$(INSTALL) -m 644 data/man/*.1 $(DESTDIR)$(MANDIR)/man1/
	$(INSTALL) -m 644 data/io.github.hg0mv.SSTVNext.desktop $(DESTDIR)$(DATADIR)/applications/
	$(INSTALL) -m 644 data/io.github.hg0mv.SSTVNext.metainfo.xml $(DESTDIR)$(DATADIR)/metainfo/
	$(INSTALL) -m 644 data/icons/sstv-next.svg $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/
	for s in 48 128 256; do \
		$(INSTALL) -d $(DESTDIR)$(DATADIR)/icons/hicolor/$${s}x$${s}/apps; \
		$(INSTALL) -m 644 data/icons/sstv-next-$$s.png $(DESTDIR)$(DATADIR)/icons/hicolor/$${s}x$${s}/apps/sstv-next.png; \
	done

uninstall:
	cd $(DESTDIR)$(BINDIR) && rm -f $(BINS)
	cd $(DESTDIR)$(MANDIR)/man1 && rm -f $(BINS:=.1)
	rm -f $(DESTDIR)$(DATADIR)/applications/io.github.hg0mv.SSTVNext.desktop \
		$(DESTDIR)$(DATADIR)/metainfo/io.github.hg0mv.SSTVNext.metainfo.xml \
		$(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/sstv-next.svg \
		$(DESTDIR)$(DATADIR)/icons/hicolor/*/apps/sstv-next.png

# unit tests of the TX level search and of NDS-500 (no X11/ALSA needed)
check: txlevel_test nds_test netget_test wavelog_test relwatch_test
	./txlevel_test
	./nds_test
	./netget_test
	./wavelog_test
	./relwatch_test

netget_test: netget_test.o netget.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lpthread -ldl $(LDLIBS)

wavelog_test: wavelog_test.o wavelog.o netget.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lpthread -ldl $(LDLIBS)

relwatch_test: relwatch_test.o relwatch.o netget.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ -lpthread -ldl $(LDLIBS)

txlevel_test: txlevel_test.o txlevel.o
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

nds_test: nds_test.o $(NDS)
	$(CC) $(BASEFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

.PHONY: all clean install uninstall check

# ---- Windows build (cross compile with MinGW-w64 / llvm-mingw) ----------------
#   make win                 -> win/dist/SSTVNext/sstv_next.exe (+ command line tools)
WINCC   ?= x86_64-w64-mingw32-gcc
WINRES  ?= x86_64-w64-mingw32-windres
WINFLAGS = -O2 -std=c11 -D_DEFAULT_SOURCE -include win/compat.h -Iwin/include -Iwin -I. -Ithird_party
WINOBJ   = win/obj
WINAPP   = $(addprefix $(WINOBJ)/,$(APP:.o=.w.o)) $(WINOBJ)/winx.w.o $(WINOBJ)/glob.w.o
WINCORE  = $(addprefix $(WINOBJ)/,$(CORE:.o=.w.o))
WINDRM   = $(addprefix $(WINOBJ)/,$(DRM:.o=.w.o)) $(WINOBJ)/wav.w.o
WINNDS   = $(addprefix $(WINOBJ)/,$(NDS:.o=.w.o)) $(WINOBJ)/wav.w.o
WINDIST  = win/dist/SSTVNext
WINLIBS  = -static -lwinmm -lmfplat -lmfreadwrite -lmfuuid -lgdi32 -luser32 -lws2_32 -lwinhttp -lsecur32 -lcrypt32 -ladvapi32 -lshell32 -lole32 -lcomdlg32 -lpthread -lm

win: $(WINDIST)/sstv_next.exe $(WINDIST)/sstv_dec.exe $(WINDIST)/sstv_enc.exe $(WINDIST)/sstv_combine.exe $(WINDIST)/drm_dec.exe $(WINDIST)/drm_enc.exe $(WINDIST)/nds_dec.exe $(WINDIST)/nds_enc.exe
	@mkdir -p $(WINDIST)/fonts
	cp win/fonts/*.ttf win/fonts/LICENSE-DejaVu.txt $(WINDIST)/fonts/
	if [ -d win/bundle ]; then cp -r win/bundle/* $(WINDIST)/; fi
	cp README.md LICENSE win/README-Windows.txt $(WINDIST)/
	cp docs/narrow/TESTING.md $(WINDIST)/NDS-500-TESTING.txt

$(WINOBJ)/%.w.o: %.c *.h win/*.h
	@mkdir -p $(WINOBJ)
	$(WINCC) $(WINFLAGS) -c $< -o $@

$(WINOBJ)/%.w.o: win/%.c win/*.h
	@mkdir -p $(WINOBJ)
	$(WINCC) $(WINFLAGS) -c $< -o $@

$(WINOBJ)/sstvnext.res.o: win/sstvnext.rc win/sstvnext.ico win/sstvnext.manifest
	@mkdir -p $(WINOBJ)
	cd win && $(WINRES) sstvnext.rc -O coff -o obj/sstvnext.res.o

$(WINDIST)/sstv_next.exe: $(WINOBJ)/sstv_next.w.o $(WINAPP) $(WINOBJ)/sstvnext.res.o
	@mkdir -p $(WINDIST)
	$(WINCC) -mwindows -o $@ $^ $(WINLIBS)

$(WINDIST)/sstv_dec.exe: $(WINOBJ)/sstv_dec.w.o $(WINCORE) $(WINOBJ)/imgio.w.o $(WINOBJ)/combine.w.o
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/sstv_enc.exe: $(WINOBJ)/sstv_enc.w.o $(WINCORE)
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/sstv_combine.exe: $(WINOBJ)/sstv_combine.w.o $(WINOBJ)/image.w.o $(WINOBJ)/imgio.w.o $(WINOBJ)/combine.w.o
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/drm_dec.exe: $(WINOBJ)/drm_dec.w.o $(WINDRM)
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/drm_enc.exe: $(WINOBJ)/drm_enc.w.o $(WINDRM)
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/nds_enc.exe: $(WINOBJ)/nds_enc.w.o $(WINNDS) $(addprefix $(WINOBJ)/,nds_pic.w.o image.w.o imgio.w.o jp2.w.o)
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

$(WINDIST)/nds_dec.exe: $(WINOBJ)/nds_dec.w.o $(WINNDS)
	@mkdir -p $(WINDIST)
	$(WINCC) -o $@ $^ $(WINLIBS)

winclean:
	rm -rf win/obj win/dist

.PHONY: win winclean
