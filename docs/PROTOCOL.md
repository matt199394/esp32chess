# Protocollo di comunicazione ESP32 ↔ C64 (bozza v0)

Contratto minimo descritto in `~/lavoro/esp43chess/AGENTS.md` §4, qui precisato
per quanto riguarda il **trasporto fisico**.

## Trasporto fisico (cartuccia c64esp32cart)

Due registri, due direzioni, entrambi **a 8 bit pieni**:

| Direzione | Come | Dettaglio |
|---|---|---|
| C64 → ESP32 | polling + flow control | il C64 attende `$DF00` bit 7 = 1 (ESP32 "pronto"), poi `STA $DE00` |
| ESP32 → C64 | NMI + handshake di lettura | l'ESP32 mette il byte su `$DF00`, abbassa `/NMI`, aspetta che il C64 legga `$DF00` |

Nota importante: **niente "bit 7 = dati a 7 bit"**. Il bit 7 di `$DF00` è il
flag "pronto" solo nella direzione C64→ESP32; nell'altra direzione `$DF00`
trasporta un intero byte e la sincronizzazione è fatta con la linea `/NMI`.
Quindi **mossa e score viaggiano come 2 byte grezzi (lo, hi)** e non serve
ricodificarli a 7 bit.

### C64 → ESP32 (comando)

```
wait_for_ready:  lda $df00 / bpl wait_for_ready   ; bit7 alto = pronto
                 sta $de00                        ; scrive il byte
```

L'ISR `io1` dell'ESP32 abbassa `oC64D7` (bit 7 di `$DF00`) appena riceve il
byte, e il loop principale lo rialza quando ha finito di processarlo.

### ESP32 → C64 (risposta)

```
outByte(b)         ; byte su D0..D7
triggerNMI()       ; /NMI basso ~150us
wait io2           ; il C64 ha letto $df00
```

Il C64 installa un handler NMI **utente** al vettore RAM `$0318` (il KERNAL vi
salta per gli NMI non-RESTORE). L'handler legge `$df00` e lo accoda a un ring
buffer da 16 byte (15 utili), così le raffiche di risposta non si perdono;
gli NMI generati dal CIA2 (tasto RESTORE) vengono riconosciuti dal bit 4 di
`$dd0d` e scartati. `comm_rx_byte` ha un timeout: alla scadenza svuota il
buffer e ritorna `-1` invece di bloccare il C64.

## Modalita' loader (boot da cartuccia 8K)

La cartuccia porta una EEPROM 8K su /ROML (`$8000-$9FFF`) con lo stub loader
(`c64/cartstub.s`, immagine generata da `make cart` in `c64/`); `/GAME` resta
alto, `/EXROM` e' pilotato dall'ESP32 (CLED: HIGH = EPROM mappata, LOW =
rilasciata). Al reset il C64 boota nello stub (firma `CBM80` a `$8004`), che
si fa servire la UI dall'ESP32 e poi salta al gioco in RAM. Via cartuccia il
KERNAL salta `$FCE2` alla firma `CBM80` **senza** fare IOINIT/RAMTAS/RESTOR/CINT:
lo stub li rifà lui (`jsr $fda3/$fd50/$fd15/$ff5b`, come il bootstrap di
riferimento di `c64esp32cart`), quindi `$01 = $37`, `$0318` = `rti`. Il flusso,
prima
di qualunque comando normale:

| Passo | Direzione | Byte | Significato |
|---|---|---|---|
| 1 | C64 → ESP32 | `$AA` `LOADER_REQ` | richiesta download (retry ogni ~4 s) |
| 2 | ESP32 → C64 | `$A5` `LOADER_ACK` | ok, arrivo |
| 3 | ESP32 → C64 | 6 byte | header: dst lo/hi, entry lo/hi, n lo/hi |
| 4 | ESP32 → C64 | n byte | payload di `chessui.prg` (senza load address) |
| 5 | C64 → ESP32 | `$AB` `LOADER_DONE` | payload ricevuto |
| 6 | ESP32 | — | rilascia /EXROM (la RAM `$8000-$9FFF` torna visibile) |
| 7 | ESP32 → C64 | `$DA` `LOADER_GO` (ripetuto) | salta all'entry |
| 8 | C64 → ESP32 | `$AC` `LOADER_GOACK` | conferma, jump all'entry point |

