# AGENTS.md — esp32chess (bozza, sessione 25 nov)

Gioco di scacchi **umano vs computer**: il **motore gira sull'ESP32** (cartuccia
c64esp32cart), il **C64 fa solo da UI** (scacchiera, tastiera, testo, suoni).

> Specifica di riferimento: `~/lavoro/esp43chess/AGENTS.md` (architettura,
> hardware, protocollo) e `~/lavoro/chess2026/AGENTS.md` (motore CHESS 2026,
> codifica mosse, board 0x88, UI C64). Leggerli prima di toccare qualcosa.

## Stato: prima bozza funzionante in compilazione

- **FATTO** porting motore (`chess.c`/`chess.h` di CHESS 2026) sull'ESP32.
- **FATTO** protocollo §4 implementato su entrambi i lati.
- **FATTO** trasporto ESP32: `Serial` (default, per test) + bus cartuccia
  (`-DUSE_C64_BUS`).
- **FATTO** trasporto C64: `comm.s` (tx polling + rx via NMI, ring buffer 16B).
- **FATTO** UI C64 **grafica** 3×3-caratteri: scacchiera 24×24, charset hires
  con le forme dei pezzi di "Don's Gambit" (estratte da dongambit.png:
  neri solidi, bianchi a contorno), pannello sinistro, effetti sonori SID,
  joystick port 2,
  menu a cursore (freccia laterale, su/giu joystick, fire = seleziona;
  tasti CRSR e RETURN come equivalente tastiera, '.' = indietro;
  principale a 5 voci: FAMOSE, GIOCA, SCACCHI 960, ESERCIZI, CREDITS),
  doppio timer (giocatore/AI, una riga sotto il titolo), mossa del giocatore
  mostrata subito (snapshot/restore),
  avviso "SCACCO!" (rosso = sei sotto scacco, giallo = hai dato scacco),
  cronologia mosse a schermo + undo con `u`, replay manuale delle partite
  famose (joystick destra = avanti, sinistra = indietro; il rewind
  ridisegna solo le case toccate dalla semimossa ritratta; nome della
  partita su due righe sotto il titolo), partite Chess960 con arrocco
  completo FIDE,
  e uscita SOLO con `Q` = menu principale (in qualunque momento della
  partita e sul risultato; il tasto N non esiste piu').
- **NOTA** patte reclamabili (50 halfmove, triplica ripetizione) NON chiudono
  la partita: arrivano come flag `F_DRAW50`/`F_DRAWREP` e sono mostrate come
  avviso; chiudono solo matto/stallo/materiale/75 halfmove/ripetizione 5x.
- **TODO** vedere "Prossimi passi" in fondo.

## Build (verificati in questa sessione)

```bash
# C64 UI -> chessui.prg
cd c64 && make

# regressione del timeout di comm_rx_byte (VICE headless, bordo verde = ok)
cd c64 && make test-timeout

# cartuccia di boot: stub EEPROM 8K + header ESP32 + .crt per VICE
cd c64 && make cart

# ESP32 motore (seriale)
arduino-cli compile --fqbn esp32:esp32:mhetesp32minikit esp32
arduino-cli upload  -p /dev/ttyACM0 --fqbn esp32:esp32:mhetesp32minikit esp32

# ESP32 motore (bus cartuccia)
arduino-cli compile --fqbn esp32:esp32:mhetesp32minikit \
  --build-property "build.extra_flags=-DUSE_C64_BUS" esp32

# prova motore via seriale
python3 tools/uart_test.py /dev/ttyACM0          # umano bianco
python3 tools/uart_test.py /dev/ttyACM0 black    # umano nero
```

Entrambi i target compilano puliti (nessun warning).

## Struttura

```
esp32/
  esp32.ino        sketch: trasporto + sessione + protocollo
  chess.c/chess.h  motore (copiato da chess2026, non modificare senza perft)
  protocol.h       costanti protocollo (KEEP IN SYNC con c64/protocol.h)
c64/
  chessui.c        UI grafica hires (forme pezzi Don's Gambit) + macchina a stati
  font_writer.h    font 512B per il charset custom
  comm.s/comm.h    byte a byte $DE00/$DF00 + NMI ($0318, ring buffer 16B)
  protocol.h       costanti protocollo
  Makefile         cl65 -> chessui.prg
  test_timeout.c   regressione timeout comm_rx_byte (VICE)
docs/PROTOCOL.md   contratto del protocollo + trasporto fisico
tools/uart_test.py prova motore su seriale
tools/vice_test_timeout.py  esegue test_timeout.prg in x64sc, controlla il bordo
```

## Decisioni prese in questa sessione (da non ribaltare senza motivo)

1. **Trasporto a 8 bit pieni**, NON a 7 bit:
   - C64 → ESP32: polling + flow control (`$DF00` bit 7 = "pronto", poi `STA $DE00`).
   - ESP32 → C64: byte su `$DF00` + impulso `/NMI`; il C64 legge nel handler NMI.
   - Quindi mossa (16 bit) e score (s16) viaggiano come **2 byte grezzi lo/hi**.
2. **Handler NMI utente installato al vettore RAM `$0318`**: il KERNAL a `$FE43`
   fa SOLO `sei` + `jmp ($0318)` **senza** pushati i registri (il default di
   `$0318` punta a `$FE47`, l'handler RESTORE, che li pusha lui). Quindi
   l'handler in `comm.s` salva/ripristina A, X, Y da solo (come `+pushreg`/`+popreg`
   della cartuccia di riferimento); P lo ripristina `rti`. Attenzione: NON fare
   `pla/tay, pla/tax, pla` all'ingresso: spillerebbe i 3 byte (PCL,PCH,P) pushata
   dall'NMI e `rti` leggerebbe spazzatura -> crash del C64 (sintomo: READY).
3. **Ring buffer rx da 16 byte (15 utili)** in `comm.s`: assorbe la raffica
   `BEST_MOVE` (7 byte) + `GAME_OVER` (3) senza perdite.
4. **ESP32 = unico arbitro**; la UI C64 mantiene solo una copia della board per
   il display (`apply_move_local`, gestisce arrocco/en passant/promozione solo
   per disegnare) e NON decide la legalità.
5. **Livelli motore** (draft, da rivedere): easy d2/0s, medium d4/1s, hard d6/3s,
   expert d8/6s. `quiesceMax = 4`.
6. **UNDO** ricostruisce la partita dall'inizio riapplicando le mosse tranne le
   ultime due (sia ESP32 sia C64, con storico locale). Semplice e corretto.
   In una partita 960 riparte dalla posizione 960 (`pos960` su ESP32,
   `start960` sulla UI), azzerata solo da `NEW_GAME`/`QUIT`/`FAME_LOAD`.
7. **Chess960, arrocco completo** (scelta esplicita dell'utente): la mossa di
   arrocco viaggia come **re -> casa della propria torre** (forma ±2 accettata
   per il replay delle famose, via `castle_normalize()`); la legalità completa
   è in `castle_ok()` (percorsi liberi re/torre scavaltrandosi a vicenda, case
   battute con re e torre rimossi). Le case di partenza di re e torri vengono
   da `setup_castling()`, chiamata anche da `new_game()` (posizione standard).
   Il motore 960 è validato con perft incrociato C/Python su layout critici
   (re su b1/c1/e1/g1) oltre al perft standard.
8. **Arrocco 960: collisioni tra le case di re e torre** (bug re/regina che
   sparivano + "PATTA" al posto del matto): in `make_move`/`unmake_move`
   le case `to` (= casa della torre), `kingTo` (colonna c/g) e `rookTo`
   (colonna d/f) possono sovrapporsi a coppie quando la torre parte dalla
   colonna c/f (torre ferma: `rookTo == rookFrom`) o da quella di atterraggio
   del re (`kingTo == rookFrom`). Ordine obbligatorio in `make_move`: liberare
   `to`, azzerare `rookFrom` solo se diverso da `to`, piazzare torre e re;
   in `unmake_move` non azzerare `rookTo` se coincide con `rookFrom` o `from`.
   Stesso ordine in `apply_move_local()` sulla UI. Validato con self-play
   (make/unmake round-trip + posKey incrementale) e perft standard 1-5.
9. **Undo `u` a ridisegno selettivo**: la board locale viene comunque
   ricostruita dall'inizio (regola 6), ma a schermo si ridisegnano SOLO le
   case il cui pezzo e' cambiato (la differenza board/board copre anche
   arrocco ed en passant) piu' le evidenziazioni spostate: vecchia e nuova
   ultima mossa, selezione del giocatore, cursore joystick. Niente piu'
   `draw_board()` sull'undo. I colori di evidenziazione distinguono il
   giocatore (giallo) dall'AI (rosa, `COLOR_LIGHTRED`); chi ha mosso per
   ultimo si ricava da `lside` (e' sempre il contrario di chi e' al tratto,
   in ogni punto in cui `h2` e' significativo).
10. **Boot da cartuccia 8K con loader sull'ESP32**: la UI NON sta in
   ROM (CODE+RODATA ≈ 27,5K > 16K, e comunque charset `$B000`/schermo
   `$B800`/stack `$A000-$AFFF` colliderebbero con la finestra ROM di una
   cart 16K). Schema: EEPROM 8K su /ROML con solo lo stub (`c64/cartstub.s`,
   `make cart`); /GAME alto FISSO (a massa = Ultimax o ROMH su
   `$A000-$BFFF`, in entrambi i casi la UI non puo' girare); /EXROM pilotato
   dall'ESP32 (CLED: HIGH = EPROM mappata, LOW = rilasciata). Al reset lo
   stub (CBM80) chiede il download su `$DF00` (lockstep, bit 7 = pronto,
   ack per byte su `$DE00`, niente NMI: vedere "Modalita' loader" in
   `docs/PROTOCOL.md`); l'ESP32 serve `esp32/chessui_prg.h` (generato da
   `tools/make_cart.py`, committato) e poi rilascia /EXROM e manda GO.
   Lo stub fa `cli` prima del salto (il crt0 cc65 non lo fa) e salta
   all'entry cc65 ($080D) in RAM: il gioco gira identico a oggi. Due
   insidie chiuse: CHROUT vuole PETSCII, quindi il messaggio di caricamento
   (stringa ASCII) va scritto direttamente in screen RAM con `and #$3F`; e
   `linkSetup()` tiene /RESET del C64 basso finche' EPROM e bus sono pronti,
   perche' CINT non tocca `$DD00` (banca VIC) e un avvio libero durante il
   boot dell'ESP32 mostra schermata sporca.
11. **Esercizi al posto dei finali**: la voce ESERCIZI del menu carica una
   di 50 posizioni (`CMD_EX_LOAD 0x58`): l'indice finisce in `endActive`
   sull'ESP32 e `exActive` sulla UI (stesso valore), cosi' UNDO/resync
   gia' funzionano senza tocchi. Dati in
   `tools/exercises.txt` -> `tools/exercises2h.c` (valida con il motore
   vero) -> `esp32/exercises.h` + `c64/exercises.h` (committati). Obiettivo
   sul MSG_ROW a ogni inserimento mossa (`show_goal()`); `v` in un
   esercizio mostra la soluzione (`MOVE_SOL`, solo se `exActive != 0xFF`:
   in partita normale `v` resta un carattere qualunque). ATENZIONE al
   budget: CODE+RODATA+DATA+INIT+BSS devono stare sotto `$A000` (stack
   sopra, charset `$B000`, schermo `$B800`): l'header C64 usa larghezze
   esatte calcolate dal generatore (ogni byte di RODATA spinge la BSS),
   dopo l'inserto la BSS finisce a `$9D7B` con ~645 byte di margine.
   Posizioni e soluzioni dei mati verificate a monte con python-chess
   (ricerca esaustiva del matto in N esatto) e Stockfish; i finali
   tecnici (KRK/KQK/KPK) hanno punteggio di matto Stockfish ma nessuna
   linea fissa (`-`), vedi `docs/ESERCIZI.md`.
12. **Pulsante di reset della cartuccia** (net `iRST` -> GPIO15, NON
   cablato al `/RESET` del C64): gestito in polling con tenuta continua di
   300 ms (`pollResetButton()` chiamata nel `loop()`, mai in interrupt:
   GPIO15 è pin di strapping MTDO, gli interrupt causavano riavvii casuali
   nel firmware c64esp32cart; la tenuta lunga evita che un disturbo sulla
   linea scateni un riavvio). Alla conferma: C64 tenuto in reset e
   `ESP.restart()`; al riavvio `linkSetup()` tiene `/RESET` basso, rimappa
   l'EPROM e rilascia: il C64 riparte dallo stub con il download della UI.
   `setup()` logga `esp_reset_reason()` (3 = restart volontario, 5 =
   brownout, 7 = watchdog, 4 = panic): serve a diagnosticare i reset del
   C64 a schermo blu causati da riavvii dell'ESP32.
   Per potere leggere il pulsante, nel `loop()` BUS `linkReadByte` usa
   timeout 25 ms invece di attesa infinita (sicuro: il byte catturato
   dall'ISR sopravvive al timeout; il lato C64 campiona D7 in loop
   continuo con timeout ~58 ms). Limito noto: mentre l'ESP32 pensa
   (dispatch bloccante) il pulsante non viene letto.
13. **Prova UI da SD2IEC** (`-DUI_FROM_SD` nel firmware): l'EPROM resta
   SEMPRE fuori mappa (CLED LOW) e il C64 boota il BASIC; la UI si carica
   con `LOAD"CHESSUI",8,1` + `RUN` da SD2IEC (`c64/chessui.prg`, header
   BASIC SYS 2061 = entry $080D, committato apposta per la prova). La
   comunicazione $DE00/$DF00+NMI non dipende da /EXROM. Utile per
   discriminare i reset spontanei del C64: se il blu fisso persiste anche
   da SD, la via stub/EPROM non c'entra (alimentazione/contatti).
14. **Gli errori di link non fanno MAI uscire dal programma**: tornano al
   menu (`replay_loop`/`game_loop` restituiscono 2, `main` fa `continue`
   con `exActive = 0xFF`). Prima così un errore di link portava al
   `return` da `main` → `_exit` di cc65 → ritorno silenzioso al BASIC
   (schermata BASIC intatta = era quello, NON un reset del C64). Inoltre
   l'overflow del ring buffer NMI ora è un errore DETETTATO
   (`_comm_rx_ovf` in `comm.s`: `comm_rx_byte`/`comm_rx_poll` ritornano
   -1 e si resincronizza) invece di scartare byte in silenzio e
   sfasare il protocollo.
15. **Patte automatiche vs matto in corso (fix "75 mosse patta")**: DALLE
   100 halfmove (dove la ricerca normale diventa muta: tutto valuta 0)
   la scelta della mossa passa alla ricerca cieca (`blind_think`, depth
   10/4M nodi, senza deadline) che MANTIENE il taglio ripetizione a
   punteggio 0 e disabilita solo il taglio delle 100 halfmove
   (`search` in `chess.c`): chi vince evita le ripetizioni e progredisce
   verso il matto, chi perde le cerca. Il matto in orizzonte O un
   vantaggio netto (≥ 300 cp, `BLIND_WIN_CP`) senza posizione ripetuta
   impediscono la chiusura automatica; la CHIUSURA (patte automatiche)
   scatta a `AUTO_DRAW_HM`=300 halfmove o alla tripla: `halfmove` è
   passato a u16 (con u8 la soglia 300 non era raggiungibile, wrap a
   255) e `repetition_count()` usa un indice u16. La tripla resta il
   terminatore delle posizioni morte (il difensore la forza subito).
   La UI mostra reason 3 come "150 MOSSE". Validato su host: KRK (anche
   partendo da halfmove=250) termina con SCACCO MATTO, patta morta
   chiude in poche semimosse con RIPETIZIONE; perft standard 1-5 e 960
   NNRKBBQR invariati dopo il cambio tipo di halfmove/Undo.
16. **AI vs AI anche sugli scacchi 960**: la voce COLORE del menu
   SCACCHI 960 ha la terza opzione "AI VS AI" (`ask_color960`): livelli
   AI1/AI2, poi `SET_COLOR 2` + `SET_LEVEL` + `960_LOAD` SENZA
   `NEW_GAME` (ripartirebbe dallo standard; `load_960` azzera già
   lato/halfmove/storico), poi il flusso `aia_loop` standard.

## Insidie già pagate (non reintrodurle)

1. Arduino richiede che il `.ino` abbia lo **stesso nome della cartella**:
   `esp32/esp32.ino` (non `esp32chess.ino`).
2. Core ESP32 3.x: `gpio_set_level()` vuole `gpio_num_t` → serve il cast
   `(gpio_num_t)busD[i]`, altrimenti non compila.
3. Su cc65 `histN` dev'essere `unsigned int` (non `unsigned char`): il check
   `histN < 400` con `unsigned char` è costante (warning + buffer overflow
   dopo 256 semimosse).
4. `chess.c` ha `__fastcall__` solo dentro `#ifdef USE_ASM_MOVEGEN`: NON
   definire `USE_ASM_MOVEGEN` su ESP32 (il movegen C è quello giusto).
5. Promozione a cavallo = indice 0: usare `is_promo()`, mai `M_PROMO(m) != 0`.
6. **Boot del C64 = schermo nero**: in `USE_C64_BUS` il `linkSetup()` DEVE
   pilotare `GPIO21` (`oC64RST`) HIGH e `GPIO2` (`CLED`/`/EXROM`) LOW, poi
   fare un impulso di reset. Senza questi pin il C64 resta in reset (GPIO21
   flottante → `/RESET` basso via 74LS14) e non si avvia. Il bus dati D0-D7
   NON c'entra: è isolato dal 74LS244 (abilitato solo su lettura `$DF00`,
   net `IO2` → `U3-1`/`U3-19`). Vedi schema `c64esp32cart/c64esp32crt1.1_kicad7`.
7. **Il jiffy clock del C64 è BIG-ENDIAN**: il byte che cambia 60 volte al
   secondo è `$A2` (`UDTIM` a `$F69B`: `inc $a2` → carry su `$A1` → `$A0`);
   `$A1` cambia ogni 4,27 s, `$A0` ogni 18,2 min. Ogni timeout implementato
   "a mano" (es. `comm_rx_byte`) deve leggere **`$A2`**: con `$A1`/`$A0` il
   timeout diventa 256×/65536× più lungo, cioè un freeze silenzioso. Questo
   errore è già costato un bug lungo (vedi "Sessione 10" in `docs/BUGS.md`).
   Regressione: `make test-timeout` in `c64/` (VICE headless).

## Prossimi passi (ordine suggerito)

1. ~~Porting motore + protocollo + UI testuale~~ FATTO (bozza).
2. Provare il motore con `tools/uart_test.py` (e un paio di mosse: `e2e4`,
   promozione `e7e8q`, mossa illegale).
3. ~~Portare la UI grafica C64 3×3-charset~~ FATTO (grafica, SID, joystick,
   timer, mossa immediata; font in `c64/font_writer.h`).
4. Mock dell'ESP32 (o modalità simulata) per provare la UI in VICE senza
   cartuccia.
5. Transposition table + history heuristic sull'ESP32 (RAM/CPU abbondanti).
6. `SEARCH_INFO` periodico per nodi/depth durante il "penso…".
7. Undo robusto, promozione con scelta, conferma uscita.
8. Test su hardware reale: handshake `$DF00` bit 7, rimbalzo joystick, timing
   `/NMI` (150 µs).

## Regole per chi modifica

1. La **legalità è solo dell'ESP32**: la UI non deve fidarsi della propria board.
2. Codifica mossa (16 bit) e board 0x88 sono **condivise**: modifiche insieme su
   `esp32/` e `c64/` + `protocol.h` su entrambi i lati.
3. `docs/PROTOCOL.md` è il contratto: estendere senza rompere i comandi esistenti.
4. Se tocchi `chess.c`/`chess.h`, valida con il perft di CHESS 2026 prima.
5. Prima di ogni commit: `make` in `c64/` e i due `arduino-cli compile` sopra.
