# Makefile - build UI C64 (cc65)
#
# make          -> chessui.prg
# make cart     -> immagine EEPROM 8K (stub loader) + header ESP32 + .crt VICE
# make test-timeout -> regressione del timeout di comm_rx_byte in VICE
# make clean

CC65 = cl65
CA65 = ca65
LD65 = ld65
# __HIMEM__=0xB000: BSS e stack C confinati sotto il charset ($B000-$B7FF);
# charset $B000, schermo $B800 in banca VIC 2, stack C $A000-$AFFF.
# Senza -Oi: l'inline aggressivo gonfia il CODE della UI di ~1,8 KB e
# spinge la BSS fuori dalla finestra $8400-$9FFF (come in chess-alphabeta).
CFLAGS = -t c64 -Ors -m chessui.map -Wl -D,__STACKSIZE__=0x1000 -Wl -D,__HIMEM__=0xB000

all: chessui.prg

chessui.prg: chessui.c comm.s comm.h protocol.h font_writer.h exercises.h
	$(CC65) $(CFLAGS) -o chessui.prg chessui.c comm.s

# Cartuccia di boot 8K: stub loader su /ROML ($8000, /GAME alto, /EXROM
# pilotato dall'ESP32) che si fa scaricare chessui.prg su $DF00 al reset.
# Genera anche esp32/chessui_prg.h (payload per il firmware) e chessui.crt
# (per provare lo stub in VICE: x64sc -cartcrt chessui.crt).
cart: chessui.prg cartstub.bin
	python3 ../tools/make_cart.py

cartstub.bin: cartstub.s cart8k.cfg
	$(CA65) -t c64 -o cartstub.o cartstub.s
	$(LD65) -C cart8k.cfg cartstub.o -o cartstub.bin

# Regressione del timeout: misura il jiffy clock in VICE (bordo verde = ok).
# Serve a non riusare $A0/$A1 al posto di $A2 (clock big-endian, vedi comm.s).
test-timeout: test_timeout.prg
	python3 ../tools/vice_test_timeout.py

test_timeout.prg: test_timeout.c comm.s comm.h
	$(CC65) -t c64 -o test_timeout.prg test_timeout.c comm.s

# esp32/chessui_prg.h e' generato da `make cart` ma non va cancellato: serve
# alla build ESP32 ed e' committato.
clean:
	rm -f chessui.prg chessui.o comm.o test_timeout.prg test_timeout.o \
	      cartstub.o cartstub.bin chessui.crt