Regole del canale loader:

- Ogni trasferimento ESP32 → C64 ha **bit 7 = 1**: e' solo il flag "pronto"
  del polling D7 dello stub (`lda $df00 / bmi`), non può portare dati. Per
  questo header e payload viaggiano come **due nibble per byte** (ognuno
  mascherato con `and #$0F`); `LOADER_ACK` e `LOADER_GO` restano byte interi
  (hanno già bit 7 = 1). Prima e dopo il payload l'ESP32 mette `$00` sul bus
  (bit 7 basso) perche' il polling dello stub non scatti sul byte vecchio.
- Ogni byte consumato viene ackato con una scrittura su `$DE00`: canale
  **lockstep**, un ack per byte, nessuna perdita possibile; niente NMI in
  questa fase.
- Lo stub lavora con `$01 = $37` (LORAM=HIRAM=1: cart ROM a `$8000` e
  KERNAL a `$E000`, BASIC a `$A000`; la fase stub non scrive mai in
  `$A000-$BFFF`, quindi non serve la RAM lì) e `sei` dopo l'init KERNAL: le
  scritture sotto la finestra ROM finiscono comunque nella RAM. Prima del
  jump fa `cli` (il crt0 cc65 non lo fa) e punta `$0318` a un `rti`; il
  crt0 di chessui poi ricava `$01 = $36` da solo (BASIC fuori, RAM
  `$A000-$BFFF` visibile per schermo e stack).
- **La coda dello stub gira in RAM a `$C000`**: dal DONE in poi l'ESP32
  toglie l'EPROM dalla mappa (`$8000-$9FFF` torna RAM), quindi DONE, attesa
  GO, GOACK e jump vengono eseguiti da `$C000` (sempre RAM con qualunque
  `$01`),
  copiati lì prima del DONE. Eseguirli da EPROM sarebbe un crash: e' lo
  stesso motivo per cui il bootstrap di riferimento copia il loader a
  `$C000` prima del comando 112. Anche il vettore NMI `$0318` viene
  ripuntato a un `rti` in RAM prima del DONE.
- La scritta "CARICAMENTO DA ESP32" viene scritta **direttamente nella RAM
  schermo** (`$0428`, riga 1) convertendo ASCII `->` screen code con `and #$3F`:
  via `$FFD2`/CHROUT la stringa ASCII esce con glifi grafici (CHROUT si aspetta
  PETSCII, A-Z = `$C1-$DA`; le cifre `$30-$39` coincidono in entrambe le
  tabelle, per questo in prova si leggeva solo il "32" finale).
- Lo stub NON sistema registri VIC a mano: CINT copia la tabella `$ECB9` su
  `$D000-$D02E` (`$D016=$08`, `$D018=$14`, bordo `$0E`/sfondo `$06`) e IOINIT
  riporta la banca VIC a 0 (`$DD00=$07`, `$DD02=$3F`): lo stato VIC/CIA di
  una sessione precedente che sopravvive al reset non conta.
