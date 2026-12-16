# esp32chess — scacchi C64 con motore su ESP32

Gioco di scacchi **umano vs computer** per Commodore 64 con una architettura
insolita: **il motore gira sull'ESP32**, dentro la cartuccia `c64esp32cart`,
mentre **il C64 fa solo da interfaccia** (scacchiera, input da tastiera, testo,
in futuro grafica e suoni).

L'ESP32 è l'**unico arbitro** della partita: tiene la posizione 0x88, le regole,
la valutazione e la ricerca alpha-beta. Il C64 mantiene soltanto una **copia
della board per il disegno** e dialoga con l'ESP32 attraverso un protocollo
binario a 8 bit pieni sul bus della cartuccia (`$DE00` / `$DF00` + `/NMI`).

> **Stato attuale: funzionante, provato su hardware reale in tutte le
> modalità** (scacchi, scacchi 960, esercizi, partite famose). La UI C64 è
> **grafica** (scacchiera con pezzi Don's Gambit, suoni SID, joystick) e viene
> avviata in due modi: **scaricata dall'ESP32 al boot** (cartuccia 8K con stub
> in EPROM, ~4 s) oppure **caricata da SD2IEC** senza EPROM. La storia dei bug
> analizzati e risolti (freeze, timeout, jiffy clock big-endian, charset vs
> stack, reset spontanei del C64) è in [`docs/BUGS.md`](docs/BUGS.md).

---

## Indice