- `linkSetup()` tiene /RESET del C64 basso dal primo istante e lo rilascia
  solo con EPROM mappata e bus pronto: il C64 boota una volta sola, direttamente
  nello stub. (Prima lasciava un primo avvio libero durante il boot
  dell'ESP32.) Un pull-down hardware sull'ingresso del 74LS14 copre anche la
  finestra del bootloader ESP32, che il firmware non puo' raggiungere.
- Se il GOACK non arriva in ~1 s l'ESP32 rimappa l'EPROM: un reset del C64
  riparte dallo stub e ritenta il boot da cartuccia.
- Dopo il boot da cartuccia non chiamare mai CLR (`$a659`) né il relink BASIC
  (`$a533`): `TXTTAB`/`VARTAB` contengono spazzatura e il Basic si blocca
  (cartella di riferimento `c64esp32cart`, `boot_loader.inc`).
- Con /GAME a massa nulla di questo funziona: EXROM alto = Ultimax (niente
  KERNAL), EXROM basso = la finestra ROMH copre `$A000-$BFFF` (charset,
  schermo e stack della UI) per qualunque `$01`.

## Messaggi

Tutti i comandi sono **1 byte + eventuali parametri**; tutte le risposte sono
**1 byte + eventuale payload**.

### C64 → ESP32

| Comando | Codice | Parametri | Significato |
|---|---|---|---|
| `NEW_GAME`  | `0x4E` 'N' | — | nuova partita da posizione iniziale |
| `SET_COLOR` | `0x43` 'C' | 1 byte: 0 bianco, 1 nero, 2 nessun lato umano | lato dell'umano; con 2 (AI vs AI) `GO` muove sempre per chi ha il tratto e il C64 guida i due motori alternando `SET_LEVEL` + `GO` |
| `SET_LEVEL` | `0x4C` 'L' | 1 byte: 0..3 | difficoltà |
| `MOVE`      | `0x4D` 'M' | 2 byte: mossa lo, hi | mossa dell'umano |
| `UNDO`      | `0x55` 'U' | — | ritira la coppia di mosse |
| `QUIT`      | `0x51` 'Q' | — | fine / torna al menu |
| `GET_HIST`  | `0x47` 'G' | — | chiede lo storico mosse (resync) |
| `GO`        | `0x45` 'E' | — | muovi se è il turno del computer, altrimenti `ACK` |
| `FAME_LOAD` | `0x46` 'F' | 1 byte: indice partita famosa (0..29) | prepara il replay: `ACK` + n lo + n hi (n = semimosse della partita) |
| `FAME_NEXT` | `0x50` 'P' | — | applica la prossima semimossa della partita famosa: `MOVED` + flags + mossa lo + mossa hi, oppure `GAME_OVER` a lista esaurita |
| `END_LOAD`  | `0x53` 'S' | 1 byte: indice finale (0..6) | carica la posizione del finale: `ACK`. L'umano gioca il lato che vince (impostato dall'ESP32); se dopo il carico tocca al motore (difensore) la UI manda `GO` |
| `EX_LOAD`   | `0x58` 'X' | 1 byte: indice esercizio (0..49) | carica la posizione dell'esercizio: `ACK`. L'umano gioca il lato che risolve (impostato dall'ESP32); se dopo il carico tocca al motore (difensore) la UI manda `GO`. L'indice finisce in `endActive`: `UNDO` e resync ricaricano da qui. `END_LOAD` resta valido (compatibilit\u00e0) |
| `960_LOAD`  | `0x39` '9' | 8 byte: tipo pezzo (2..6) della traversa bianca a1..h1 | carica una posizione Chess960 (la nera è la specchiata a8..h8): `ACK` se il layout è valido (un re strettamente fra le due torri, una donna, due torri, due cavalli, due alfieri su colori opposti), altrimenti `ILLEGAL` (gli 8 byte vengono comunque consumati). Se dopo il carico tocca al motore (umano nero) l'ESP32 apre con `BEST_MOVE` |
| `CUSTOM_LOAD` | `0x57` 'W' | 64 byte: posizione completa a8..h1 (byte pezzo `MAKE_PIECE`, 0 = vuota) + 1 byte: lato al tratto (0/1) | carica una posizione creata nell'editor del C64: `ACK` se valida (esattamente un re per lato, re del lato non di turno non in presa), altrimenti `ERR_KINGS` / `ERR_CHECK` (i 65 byte vengono comunque consumati). Diritti di arrocco solo se re e torri sono nelle case di casa standard. La posizione resta nella RAM dell'ESP32: `UNDO` e resync la ricaricano finché `NEW_GAME`/`QUIT` non la azzerano |

### ESP32 → C64

| Codice | Nome | Payload | Significato |
|---|---|---|---|
| `0x00` | `ILLEGAL`   | — | mossa rifiutata |
| `0x01` | `ACK`       | — | conferma (`NEW_GAME`/`SET_*`/`UNDO`/`QUIT`) |
| `0x02` | `BEST_MOVE` | mossa lo, mossa hi, score lo, score hi, depth (u8), flags (u8) | risposta del computer |
| `0x03` | `GAME_OVER` | reason (u8), winner (u8) | fine partita |
| `0x04` | `HIST`      | n lo, n hi, poi n mosse (lo, hi) | storico completo della partita |
| `0x05` | `MOVED`     | flags (u8) | mossa dell'umano accettata; flag = scacco dato + patte reclamabili. Inviato subito dopo `MOVE`, prima del think; segue `BEST_MOVE` o `GAME_OVER`. Nel replay delle famose il payload è flags + mossa lo + mossa hi |
| `0x06` | `ERR_KINGS` | — | `CUSTOM_LOAD` rifiutata: re mancanti o duplicati |
| `0x07` | `ERR_CHECK` | — | `CUSTOM_LOAD` rifiutata: il re del lato non di turno è in presa (posizione illegale) |

### Codifica mossa (16 bit, identica su entrambi i lati)

```
bit 0..6   from (0x88)
bit 7..13  to   (0x88)
bit 14..15 promozione: 0=N, 1=B, 2=R, 3=Q
```

- `MOVE_NONE = 0xFFFF`.
- La promozione a cavallo ha indice 0: usare `is_promo()` (pedone che arriva
  sull'ultima traversa), **mai** `M_PROMO(m) != 0`.
- Sull'ESP32 il byte lo è `m & 0xFF`, il byte hi è `(m >> 8) & 0xFF`.

### Arrocco Chess960 (regole FIDE 960, arrocco completo)

- La codifica della mossa è **re -> casa della propria torre** (cattura del
  proprio pezzo, mai ambigua: un re non può catturare una torre avversaria
  con questa forma). È quella che produce naturalmente la UI joystick
  (selezioni il re, poi la torre).
- Resta accettata la codifica standard **re ±2** (e1g1/e1c1): serve per il
  replay delle partite famose (le mosse archiviate usano quella forma);
  `castle_normalize()` sul lato ESP32 converte comunque la forma ±2 in
  re-prende-torre prima di cercarla tra le legali.
- Legalità (`castle_ok`): diritti dell'ala, percorso del re libero (salvo la
  casa della torre), percorso della torre libero (salvo la casa del re), re
  non sotto scacco né attraversamento/arrivo battuti, calcolati con re E
  torre rimossi dalla board (la torre può attraversare case battute).
- Il re finisce su g/c, la torre su f/d, come nello standard.
- `UNDO` durante una partita 960 ricarica la posizione iniziale 960 (non la
  standard); il layout resta su entrambi i lati finché `NEW_GAME`, `QUIT`
  o `FAME_LOAD` non lo azzerano.

### Flags di `BEST_MOVE` e `MOVED`

| Bit | Nome | Significato |
|---|---|---|
| 0 | `F_CHECK` | `BEST_MOVE`: l'umano è sotto scacco dopo la risposta del computer. `MOVED`: la mossa dell'umano dà scacco |
| 1 | `F_GAMEOVER` | solo `BEST_MOVE`: subito dopo segue un messaggio `GAME_OVER` |
| 2 | `F_DRAW50` | 50 halfmove senza pedoni/catture: patta **reclamabile**, la partita continua |
| 3 | `F_DRAWREP` | posizione ripetuta 3 volte: la partita finisce con `GAME_OVER` reason 4 (il flag arriva solo transitorio, insieme al `GAME_OVER`) |

### `GAME_OVER`

Chiudono la partita le patte **automatiche**; `reason`: 0 lista semimosse
esaurita (replay delle famose: risultato storico, non un matto), 1 matto,
2 stallo, 3 limite di tempo (300 halfmove = 150 mosse), 4 ripetizione
tripla, 5 materiale
insufficiente. La patta reclamabile (50 halfmove) NON chiude la partita:
arriva come flag `F_DRAW50` e la UI la mostra come avviso. Un matto in
corso prevale sulle patte automatiche (75 halfmove e ripetizione): se la
ricerca vede un matto nel proprio orizzonte (mate in 1, oppure matto
fino a 5 mosse rilevato da una ricerca dedicata cieca alle patte
automatiche), la partita continua finché il matto non viene dato. Lo
stesso vale con un vantaggio materiale netto (un pezzo o più) senza
posizione ripetuta: i finali tecnici hanno matti oltre qualunque
orizzonte di ricerca, quindi l'attacco continua finché o atterra il
matto o la tripla ripetizione (che resta il terminatore) chiude la
partita. Nella ricerca cieca la ripetizione vale 0 anche per chi vince:
senza, il lato in vantaggio spazza avanti e indietro e la partita muore
sulla tripla a metà manovra.
`winner`: 0 bianco, 1 nero, `0xFF` = patta.

## Replay delle partite famose

Le 30 partite sono archiviate in flash sull'ESP32 (`esp32/famous_games.h`,
generate e validate da `tools/pgn2moves.c`, una per volta:

1. il C64 manda `FAME_LOAD` + indice: l'ESP32 riparte dalla posizione
   iniziale e risponde `ACK` + n lo + n hi;
2. il C64 manda `FAME_NEXT` solo su richiesta dell'utente: joystick destra
   (o CRSR) = una semimossa avanti, sinistra = una indietro (l'ESP32
   ricarica la partita con `FAME_LOAD` e riapplica le semimosse precedenti
   in silenzio); l'ESP32 risponde `MOVED` + flags + mossa lo/hi, così il
   C64 disegna solo le case toccate e calcola la SAN locale. Nel rewind il
   C64 ridisegna solo le case toccate dalla semimossa ritratta. Il nome
   della partita è mostrato sotto il titolo su due righe (13 caratteri per
   riga, spezzato su `-`/spazio quando possibile);
3. dopo l'ultima semimossa un ulteriore "avanti" chiude con
   `GAME_OVER` reason 0 e il risultato storico. La UI esce dal replay verso
   il menu con `QUIT`.

## Finali

Le posizioni dei finali sono in flash su entrambi i lati (`esp32/endgames.h`
e `c64/endgames.h`, generate e validate da `tools/endgames2h.c` da
`tools/endgames.txt`):

1. il C64 manda `END_LOAD` + indice: l'ESP32 carica la posizione (board,
   lato di tratto, chiave zobrist, storico azzerato) e risponde `ACK`;
2. se il difensore (motore) è al tratto, il C64 manda `GO` e consuma la
   `BEST_MOVE`;
3. da qui la partita segue il flusso normale (`MOVE`/`UNDO`/resync).

`UNDO` in un finale riparte dalla posizione del finale (non da quella di
partenza): l'indice del finale attivo vive su entrambi i lati e viene
azzerato da `NEW_GAME`, `QUIT` e `FAME_LOAD`.

## Posizioni custom (editor del C64)

Il menu CUSTOM del C64 apre un editor 8x8 (fire cicla il pezzo, C pulisce
la casa, T cambia il lato al tratto, S avvia contro l'AI, A avvia AI vs AI):

1. il C64 manda `CUSTOM_LOAD` + 64 byte di board (a8..h1, byte pezzo
   `MAKE_PIECE`, 0 = vuota) + lato al tratto: l'ESP32 convalida (esattamente
   un re per lato, re del lato non di turno non in presa) e installa la
   partita, poi risponde `ACK`, `ERR_KINGS` o `ERR_CHECK`;
2. se l'avvio e' "contro l'AI" il C64 manda `SET_COLOR` (lato scelto
   nell'editor), `SET_LEVEL` e, se tocca al motore, `GO`; se l'avvio e'
   "AI vs AI" manda `SET_COLOR 2` e poi alterna `SET_LEVEL` (livello del
   lato al tratto) + `GO` fino alla fine partita o a Q;
3. da qui la partita segue il flusso normale (`MOVE`/`UNDO`/resync).

La posizione di partenza custom vive nella RAM dell'ESP32 (`customBoard`):
`UNDO` e resync la ricaricano (la memoria dell'ESP32 tiene quello che il
C64 non puo'). Viene azzerata da `NEW_GAME` e `QUIT`.

## AI vs AI sugli scacchi 960

Nel menu SCACCHI 960 la scelta del colore ha la terza voce "AI VS AI":

1. il C64 manda `SET_COLOR 2`, `SET_LEVEL` (livello AI1), `960_LOAD` +
   8 byte del layout generato dal menu; nessun `NEW_GAME` dopo il
   `960_LOAD` (ripartirebbe dallo standard: `load_960` azzera già lato,
   halfmove e storico e imposta i diritti di arrocco sulle case del
   layout);
2. da qui il flusso è identico all'AI vs AI standard: `SET_LEVEL`
   (livello del lato al tratto) + `GO` alternati fino alla fine partita
   o a Q.

## Esercizi

I 50 esercizi (mati in 1/2 e tecniche su finali) sono in flash su entrambi
i lati (`esp32/exercises.h` e `c64/exercises.h`, generati e validati da
`tools/exercises2h.c` da `tools/exercises.txt`):

1. il C64 manda `EX_LOAD` + indice: l'ESP32 carica la posizione (board,
   lato di tratto, chiave zobrist, storico azzerato, nessun arrocco/en
   passant) e risponde `ACK`;
2. se il difensore (motore) \u00e8 al tratto, il C64 manda `GO` e consuma la
   `BEST_MOVE`;
3. da qui la partita segue il flusso normale (`MOVE`/`UNDO`/resync).

Sul C64 l'obiettivo dell'esercizio \u00e8 mostrato sul `MSG_ROW` durante
l'inserimento della mossa; con `v` la soluzione viene mostrata sul
`PROMPT_ROW`/`MSG_ROW` (solo per i mati: negli esercizi tecnici non esiste
una linea fissa). `UNDO` riparte dalla posizione dell'esercizio: l'indice
attivo vive su entrambi i lati e viene azzerato da `NEW_GAME`, `QUIT` e
`FAME_LOAD`.

## Flusso di una partita

1. Il C64 manda `SET_COLOR`, `SET_LEVEL`, `NEW_GAME` (ognuno con `ACK`).
2. In modalità **AI vs AI** (`SET_COLOR 2`) il C64 guida i due motori:
   prima di ogni semimossa manda `SET_LEVEL` (livello di chi ha il tratto)
   e `GO`, e consuma la `BEST_MOVE`, finché `GAME_OVER` o Q.
4. Se l'umano è **nero**, l'ESP32 risponde subito con `BEST_MOVE` (il computer
   bianco apre); altrimenti tocca all'umano.
5. Ad ogni `MOVE` dell'umano l'ESP32 risponde:
   - `ILLEGAL` → l'umano ripete;
   - `MOVED` (scacco dato e/o patta reclamabile) subito dopo l'accettazione,
     poi `GAME_OVER` (l'umano ha chiuso la partita: matto/stallo/patta) o
     `BEST_MOVE` → mossa del computer (ed eventuale `GAME_OVER` in coda).

## Resync dopo un errore di collegamento

Ogni byte C64→ESP32 è confermato dall'ESP32 (abbassa D7 quando l'ISR ha
catturato il byte): `comm_tx_byte` attende l'ack e ritorna errore se non
arriva. Alla prima anomalia (tx fallito, risposta ignota, timeout) la UI:

1. svuota il collegamento (`drain_link`: consuma i byte in volo finché non
   arriva silenzio);
2. reinvia `SET_COLOR` e `SET_LEVEL` (copre anche un reboot dell'ESP32);
3. manda `GET_HIST` e ricostruisce board locale e storico dalla risposta
   `HIST` (lo stato vero è sempre quello dell'ESP32);
4. se dopo il resync tocca al computer, manda `GO` e ne consuma la risposta.

La partita così non si perde: dopo un errore si continua dalla posizione
vera invece di ricominciare o di uscire in silenzio a BASIC.