- [Screenshot](#screenshot)
- [Architettura](#architettura)
- [Modalità di gioco](#modalità-di-gioco)
- [Hardware e pinout della cartuccia](#hardware-e-pinout-della-cartuccia)
- [Protocollo](#protocollo)
- [Build e prova](#build-e-prova)
- [Stato dello sviluppo](#stato-dello-sviluppo)
- [Struttura del repository](#struttura-del-repository)
- [Roadmap](#roadmap)
- [Riferimenti](#riferimenti)

---

## Screenshot

| | |
|---|---|
| ![Partita AI vs AI](docs/images/snap1.jpg) | ![Partita in corso](docs/images/snap2.jpg) |
| ![Menu principale](docs/images/snap3.jpg) | ![Elenco partite famose](docs/images/snap4.jpg) |

---

## Architettura

```
┌──────────────────────────────┐        bus cartuccia         ┌──────────────────────────┐
│  Commodore 64                │  $DE00 (C64 → ESP32)         │  ESP32 (WROOM-32)        │
│                              │  $DF00 (ESP32 → C64)         │                          │
│  chessui.prg (cc65)          │  /NMI, /I/O1, /I/O2          │  chess.c / chess.h       │
│   - board di display         │  D0..D7, /RESET, /EXROM      │   - board 0x88           │
│   - cursore / input          │ ◄──────────────────────────► │   - movegen legale       │
│   - macchina a stati         │                              │   - alpha-beta + qsearch │
│   - NESSUNA legalità         │                              │   - zobrist / ripetizioni│
└──────────────────────────────┘                              └──────────────────────────┘
```

- **ESP32**: `esp32/esp32.ino` + motore portato da **CHESS 2026**
  (`esp32/chess.c`, `esp32/chess.h`, C89, nessun I/O, nessuna allocazione
  dinamica). Trasporto selezionabile in compilazione:
  - default → `Serial` 115200 (comodo per provare il motore da PC);
  - `-DUSE_C64_BUS` → bus reale della cartuccia.
- **C64**: `c64/chessui.c` (UI testuale con `conio`, da sostituire con la
  scacchiera grafica 3×3-charset di CHESS 2026) + `c64/comm.s` (trasporto a
  byte e handler NMI).

### Flusso di gioco

1. Il C64 chiede colore e livello, poi invia `SET_COLOR`, `SET_LEVEL`,
   `NEW_GAME`.
2. Se l'umano è nero, l'ESP32 (bianco) apre subito con `BEST_MOVE`.
3. L'umano invia `MOVE`; l'ESP32 valida, applica, pensa e risponde con
   `BEST_MOVE` (oppure `ILLEGAL` / `GAME_OVER`).
4. L'ESP32 controlla anche le regole di patta (50 mosse, tripla ripetizione,
   materiale insufficiente).

---

## Modalità di gioco

Il menu a cursore (joystick o tastiera) offre quattro voci.

### Scacchi

Partita umano vs computer: 4 livelli di difficoltà, colore a scelta. La UI
mostra la valutazione corrente, la profondità di ricerca, l'avviso di scacco e
lo storico delle mosse in **due colonne** (YOU / AI) con numeri progressivi.
I **timer** dei due lati usano il **TOD delle due CIA** (niente timer
software). `u` annulla l'ultima coppia di mosse ridisegnando **solo le case
toccate**; il cursore è giallo sulla selezione del giocatore, rosa sulla mossa
dell'AI.

### Scacchi 960 (Fischer random)

Posizione iniziale generata con i vincoli di Fischer (alfieri su colori
opposti, re tra le torri). Il C64 invia il setup all'ESP32 con `960_LOAD`
(8 byte: tipo di pezzo per la prima traversa); arrocchi e regole restano
responsabilità del motore.

### Partite famose (30)

Replay di 30 partite storiche (`FAME_LOAD`/`FAME_NEXT`): avanzamento e
indietro semimossa per semimossa con il joystick o la tastiera; a lista
esaurita la UI mostra il risultato storico della partita. L'elenco delle
partite è in `esp32/famous_games.h` (sorgente: `tools/famous_games.txt`).

### Esercizi (50)

Posizioni caricate con `EX_LOAD` e verificate dal motore sull'ESP32; l'umano
gioca **il lato che vince** e la UI accetta solo la soluzione corretta (i mati
sono forzati, i finali tecnici sono raggiungibili dalla posizione data):

| Sezione | Tema | Nr. |
|---|---|---:|
| A | matto in 1 (donna, torre, cavallo, alfiere, affogato) | 9 |
| B | matto in 2 | 8 |
| C | Re + Torre vs Re (confinamento e matto) | 15 |
| D | Re + Donna vs Re | 8 |
| E | finali di pedone (opposizione, case chiave, quadrato) | 10 |

Durante l'esercizio `v` mostra la soluzione in notazione algebrica
internazionale e `u` resta disponibile per riprovare. Le posizioni e le
soluzioni sono in [docs/ESERCIZI.md](docs/ESERCIZI.md); gli header C64/ESP32
(`c64/exercises.h`, `esp32/exercises.h`) sono generati da
`tools/exercises2h.c` da `tools/exercises.txt`.

### Altre funzioni della UI

- **Pulsante sulla cartuccia** (net `iRST`, GPIO15): reset **contemporaneo** di
  C64 ed ESP32 (pressione ≥ 300 ms; polling, mai interrupt — GPIO15 è pin di
  strapping).
- Effetti sonori SID, charset custom (pezzi Don's Gambit) installato a $B000,
  schermo in banca VIC 2 ($B800).
- Robustezza: timeout su tutte le letture, `GET_HIST` per la resincronizzazione
  dopo un errore di trasporto, errori di link che riportano al **menu** invece
  di uscire dal programma; l'overflow del ring buffer NMI è rilevato, non
  subìto in silenzio.

---

## Hardware e pinout della cartuccia

Scheda: **MH ET LIVE ESP32MiniKit / ESP32-WROOM-32**
(FQBN `esp32:esp32:mhetesp32minikit`).
Hardware condiviso con il progetto [`c64esp32cart`](https://github.com/matt199394/c64esp32cart)
(schema KiCad `c64esp32crt1.1_kicad7`).

La cartuccia usa il **connettore di espansione del C64** (edge connector,
22 pin sul lato superiore + 22 sul lato inferiore) con:

- un **74LS244** che porta verso il C64 i dati scritti dall'ESP32
  (`$DF00` in lettura);
- un **74HC597** (shift register a caricamento parallelo) che cattura il byte
  scritto dal C64 su `$DE00` e lo serializza verso l'ESP32;
- **74LS14** (Schmitt trigger) per `/NMI` e `/RESET`;
- un **BC547** che pilota `/EXROM` dal GPIO2;
- eventuale **27C512** e microSD (non usate da esp32chess).

### ESP32 → segnali della cartuccia

| GPIO ESP32 | Dir. | Segnale | Pin connettore C64 | Note |
|---:|---|---|---:|---|
| 4  | out | D0 | 21 | bus dati ESP32 → C64 (74LS244) |
| 33 | out | D1 | 20 | |
| 14 | out | D2 | 19 | |
| 27 | out | D3 | 18 | |
| 13 | out | D4 | 17 | |
| 22 | out | D5 | 16 | |
| 17 | out | D6 | 15 | |
| 26 | out | D7 | 14 | **anche flow-control**: alto = ESP32 pronto a ricevere |
| 32 | out | `/NMI` | D | impulso ~150 µs per consegnare un byte al C64 |
| 25 | out | `SCLK` | — | clock dello shift register 74HC597 |
| 16 | out | `/PL` (pload) | — | parallel load dello shift register |
| 21 | out | `/RESET` C64 | C | via buffer; alto = C64 in run |
| 2  | out | `/EXROM` (CLED) | 9 | via BC547: **alto = EXROM basso = EPROM mappata** |
| 34 | in  | `SDATA` | — | uscita seriale del 74HC597 (C64 → ESP32) |
| 35 | in  | `/I/O1` | 7 | interrupt: il C64 ha scritto `$DE00` |
| 36 | in  | `/I/O2` | 10 | interrupt: il C64 ha letto `$DF00` |
| 15 | in  | pulsante reset | — | net `iRST`, **non** collegato al `/RESET` del C64 |

### Segnali del connettore di espansione usati

| Pin | Segnale | Uso in esp32chess |
|---:|---|---|
| 1, 22, A, Z | GND | massa |
| 2, 3 | +5 V | alimentazione |
| 4 | `/IRQ` | non usato |
| 5 | `R/W` | qualifica accessi |
| 6 | `DOT Clk` (PHI0) | non usato |
| 7 | `/I/O1` | **`$DE00`** — C64 scrive i comandi verso l'ESP32 |
| 8 | `/GAME` | jumper, tenuto alto |
| 9 | `/EXROM` | pilotato dal BC547 (GPIO2) |
| 10 | `/I/O2` | **`$DF00`** — C64 legge le risposte dall'ESP32 |
| 11 | `/ROML` | jumper ROM (non usato qui) |
| 12 | `BA` | non usato |
| 13 | `/DMA` | non usato |
| 14–21 | D7…D0 | bus dati a 8 bit |
| B | `/ROMH` | jumper ROM |
| C | `/RESET` | pilotato da GPIO21 (run/reset del C64) |
| D | `/NMI` | pilotato da GPIO32, consegna byte al C64 |
| E | `PHI2` | qualifica accessi |
| F–Y | A15…A0 | non usati direttamente (decodifica `/I/O1`, `/I/O2` nel C64) |

> **Nota sul boot (già pagata):** in modalità `USE_C64_BUS` il firmware deve
> pilotare `GPIO21` (reset C64) **alto** e `GPIO2` (`/EXROM`) **basso**, poi
> dare un impulso di reset. Senza questi pin il C64 resta in reset (schermo
> nero). Il bus dati non c'entra: è isolato dal 74LS244, abilitato solo in
> lettura di `$DF00`.

---

## Protocollo

Contratto completo in [`docs/PROTOCOL.md`](docs/PROTOCOL.md). Sintesi:

### Trasporto fisico (8 bit pieni)

| Direzione | Meccanismo |
|---|---|
| **C64 → ESP32** | polling: il C64 attende `$DF00` bit 7 = 1 (ESP32 pronto), poi `STA $DE00`. L'ISR `/I/O1` dell'ESP32 abbassa D7 appena riceve il byte e lo rilegge dallo shift register. |
| **ESP32 → C64** | l'ESP32 mette il byte su D0..D7, abbassa `/NMI` per ~150 µs e attende che il C64 legga `$DF00` (ISR `/I/O2`). L'handler NMI del C64 legge `$DF00` e accoda il byte in un **ring buffer da 16 byte**. |

Non c'è alcun bit di parità né imbottitura a 7 bit: **mossa e score viaggiano
come 2 byte grezzi lo/hi**.

### Comandi C64 → ESP32

| Comando | Codice | Parametri | Significato |
|---|---|---|---|
| `NEW_GAME`  | `0x4E` `'N'` | — | nuova partita |
| `SET_COLOR` | `0x43` `'C'` | 1 byte (0 bianco, 1 nero) | lato dell'umano |
| `SET_LEVEL` | `0x4C` `'L'` | 1 byte (0..3) | difficoltà |
| `MOVE`      | `0x4D` `'M'` | mossa lo, hi | mossa dell'umano |
| `UNDO`      | `0x55` `'U'` | — | ritira l'ultima coppia di mosse |
| `QUIT`      | `0x51` `'Q'` | — | termina / torna al menu |
| `GET_HIST`  | `0x47` `'G'` | — | chiede lo storico mosse (resync) |
| `GO`        | `0x45` `'E'` | — | muovi se è il turno del computer |
| `FAME_LOAD` | `0x46` `'F'` | 1 byte (indice 0..29) | carica la partita famosa |
| `FAME_NEXT` | `0x50` `'P'` | — | prossima semimossa del replay |
| `END_LOAD`  | `0x53` `'S'` | 1 byte (indice) | carica un finale predefinito |
| `EX_LOAD`   | `0x58` `'X'` | 1 byte (indice 0..49) | carica un esercizio |
| `960_LOAD`  | `0x39` `'9'` | 8 byte (pezzi 1ª traversa) | setup Chess 960 |

### Risposte ESP32 → C64

| Codice | Nome | Payload |
|---|---|---|
| `0x00` | `ILLEGAL` | — |
| `0x01` | `ACK` | — |
| `0x02` | `BEST_MOVE` | mossa lo, mossa hi, score lo, score hi, depth (u8), flags (u8) |
| `0x03` | `GAME_OVER` | reason (u8), winner (u8) |
| `0x04` | `HIST` | n lo, n hi, poi n mosse (lo, hi) |
| `0x05` | `MOVED` | flags (u8); nel replay: flags + mossa lo + mossa hi |

`flags`: bit 0 = `F_CHECK`, bit 1 = `F_GAMEOVER` (segue subito `GAME_OVER`).
`reason`: 1 matto, 2 stallo, 3 regola 50 mosse, 4 tripla ripetizione,
5 materiale insufficiente. `winner`: 0 bianco, 1 nero, `0xFF` patta.

### Codifica mossa (16 bit, identica su entrambi i lati)

```
bit  0..6   from (indice 0x88)
bit  7..13  to   (indice 0x88)
bit 14..15  promozione: 0 = N, 1 = B, 2 = R, 3 = Q
MOVE_NONE = 0xFFFF
```

> La promozione a **cavallo** ha indice 0: usare sempre `is_promo()` (pedone
> che arriva sull'ultima traversa), **mai** `M_PROMO(m) != 0`.
>
> Byte sul filo: `lo = m & 0xFF`, `hi = (m >> 8) & 0xFF`.

---

## Build e prova

### C64 (UI)

```bash
cd c64
make                 # -> chessui.prg (per SD2IEC o prove in VICE)
make cart            # -> rigenera esp32/chessui_prg.h + c64/chessui.crt
x64sc chessui.prg    # solo UI: senza cartuccia resta in attesa di $DF00 bit 7
```

Il payload della UI viene incorporato nel firmware (`esp32/chessui_prg.h`):
al boot, lo stub in EPROM della cartuccia lo **scarica dall'ESP32 nella RAM
del C64** ($0801, ~34 KB, ~4 s) e lo esegue.

### Modalità alternativa: UI da SD2IEC

Compilando il firmware con `-DUI_FROM_SD` l'EPROM resta fuori mappa: il C64
boota il BASIC e la UI si carica dal disco dell'SD2IEC
(`LOAD"CHESSUI",8,1` + `RUN`, copiando `c64/chessui.prg` sulla SD).
Comunicazione `$DE00`/`$DF00`+NMI identica: utile per discriminare problemi
di boot/stub dai reset spontanei del C64 (vedi `docs/BUGS.md`, sessione 20).

```bash
arduino-cli compile --fqbn esp32:esp32:mhetesp32minikit \
  --build-property "build.extra_flags=-DUSE_C64_BUS -DUI_FROM_SD" esp32
arduino-cli upload  -p /dev/ttyACM0 --fqbn esp32:esp32:mhetesp32minikit esp32
```

In questa variante lo stub e la EEPROM non servono (l'EPROM puo' restare
anche vuota): il C64 parte in BASIC, la cartuccia deve restare inserita
solo per il bus `$DE00`/`$DF00`, `/NMI` e il reset pilotato.

### ESP32 (motore via seriale, per test)

```bash
arduino-cli compile --fqbn esp32:esp32:mhetesp32minikit esp32
arduino-cli upload  -p /dev/ttyACM0 --fqbn esp32:esp32:mhetesp32minikit esp32

# prova automatica del protocollo sulla USB (pyserial)
python3 tools/uart_test.py /dev/ttyACM0          # umano bianco
python3 tools/uart_test.py /dev/ttyACM0 black    # umano nero
```

### ESP32 (bus cartuccia)

```bash
arduino-cli compile --fqbn esp32:esp32:mhetesp32minikit \
  --build-property "build.extra_flags=-DUSE_C64_BUS" esp32
arduino-cli upload  -p /dev/ttyACM0 --fqbn esp32:esp32:mhetesp32minikit esp32
```

> In VICE, senza cartuccia, `comm_tx_byte` resta in attesa di `$DF00` bit 7:
> per provare solo la UI serve un mock dell'ESP32 (TODO) oppure l'hardware
> reale.

---

## Stato dello sviluppo

### Fatto e verificato su hardware reale

- [x] Porting del motore CHESS 2026 su ESP32 (board 0x88, movegen, alpha-beta,
      quiescenza, zobrist, regole di patta).
- [x] Trasporto ESP32: `Serial` (default) e bus cartuccia (`-DUSE_C64_BUS`).
- [x] Trasporto C64: `comm.s` (tx in polling + rx via NMI, ring buffer 16 byte
      con timeout, overflow rilevato e resync via `GET_HIST`).
- [x] Boot del C64 pilotato dall'ESP32 (`/RESET` + `/EXROM`) con stub in EPROM
      che scarica la UI dall'ESP32; variante `-DUI_FROM_SD` (caricamento da
      SD2IEC, senza EPROM mappata).
- [x] UI grafica: scacchiera con pezzi Don's Gambit, pannello sinistro
      (valutazione, profondità, scacco, storico YOU/AI, timer su TOD CIA1/CIA2),
      suoni SID, joystick con debounce, menu a pagine a cursore.
- [x] Modalità: scacchi (undo selettivo, promozione, arrocco, en passant),
      **scacchi 960**, **50 esercizi** in 5 sezioni, **30 partite famose** in
      replay.
- [x] Pulsante sulla cartuccia (GPIO15) = reset contemporaneo di C64 ed ESP32;
      log seriale del motivo di reset dell'ESP32 al boot.
- [x] Robustezza: gli errori di link riportano al menu invece di uscire dal
      programma; resincronizzazione con ricostruzione della posizione.
- [x] Entrambi i target compilano puliti.

### Da fare

- [ ] Mock ESP32 per provare la UI in VICE senza cartuccia.
- [ ] Transposition table / history heuristic sull'ESP32.
- [ ] `SEARCH_INFO` periodico durante il "penso…".
- [ ] Stabilizzazione dei reset spontanei del C64 (hardware: alimentatore,
      condensatori, contatti porta espansione — vedi `docs/BUGS.md`,
      sessione 20).

### Storia dei bug

Tutti i bug analizzati e risolti — freeze dopo N mosse (timeout + resync),
jiffy clock big-endian, flash della scacchiera al RUN, charset che cancellava
lo stack C, uscite silenziose al BASIC, schermate blu — sono documentati con
causa, verifica e lezione in [`docs/BUGS.md`](docs/BUGS.md).

---

## Struttura del repository

```
esp32/
  esp32.ino        sketch Arduino: trasporto (Serial / bus) + sessione + protocollo
  chess.c          motore (porting di CHESS 2026; non modificare senza perft)
  chess.h
  protocol.h       costanti del protocollo (KEEP IN SYNC con c64/protocol.h)
  famous_games.h   le 30 partite famose (mosse, nomi, risultato)
  exercises.h      i 50 esercizi (posizioni + soluzioni, generato)
  endgames.h       i finali predefiniti (generato)
  chessui_prg.h    payload della UI incorporato nel firmware (generato da make cart)
c64/
  chessui.c        UI grafica + macchina a stati + menu
  comm.s           trasporto byte a byte $DE00/$DF00 + handler NMI
  comm.h
  cartstub.s       stub in EPROM: scarica la UI dall'ESP32 al boot
  font_writer.h    charset di base (glyph, cursor arrow, pezzi Don's Gambit)
  exercises.h / endgames.h   dati esercizi/finali lato C64 (generati)
  protocol.h
  Makefile         make -> chessui.prg; make cart -> chessui_prg.h + chessui.crt
docs/
  images/          screenshot ridimensionati per il README
  PROTOCOL.md      contratto del protocollo + trasporto fisico
  ESERCIZI.md      le 50 posizioni con soluzioni
  BUGS.md          storia dei bug analizzati e risolti
tools/
  uart_test.py     prova il motore via seriale
  make_cart.py     genera il payload per il firmware + il .crt di prova
  pgn2moves.c      converte il PGN delle partite famose
  exercises2h.c    genera exercises.h da exercises.txt
  endgames2h.c     genera endgames.h da endgames.txt
  san_tool.h       utilità SAN condivise
```

---

## Roadmap

1. ~~Porting motore + protocollo + UI~~ (fatto: grafica, joystick, suoni,
   timer TOD, undo, 960, esercizi, partite famose).
2. **Stabilizzare l'alimentazione del C64** (reset spontanei in gioco —
   hardware, vedi `docs/BUGS.md` sessione 20).
3. Mock dell'ESP32 per provare la UI in VICE senza cartuccia.
4. Transposition table + history heuristic sull'ESP32.
5. `SEARCH_INFO` periodico (nodi/depth) durante la ricerca.
6. Ampliare il fascicolo esercizi (mati in 3, finali di torre, ecc.),
   verificando ogni posizione con il motore.
7. Test su hardware reale: timing `/NMI` (150 µs), rimbalzo joystick,
   lunghe sessioni di gioco.

---

## Riferimenti

- Specifica di progetto: `~/lavoro/esp43chess/AGENTS.md` (architettura,
  hardware, protocollo) e `~/lavoro/chess2026/AGENTS.md` (motore CHESS 2026,
  codifica mosse, board 0x88, UI C64).
- Cartuccia e schema: <https://github.com/matt199394/c64esp32cart>
  (KiCad `c64esp32crt1.1_kicad7`, schematic, gerber).
- Ispirazione hardware: chat64 cart di Bart Venneker e Theo van den Beld.

## Licenza

Codice del motore derivato da **CHESS 2026**; il resto è materiale del
progetto. Aggiungere qui la licenza definitiva prima della pubblicazione
(es. MIT/GPL) — attualmente **non specificata**.
