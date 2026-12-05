/*
 * esp32.ino - motore scacchi su ESP32 per la cartuccia c64esp32cart.
 *
 * L'ESP32 e' il SOLO arbitro: tiene lo stato vero della partita (board,
 * zobrist, storico, valutazione) e decide la legalita' delle mosse.
 * Il C64 fa solo da UI e dialoga con questo firmware via protocollo (vedi
 * docs/PROTOCOL.md e esp43chess/AGENTS.md §4).
 *
 * Trasporto predefinito: Serial 115200 (per test da terminale/Python).
 * Con -DUSE_C64_BUS si usa il bus della cartuccia ($DE00/$DF00 + NMI).
 */

#include <Arduino.h>
#include <esp_system.h>       /* esp_reset_reason(): diagnosi riavvii */

extern "C" {
#include "chess.h"
#include "famous_games.h"
#include "endgames.h"
#include "exercises.h"
}

#include "protocol.h"
#if defined(USE_C64_BUS)
#include "chessui_prg.h"     /* generato da `make cart` in c64/ (committato) */
#endif

/* Debug su seriale: SOLO in modalita' BUS (in seriale la Serial e' il
 * trasporto del protocollo, non va sporcata con testo). */
#if defined(USE_C64_BUS)
#define DBG(...) Serial.printf(__VA_ARGS__)
#else
#define DBG(...) do{}while(0)
#endif

/* ================================================================== */
/* Trasporto verso il C64                                              */
/* ================================================================== */

#if defined(USE_C64_BUS)

/* Pin della cartuccia (da c64esp32cart/c64esp32Cart.ino) */
static const uint8_t busD[8] = { 4, 33, 14, 27, 13, 22, 17, 26 }; /* D0..D7 */
#define oC64NMI 32
#define sclk    25
#define pload   16
#define sdata   34
#define C64IO1  35
#define C64IO2  36
#define oC64RST 21   /* /RESET del C64 (via 74LS14, non invertente: HIGH = run) */
#define CLED    2    /* /EXROM: LOW = EXROM alto = EPROM $8000 non mappata */
#define resetSwitch 15

static volatile bool dataFromC64 = false;
static volatile byte ch = 0;
static volatile bool io2 = false;
static volatile bool nmiArm = false;   /* abilita l'ack solo dopo l'annuncio /NMI */

/* Il C64 scrive su $DE00 (I/O1): abbassa D7 (flow control) e cattura il byte
 * dal 74HC597 (shift register). */
static void IRAM_ATTR isr_io1() {
  digitalWrite(busD[7], LOW);          /* non pronto per il prossimo byte */
  ch = 0;
  digitalWrite(pload, HIGH);           /* stop load, enable shift */
  ch = shiftIn(sdata, sclk, MSBFIRST);
  dataFromC64 = true;
  digitalWrite(pload, LOW);
}

/* Il C64 legge $DF00 (I/O2): segnala che il byte inviato e' stato letto.
 * Vale solo quando l'ESP32 ha annunciato un byte con /NMI: le letture di
 * polling di $DF00 nel ciclo di tx del C64 generano lo stesso fronte su
 * /I/O2 e non devono fare da ack (H3 in docs/BUGS.md). */
static void IRAM_ATTR isr_io2() {
  if (nmiArm) io2 = true;
}

static void outByte(byte c) {
  for (int i = 0; i < 8; i++) gpio_set_level((gpio_num_t)busD[i], (c >> i) & 1);
}

/* ESP32 -> C64: byte su D0..D7 + impulso su /NMI, poi attesa della lettura.
 * Se l'ack non arriva, il byte NON va abbandonato: resterebbe un buco nello
 * stream e il C64 si desincronizzerebbe (sintomo: LINK ERROR dopo ~20 mosse).
 * Il byte resta sul bus e se il C64 non ha letto $DF00 (nessun ack) si puo'
 * ripetere l'impulso /NMI senza rischio di doppia consegna: se il C64 avesse
 * letto, l'ack sarebbe arrivato. Ritorna true se consegnato. */
static bool busSendByte(byte b) {
  outByte(b);
  for (uint8_t attempt = 0; attempt < 5; attempt++) {
    io2 = false;
    nmiArm = true;        /* solo le letture successive all'annuncio contano */
    digitalWrite(oC64NMI, HIGH);
    delayMicroseconds(150);
    digitalWrite(oC64NMI, LOW);
    uint32_t t0 = micros();
    while (!io2) {
      if (micros() - t0 > 20000) break;  /* timeout 20 ms per tentativo */
      delayMicroseconds(10);
    }
    nmiArm = false;
    if (io2) {
      delayMicroseconds(100); /* margine: l'handler NMI completa la copia */
      io2 = false;
      return true;
    }
  }
  io2 = false;
  return false;
}

/* C64 -> ESP32: alza D7 (pronto) e attende che l'ISR catturi un byte.
 * Ritorna il byte, oppure -1 su timeout. */
static int busReadByte(uint32_t timeoutMs) {
  gpio_set_level((gpio_num_t)busD[7], HIGH);   /* pronto a ricevere */
  uint32_t t0 = millis();
  while (!dataFromC64) {
    if (timeoutMs && millis() - t0 > timeoutMs) {
      gpio_set_level((gpio_num_t)busD[7], LOW);
      return -1;
    }
    delayMicroseconds(2);
  }
  gpio_set_level((gpio_num_t)busD[7], LOW);
  dataFromC64 = false;
  return (int)ch;
}

static void linkSetup() {
  Serial.begin(115200);                 /* solo debug in modalita' BUS */
  for (int i = 0; i < 8; i++) { pinMode(busD[i], OUTPUT); gpio_set_level((gpio_num_t)busD[i], 0); }
  pinMode(oC64NMI, OUTPUT); digitalWrite(oC64NMI, LOW);
  pinMode(sclk, OUTPUT);     digitalWrite(sclk, LOW);
  pinMode(pload, OUTPUT);    digitalWrite(pload, LOW);
  pinMode(sdata, INPUT);
  pinMode(C64IO1, INPUT);
  pinMode(C64IO2, INPUT);
  attachInterrupt(C64IO1, isr_io1, RISING);
  attachInterrupt(C64IO2, isr_io2, FALLING);

  /* Boot del C64: /RESET tenuto BASSO dal primo istante e rilasciato solo
   * quando tutto e' pronto. /EXROM basso (CLED HIGH) = EPROM $8000 mappata ->
   * il C64 boota nello stub (CBM80) che chiede il download della UI; /RESET
   * alto = C64 in run. Se il C64 restasse libero mentre l'ESP32 e' ancora in
   * boot (pin in alta impedenza) partirebbe con il bus in uno stato qualunque
   * e booterebbe due volte: cosi' parte una volta sola, a bus pronto.
   * Con UI_FROM_SD (prova: UI caricata da SD2IEC con LOAD/RUN, niente stub)
   * l'EPROM resta SEMPRE fuori mappa e il C64 boota il BASIC: il gioco si
   * carica da disco e parla con l'ESP32 via $DE00/$DF00+NMI, che non
   * dipendono da /EXROM. */
  pinMode(oC64RST, OUTPUT);  digitalWrite(oC64RST, LOW);   /* reset tenuto */
  pinMode(CLED, OUTPUT);
#if defined(UI_FROM_SD)
  digitalWrite(CLED, LOW);     /* EPROM fuori mappa: C64 in BASIC */
#else
  digitalWrite(CLED, HIGH);     /* EPROM mappata */
#endif
  pinMode(resetSwitch, INPUT_PULLUP);
  delay(250);
  digitalWrite(oC64RST, HIGH);                             /* run */

  gpio_set_level((gpio_num_t)busD[7], HIGH);   /* pronto */
  Serial.println("[chess] linkSetup ok");
}
static int  linkReadByte(uint32_t timeoutMs) { return busReadByte(timeoutMs); }
static void linkWriteByte(byte b) {
  if (!busSendByte(b))
    DBG("[chess] TX: byte 0x%02X perso (nessun ack dopo 5 impulsi)\n", b);
}

/* Pulsante di reset della cartuccia (net iRST -> GPIO15, non cablato al
 * /RESET del C64): lo gestisce il firmware. Lettura in POLLING, mai in
 * interrupt (GPIO15 e' pin di strapping MTDO: nel firmware c64esp32cart
 * gli interrupt causavano riavvii casuali). Il riavvio richiede una
 * pressione CONTINUA di BTN_HOLD_MS: la linea e' lunga e col solo pull-up
 * interno un disturbo che scattasse subito resettarebbe il gioco. Alla
 * conferma: C64 tenuto in reset e ESP32 riavviato; al riavvio linkSetup()
 * rimappa l'EPROM, ripulsa il reset e il C64 riparte dallo stub. */
#define BTN_HOLD_MS 300
static void pollResetButton(void) {
  static uint32_t lowAt = 0;
  static bool lowSeen = false;

  if (digitalRead(resetSwitch) != LOW) { lowSeen = false; return; }
  if (!lowSeen) { lowSeen = true; lowAt = millis(); return; }
  if (millis() - lowAt < BTN_HOLD_MS) return;

  DBG("[chess] pulsante cartuccia: reset C64+ESP32\n");
  Serial.flush();
  digitalWrite(oC64RST, LOW);            /* C64 in reset finche' l'ESP32 */
  delay(50);                             /* si riavvia */
  ESP.restart();
}

/* ================================================================== */
/* Loader della UI (boot da cartuccia)                                 */
/* ================================================================== */

/* La cartuccia porta una EEPROM 8K con lo stub (c64/cartstub.s): /GAME alto
 * fisso, /EXROM pilotato da CLED (HIGH = EPROM mappata a $8000). Al reset il
 * C64 boota nello stub (firma CBM80), che richiede il download e consuma i
 * byte in lockstep: ogni byte viaggia con bit 7 = 1 (che e' anche il flag
 * "pronto" del polling D7 dello stub) e viene ackato con una scrittura su
 * $DE00. Niente NMI in questa fase: il comando LOADER_REQ arriva come un
 * comando qualsiasi e qui lo intercettiamo prima del dispatch. */
#define LOADER_REQ   0xAA
#define LOADER_ACK   0xA5
#define LOADER_DONE  0xAB
#define LOADER_GOACK 0xAC
#define LOADER_GO    0xDA

/* Un byte (bit 7 gia' a 1) + attesa dell'ack su $DE00. L'ISR io1 ha gia'
 * abbassato D7: il polling dello stub si blocca finche' il prossimo byte non
 * e' sul bus. Timeout per non morire nel silenzio (log e proseguo: il C64
 * rimane su CARICAMENTO e si puo' resettare). Usato per LOADER_ACK (byte
 * intero letto dallo stub col test bit 7) e per i nibble del payload. */
static void loaderPutRaw(byte b) {
  outByte(b | 0x80);
  uint32_t t0 = millis();
  unsigned spin = 0;
  while (!dataFromC64) {
    if (millis() - t0 > 5000) {
      DBG("[chess] loader: ack perso su byte 0x%02X\n", (int)b);
      return;
    }
    if (++spin >= 256) { spin = 0; yield(); }
    delayMicroseconds(2);
  }
  dataFromC64 = false;
}

/* Header e payload viaggiano come DUE nibble per byte, ciascuno con bit 7 =
 * 1: il bit 7 e' solo il flag "pronto" del polling D7 dello stub e non puo'
 * anche portare dati (lo stub fa and #$0F, quindi un byte intero con bit 7
 * di dati perderebbe quel bit). Ogni nibble viene ackato. */
static void loaderPutByte(byte b) {
  loaderPutRaw(b >> 4);
  loaderPutRaw(b & 0x0F);
}

/* Serve chessui.prg allo stub: ACK (byte intero), header (dst, entry, n) +
 * payload (a nibble), poi DONE dal C64 -> rilascio /EXROM (la RAM a
 * $8000-$9FFF torna visibile) e LOADER_GO finche' lo stub non conferma
 * (GOACK o primo comando del gioco). */
static void loaderRun(void) {
  DBG("[chess] loader: richiesta dal C64 (%u byte, entry 0x%04X)\n",
      (unsigned)CHESSUI_N, (unsigned)CHESSUI_ENTRY);
  loaderPutRaw(LOADER_ACK);
  loaderPutByte(CHESSUI_DST & 0xFF);
  loaderPutByte(CHESSUI_DST >> 8);
  loaderPutByte(CHESSUI_ENTRY & 0xFF);
  loaderPutByte(CHESSUI_ENTRY >> 8);
  loaderPutByte(CHESSUI_N & 0xFF);
  loaderPutByte(CHESSUI_N >> 8);
  for (uint16_t i = 0; i < CHESSUI_N; i++) {
    loaderPutByte(pgm_read_byte(&chessuiPrg[i]));
    if ((i & 0x3FF) == 0) yield();
  }

  /* Attesa del DONE senza alzare D7: l'ultimo byte del payload e' ancora
   * sul bus e non deve sembrare un byte "pronto" per il polling dello stub. */
  outByte(0x00);
  uint32_t t0 = millis();
  unsigned spin = 0;
  while (!dataFromC64) {
    if (millis() - t0 > 5000) {
      DBG("[chess] loader: DONE mancante\n");
      return;                       /* EXROM resta mappata: reset del C64 */
    }
    if (++spin >= 256) { spin = 0; yield(); }
    delayMicroseconds(2);
  }
  dataFromC64 = false;

  digitalWrite(CLED, LOW);          /* /EXROM alto: EPROM fuori mappa */
  delay(10);
  for (uint8_t i = 0; i < 50; i++) {
    outByte(LOADER_GO);
    uint32_t g0 = millis();
    while (millis() - g0 < 20) {
      if (dataFromC64) {            /* GOACK o primo comando del gioco */
        dataFromC64 = false;
        DBG("[chess] loader: UI consegnata\n");
        return;
      }
      delayMicroseconds(10);
    }
  }
  /* Nessun GOACK in ~1 s: il C64 e' fermo o resettato. Rimappo l'EPROM cosi'
   * un reset del C64 riparte dallo stub e ritenta il boot da cartuccia
   * (sicuro: il loop esce anche su qualunque scrittura del C64, quindi se
   * il gioco fosse vivo non si arriverebbe qui). */
  digitalWrite(CLED, HIGH);         /* /EXROM basso: EPROM di nuovo mappata */
  DBG("[chess] loader: nessun GOACK, EPROM rimappata (reset del C64 per ritentare)\n");
}

#else

/* Trasporto seriale: comodo per la prima verifica del motore. */
static void linkSetup() { Serial.begin(115200); }
static int linkReadByte(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (!Serial.available()) {
    if (timeoutMs && millis() - t0 > timeoutMs) return -1;
    delay(1);
  }
  return Serial.read();
}
static void linkWriteByte(byte b) { Serial.write(b); }

#endif /* USE_C64_BUS */

/* ================================================================== */
/* Sessione di gioco                                                   */
/* ================================================================== */

static uint8_t humanColor = 0;      /* WHITE */
static uint8_t level      = 1;      /* LEVEL_MEDIUM */

static u16 moveList[MAXMOVES];      /* buffer per legal_moves() */
static u16 gameHist[400];           /* mosse giocate (per UNDO) */
static u16 gameHistN = 0;

/* Indice del finale in corso (0xFF = partita normale). Serve a UNDO e al
 * resync: ricominciare dal nuovo_game() butterebbe la posizione del
 * finale; ricaricando endActive le due parti restano allineate.
 * Dichiarato qui (non fra i gestori, come in V17) perche' handleNewGame()
 * lo azzera prima di load_endgame(). */
static uint8_t endActive = 0xFF;

/* Chess960: traversa bianca di partenza (tipi 2..6, a1..h1) e flag "una
 * posizione 960 e' in corso" (serve a UNDO, che ricarica la posizione
 * iniziale 960 invece del nuovo_game standard). */
static uint8_t pos960[8];
static uint8_t has960 = 0;

/* Posizione custom (editor pezzi del C64): la board di partenza resta in
 * RAM dell'ESP32 finche' NEW_GAME/QUIT non la azzerano, cosi' UNDO e resync
 * la ricaricano (la memoria dell'ESP32 tiene quello che il C64 non puo'). */
static uint8_t customBoard[64];
static uint8_t customSide = 0;
static uint8_t hasCustom = 0;

static uint8_t levelDepth(uint8_t lv) {
  switch (lv) {
    case LEVEL_EASY:   return 2;
    case LEVEL_MEDIUM: return 4;
    case LEVEL_HARD:   return 6;
    default:           return 8;    /* LEVEL_EXPERT */
  }
}

static uint8_t levelSeconds(uint8_t lv) {
  switch (lv) {
    case LEVEL_EASY:   return 0;
    case LEVEL_MEDIUM: return 1;
    case LEVEL_HARD:   return 3;
    default:           return 6;
  }
}

static uint8_t gameOverReason(void) {
  return gameOverReasonM(0);
}

/* ricerca CIECA alle patte automatiche (blindDraws): oltre 100 halfmove
 * la ricerca normale restituisce 0 in ogni nodo e non puo' mai "vedere"
 * un matto. depth 10 = matto fino a 5 mosse; niente deadline (il probe
 * erediterebbe il limite di livello e verrebbe troncato prima di vedere
 * il matto) e nodeLimit 4M per limitare il caso peggiore; gira solo
 * quando le patte automatiche stanno per chiudere la partita. Il taglio
 * ripetizione resta attivo (vedi search in chess.c): chi vince evita le
 * ripetizioni e progredisce verso il matto invece di spazzare. Ritorna
 * la mossa (o MOVE_NONE) e in *outScore il punteggio cieco. */
static u16 blind_think(s16 *outScore) {
  u16 m;
  u8 svSec = thinkSeconds;
  blindDraws = 1;
  thinkSeconds = 0;
  m = think(10, 4000000, outScore);
  thinkSeconds = svSec;
  blindDraws = 0;
  return m;
}

/* Vantaggio che giustifica di continuare a giocare quando le patte
 * automatiche sono pendenti: un pezzo pieno o piu'. I finali tecnici
 * hanno matti a 20-30 ply (fuori portata a qualunque profondita'
 * conveniente: vedi bench KRK), quindi l'attacco non si puo' lasciare
 * all'orizzonte della ricerca cieca: un vantaggio materiale netto sta
 * producendo una vittoria, non una patta morta. La tripla ripetizione
 * resta il terminatore quando il "vantaggio" non produce progressi. */
#define BLIND_WIN_CP 300

/* Le patte AUTOMATICHE (ripetizione tripla; limite di tempo senza
 * progressi) chiudono quando i 150 halfmove della regola dei 75 mosse
 * FIDE sono DOPPIATI: un attacco di matto con sacrificio ha valutazione
 * negativa e matto oltre l'orizzonte della ricerca cieca, quindi senza
 * il rinvio la partita chiudeva con "75 MOSSE" a meta' manovra (bug
 * visto in AI vs AI). La tripla ripetizione chiude comunque presto le
 * posizioni morte: il difensore la forza subito. */
#define AUTO_DRAW_HM 300

/* mateInHorizon: un matto e' nel proprio orizzonte (|score| >=
 * EVAL_MATE-200, in entrambe le direzioni). Le patte AUTOMATICHE
 * (ripetizione tripla, limite di tempo ad AUTO_DRAW_HM) non chiudono in
 * quel caso: un attacco
 * di matto in corso arriva fino al matto ("SCACCO MATTO") invece di finire
 * con "75 MOSSE PATTA" a meta' manovra. Chiudono comunque la partita
 * matto/stallo/materiale insufficiente; le patte RECLAMABILI (50 halfmove)
 * restano una segnalazione (F_DRAW50). Con mateInHorizon = 0 il verdetto
 * cieco (matto in vista E vantaggio netto) viene calcolato qui con una
 * sola ricerca. */
static uint8_t gameOverReasonM(uint8_t mateInHorizon) {
  if (!has_legal_moves())
    return in_check() ? OVER_MATE : OVER_STALEMATE;
  if (halfmove >= AUTO_DRAW_HM || repetition_count() >= 2) {
    if (!mateInHorizon) {
      s16 bs = 0;
      u16 bm = blind_think(&bs);
      mateInHorizon = (uint8_t)(bm != MOVE_NONE &&
                       (bs >= (s16)(EVAL_MATE - 200) ||
                        bs <= (s16)(-(EVAL_MATE - 200))));
      if (!mateInHorizon && repetition_count() < 2 &&
          (bs >= (s16)BLIND_WIN_CP || bs <= (s16)-BLIND_WIN_CP))
        return 0;              /* vantaggio netto: l'attacco continua */
    }
    if (mateInHorizon || mate_in_one()) return 0;
    if (halfmove >= AUTO_DRAW_HM) return OVER_50MOVE;  /* limite di tempo */
    return OVER_REPETITION;                        /* 3a volta: patta */
  }
  if (insufficient_material()) return OVER_MATERIAL;
  return 0;
}

/* Patte reclamabili: solo segnalazione, la partita continua (la ripetizione
 * tripla chiude in gameOverReason, quindi F_DRAWREP resta per gli stati
 * transitori: arriva solo insieme a un GAME_OVER). */
static uint8_t drawFlags(void) {
  uint8_t f = 0;
  if (halfmove >= 100)          f |= F_DRAW50;
  if (repetition_count() >= 2) f |= F_DRAWREP;
  return f;
}

static uint8_t winnerOf(uint8_t reason) {
  return (reason == OVER_MATE) ? (uint8_t)(side ^ 1) : WINNER_DRAW;
}

/* Cerca la mossa umana tra quelle legali (l'ESP32 decide la legalita'). */
static u16 engineFindLegalMove(u16 m) {
  u8 n = legal_moves(moveList);
  for (u8 i = 0; i < n; i++)
    if (moveList[i] == m) return m;
  return MOVE_NONE;
}

static void recordMove(u16 m) {
  if (gameHistN < 400) gameHist[gameHistN++] = m;
}

static void sendGameOver(uint8_t over) {
  linkWriteByte(RSP_GAME_OVER);
  linkWriteByte(over);
  linkWriteByte(winnerOf(over));
}

/* Storico completo: serve alla UI per ricostruire la board locale dopo un
 * errore di collegamento (resync) senza buttare la partita. */
static void sendHist(void) {
  linkWriteByte(RSP_HIST);
  linkWriteByte((uint8_t)(gameHistN & 0xFF));
  linkWriteByte((uint8_t)((gameHistN >> 8) & 0xFF));
  for (u16 i = 0; i < gameHistN; i++) {
    linkWriteByte((uint8_t)(gameHist[i] & 0xFF));
    linkWriteByte((uint8_t)((gameHist[i] >> 8) & 0xFF));
  }
}

/* Pensa, applica e invia la mossa del computer (BEST_MOVE + eventuale
 * GAME_OVER in coda). */
static void sendBestMove(void) {
  s16 score;
  quiesceMax   = 4;
  thinkSeconds = levelSeconds(level);

  /* Dalle 100 halfmove la ricerca normale e' muta (tutto valuta 0:
   * `halfmove >= 100 -> return 0` in search) e giocherebbe mosse
   * neutrali, sprecando il vantaggio e spaziando fino alla tripla. Da
   * quella soglia la scelta della mossa passa alla ricerca cieca
   * (depth 10, senza deadline, ripetizioni a punteggio 0): chi vince
   * progredisce verso il matto, chi perde cerca la tripla. La CHIUSURA
   * della partita resta regolata da AUTO_DRAW_HM/tripla (v.
   * gameOverReasonM):
   * - matto nell'orizzonte (per chi muove o contro): GIOCA la sua mossa,
   *   cosi' il matto atterra davvero;
   * - vantaggio netto senza tripla: continua a giocare (i finali tecnici
   *   hanno matti oltre qualunque orizzonte; la tripla chiude se il
   *   "vantaggio" non produce progressi);
   * - altrimenti la patta automatica chiude la partita (come il controllo
   *   a inizio turno di CHESS 2026). */
  if (halfmove >= 100 || repetition_count() >= 2) {
    s16 bs = 0;
    u16 bb = blind_think(&bs);
    u8 mateSeen, winning;
    DBG("BEST: patte pendenti, blind think=0x%04X score=%d\n",
        (unsigned)bb, (int)bs);
    mateSeen = (uint8_t)(bb != MOVE_NONE &&
                 (bs >= (s16)(EVAL_MATE - 200) ||
                  bs <= (s16)(-(EVAL_MATE - 200))));
    winning  = (uint8_t)(bb != MOVE_NONE && repetition_count() < 2 &&
                 (bs >= (s16)BLIND_WIN_CP || bs <= (s16)-BLIND_WIN_CP));
    if (!mateSeen && !winning) {
      /* Niente matto nell'orizzonte ne' vantaggio netto: patta automatica
       * (limite di tempo o tripla gia' pendenti). La ricerca cieca avrebbe
       * visto sia un matto in 1 sia qualunque matto entro 5 mosse:
       * chiudere qui non puo' tagliare un attacco in corso. */
      sendGameOver((halfmove >= AUTO_DRAW_HM) ? OVER_50MOVE : OVER_REPETITION);
      return;
    }
    commit_move(bb);
    recordMove(bb);
    uint8_t bflags = 0;
    if (in_check()) bflags |= F_CHECK;
    uint8_t bover = gameOverReasonM(1);
    if (bover) bflags |= F_GAMEOVER;
    bflags |= drawFlags();
    linkWriteByte(RSP_BEST_MOVE);
    linkWriteByte((uint8_t)(bb & 0xFF));
    linkWriteByte((uint8_t)((bb >> 8) & 0xFF));
    linkWriteByte((uint8_t)((u16)bs & 0xFF));
    linkWriteByte((uint8_t)(((u16)bs >> 8) & 0xFF));
    linkWriteByte(thinkDepth);
    linkWriteByte(bflags);
    if (bover) sendGameOver(bover);
    return;
  }

  DBG("BEST: think(depth=%d, sec=%d)...\n", levelDepth(level), thinkSeconds);

  u16 best = think(levelDepth(level), 0, &score);
  DBG("BEST: think done, best=0x%04X score=%d\n", (unsigned)best, (int)score);
  if (best == MOVE_NONE) {           /* non dovrebbe accadere qui */
    sendGameOver(gameOverReason());
    return;
  }

  commit_move(best);
  recordMove(best);

  uint8_t flags = 0;
  if (in_check()) flags |= F_CHECK;  /* l'umano e' sotto scacco */
  /* matto visto dalla ricerca (in arrivo, per chi muoveva o contro di
   * lui): le patte automatiche non chiudono, il matto deve atterrare */
  uint8_t mateSeen = (uint8_t)(score >= (s16)(EVAL_MATE - 200) ||
                               score <= (s16)(-(EVAL_MATE - 200)));
  uint8_t over = gameOverReasonM(mateSeen);
  if (over) flags |= F_GAMEOVER;
  flags |= drawFlags();

  linkWriteByte(RSP_BEST_MOVE);
  linkWriteByte((uint8_t)(best & 0xFF));
  linkWriteByte((uint8_t)((best >> 8) & 0xFF));
  linkWriteByte((uint8_t)((u16)score & 0xFF));
  linkWriteByte((uint8_t)(((u16)score >> 8) & 0xFF));
  linkWriteByte(thinkDepth);
  linkWriteByte(flags);

  if (over) sendGameOver(over);
}

/* ---- gestori dei comandi ---- */

static void handleNewGame(void) {
  new_game();
  gameHistN = 0;
  endActive = 0xFF;
  has960 = 0;
  hasCustom = 0;
  linkWriteByte(RSP_ACK);
  if (humanColor == BLACK) sendBestMove();   /* il computer (bianco) apre */
}

static void handleSetColor(void) {
  int c = linkReadByte(2000);
  /* 2 = nessun lato umano (AI vs AI): handleGo muove sempre per chi ha
   * il tratto, il C64 guida i due motori alternando SET_LEVEL + GO. */
  if (c >= 0) humanColor = (c == 2) ? 0xFF : (uint8_t)(c & 1);
  linkWriteByte(RSP_ACK);
}

static void handleSetLevel(void) {
  int l = linkReadByte(2000);
  if (l >= 0) level = (uint8_t)(l & 3);
  linkWriteByte(RSP_ACK);
}

static void handleMove(void) {
  DBG("MOVE: leggo lo/hi\n");
  int lo = linkReadByte(2000);
  int hi = linkReadByte(2000);
  DBG("MOVE: lo=%d hi=%d\n", lo, hi);
  if (lo < 0 || hi < 0) {
    /* parametro perso: senza risposta il C64 attenderebbe per sempre */
    DBG("MOVE: timeout sui byte\n");
    linkWriteByte(RSP_ILLEGAL);
    return;
  }
  u16 m = (u16)(lo | (hi << 8));
  DBG("MOVE: m=0x%04X\n", (unsigned)m);

  u16 legal = engineFindLegalMove(castle_normalize(m));
  if (legal == MOVE_NONE) {
    DBG("MOVE: ILLEGAL\n");
    linkWriteByte(RSP_ILLEGAL);
    return;
  }

  commit_move(legal);
  recordMove(legal);

  /* conferma immediata della mossa con l'eventuale scacco dato: arriva
   * PRIMA del think, cosi' la UI puo' segnalarlo senza aspettare la
   * risposta del computer (RSP_MOVED e' retrocompatibile: la vecchia UI
   * lo vede come risposta ignota ma la nuova lo gestisce) */
  uint8_t givesCheck = in_check_of((uint8_t)(side ^ 1));
  linkWriteByte(RSP_MOVED);
  linkWriteByte((uint8_t)((givesCheck ? F_CHECK : 0) | drawFlags()));

  uint8_t over = gameOverReason();
  if (over) { sendGameOver(over); return; }

  DBG("MOVE: legale, chiamo think()\n");
  sendBestMove();
  DBG("MOVE: risposta inviata\n");
}

/* ---- finali: posizioni iniziali dall'archivio in flash ---- */

/* (endActive e' dichiarato in cima, prima dei gestori dei comandi) */

/* Carica la posizione del finale idx (stessa procedura della generazione:
 * new_game come base, poi sovrascrive board/side/castle/ep e ricalcola
 * re, valutazione, chiave e storico). */
static void load_endgame(uint8_t idx) {
  u8 i, sq;

  new_game();
  for (i = 0; i < 128; i++) board[i] = 0;
  for (i = 0; i < 64; i++) {
    u8 p = endBoard[idx][i];
    if (p) board[(u8)(((7 - (i >> 3)) << 4) | (i & 7))] = p;
  }
  side = endSide[idx];
  castle = endCastle[idx];
  epSq = (endEp[idx] == 0xFF) ? (s8)-1 : (s8)endEp[idx];
  halfmove = 0;
  for (sq = 0; sq < 128; sq++) {
    if (sq & 0x88) continue;
    if (PT(board[sq]) == KING) kingSq[PC(board[sq])] = sq;
  }
  refresh_eval();
  compute_key();
  reset_history();
  gameHistN = 0;
  humanColor = endWinner[idx];   /* l'umano gioca il lato che vince */
  endActive = idx;
}

static void handleEndLoad(void) {
  int idx = linkReadByte(2000);
  if (idx < 0 || (u8)idx >= END_COUNT) {
    linkWriteByte(RSP_ILLEGAL);
    return;
  }
  load_endgame((uint8_t)idx);
  linkWriteByte(RSP_ACK);
}

/* ---- esercizi: posizioni iniziali dall'archivio in flash ---- */

/* Carica la posizione dell'esercizio idx (stessa procedura dei finali;
 * nessun diritto di arrocco e nessuna casa en passant nei 50 esercizi).
 * L'indice finisce in endActive: UNDO e resync ricaricano da qui. */
static void load_exercise(uint8_t idx) {
  u8 i, sq;

  new_game();
  for (i = 0; i < 128; i++) board[i] = 0;
  for (i = 0; i < 64; i++) {
    u8 p = exBoard[idx][i];
    if (p) board[(u8)(((7 - (i >> 3)) << 4) | (i & 7))] = p;
  }
  side = exSide[idx];
  castle = 0;
  epSq = -1;
  halfmove = 0;
  for (sq = 0; sq < 128; sq++) {
    if (sq & 0x88) continue;
    if (PT(board[sq]) == KING) kingSq[PC(board[sq])] = sq;
  }
  refresh_eval();
  compute_key();
  reset_history();
  gameHistN = 0;
  humanColor = exWinner[idx];   /* l'umano gioca il lato che risolve */
  endActive = idx;
}

static void handleExLoad(void) {
  int idx = linkReadByte(2000);
  if (idx < 0 || (u8)idx >= EX_COUNT) {
    linkWriteByte(RSP_ILLEGAL);
    return;
  }
  load_exercise((uint8_t)idx);
  linkWriteByte(RSP_ACK);
}

/* ---- Chess960: posizione iniziale casuale, arrocco completo FIDE ---- */

/* Ricarica la posizione 960 data (traversa bianca in layout[0..7], la nera
 * e' la specchiata a 112+i). Re e torri nelle case di partenza: setup_castling
 * costruisce la maschera dei diritti su quelle case, cosi' l'arrocco 960
 * (il re salta sulla propria torre) usa lo stesso percorso dello standard. */
static void load_960(const uint8_t *layout) {
  u8 i, kf = 0, rq = 0xFF, rk = 0xFF;

  for (i = 0; i < 128; i++) board[i] = 0;
  for (i = 0; i < 8; i++) {
    board[i] = MAKE_PIECE(layout[i], WHITE);
    board[112 + i] = MAKE_PIECE(layout[i], BLACK);
    board[16 + i] = MAKE_PIECE(PAWN, WHITE);
    board[96 + i] = MAKE_PIECE(PAWN, BLACK);
    if (layout[i] == KING) kf = i;
    if (layout[i] == ROOK) { if (rq == 0xFF) rq = i; rk = i; }
  }
  side = WHITE;
  epSq = -1;
  halfmove = 0;
  setup_castling(rq, rk, (u8)(112 + rq), (u8)(112 + rk));
  kingSq[WHITE] = kf;
  kingSq[BLACK] = (u8)(112 + kf);
  refresh_eval();
  compute_key();
  reset_history();
  gameHistN = 0;
  endActive = 0xFF;
  has960 = 1;
}

static void handle960Load(void) {
  uint8_t layout[8];
  u8 i, nK = 0, nQ = 0, nR = 0, nN = 0, nB = 0, bW = 0, bB = 0;
  u8 kf = 0, r1 = 0xFF, r2 = 0xFF;
  u8 ok = 1;

  for (i = 0; i < 8; i++) {
    int t = linkReadByte(2000);
    if (t < KNIGHT || t > KING) { ok = 0; t = EMPTY; }
    layout[i] = (uint8_t)t;
    switch (t) {
      case KING:   nK++; kf = (u8)i; break;
      case QUEEN:  nQ++; break;
      case ROOK:   nR++; if (r1 == 0xFF) r1 = (u8)i; else r2 = (u8)i; break;
      case KNIGHT: nN++; break;
      default:     nB++; if (i & 1) bB++; else bW++; break;
    }
  }
  /* regole Chess960: un re (strettamente fra le due torri), una donna, due
   * torri, due cavalli, due alfieri su case di colore opposto. Tutti gli 8
   * byte vengono comunque consumati: fermarsi prima lascerebbe byte nel
   * flusso, letti poi come comandi. */
  if (!ok || nK != 1 || nQ != 1 || nR != 2 || nN != 2 || nB != 2 ||
      bW != 1 || bB != 1 || kf <= r1 || kf >= r2) {
    linkWriteByte(RSP_ILLEGAL);
    return;
  }
  for (i = 0; i < 8; i++) pos960[i] = layout[i];
  load_960(pos960);
  linkWriteByte(RSP_ACK);
  if (humanColor == BLACK) sendBestMove();   /* il computer (bianco) apre */
}

/* ---- posizione custom: installazione e ricarica ---- */

/* Installa customBoard (a8..h1, MAKE_PIECE, 0 = vuota) come partita in
 * corso. new_game() prima di tutto reimposta la maschera standard di
 * arrocco; i diritti tornano solo se re e torri stanno nelle case di
 * casa standard (come setup_custom_pos di chess2026). */
static void load_custom(void) {
  u8 i, sq;

  new_game();
  for (i = 0; i < 128; i++) board[i] = 0;
  for (i = 0; i < 64; i++) {
    u8 p = customBoard[i];
    if (p) board[(u8)(((7 - (i >> 3)) << 4) | (i & 7))] = p;
  }
  side = customSide;
  castle = 0;
  if (board[4] == MAKE_PIECE(KING, WHITE)) {
    if (board[7]   == MAKE_PIECE(ROOK, WHITE)) castle |= C_WK;
    if (board[0]   == MAKE_PIECE(ROOK, WHITE)) castle |= C_WQ;
  }
  if (board[116] == MAKE_PIECE(KING, BLACK)) {
    if (board[119] == MAKE_PIECE(ROOK, BLACK)) castle |= C_BK;
    if (board[112] == MAKE_PIECE(ROOK, BLACK)) castle |= C_BQ;
  }
  epSq = -1;
  halfmove = 0;
  for (sq = 0; sq < 128; sq++) {
    if (sq & 0x88) continue;
    if (PT(board[sq]) == KING) kingSq[PC(board[sq])] = sq;
  }
  refresh_eval();
  compute_key();
  reset_history();
  gameHistN = 0;
  endActive = 0xFF;
  has960 = 0;
}

/* CMD_CUSTOM_LOAD: 64 byte board (a8..h1) + lato al tratto. Tutti i 65
 * byte vengono comunque consumati (fermarsi prima lascerebbe byte nel
 * flusso, letti poi come comandi). Convalida: esattamente un re per
 * lato e re del lato non di turno non in presa; poi ACK, oppure
 * RSP_ERR_KINGS / RSP_ERR_CHECK. La posizione resta in RAM: UNDO e
 * resync la ricaricano finche' NEW_GAME/QUIT non la azzerano. */
static void handleCustomLoad(void) {
  uint8_t b[65];
  u8 i, nW = 0, nB = 0, stm = 0, ok = 1;

  for (i = 0; i < 65; i++) {
    int v = linkReadByte(2000);
    if (v < 0) { ok = 0; v = 0; }
    b[i] = (uint8_t)v;
  }
  if (b[64] <= 1) stm = b[64]; else ok = 0;
  if (ok) {
    for (i = 0; i < 64; i++) {
      if (!b[i]) continue;
      if (b[i] == MAKE_PIECE(KING, WHITE)) nW++;
      else if (b[i] == MAKE_PIECE(KING, BLACK)) nB++;
      else if (PT(b[i]) > KING) ok = 0;
    }
  }
  if (!ok) { linkWriteByte(RSP_ILLEGAL); return; }
  if (nW != 1 || nB != 1) { linkWriteByte(RSP_ERR_KINGS); return; }

  for (i = 0; i < 64; i++) customBoard[i] = b[i];
  customSide = stm;
  load_custom();
  if (in_check_of((u8)(stm ^ 1))) {    /* illegale: chi non muove e' in scacco */
    hasCustom = 0;
    new_game();
    linkWriteByte(RSP_ERR_CHECK);
    return;
  }
  hasCustom = 1;
  linkWriteByte(RSP_ACK);
}

/* UNDO: ricostruisce la partita dall'inizio riapplicando tutte le mosse
 * tranne le ultime due. Semplice e corretto (niente undo incrementale).
 * In un finale/esercizio si riparte dalla sua posizione, in una posizione
 * custom dalla board custom, non dal nuovo_game. */
static void handleUndo(void) {
  if (gameHistN >= 2) {
    u16 keep = (u16)(gameHistN - 2);
    u16 i;
    if (endActive != 0xFF) load_endgame(endActive);
    else if (hasCustom)    load_custom();
    else if (has960)       load_960(pos960);
    else                   new_game();
    gameHistN = 0;
    for (i = 0; i < keep; i++) { commit_move(gameHist[i]); gameHistN++; }
  }
  linkWriteByte(RSP_ACK);
}

static void handleQuit(void) {
  new_game();
  gameHistN = 0;
  endActive = 0xFF;
  has960 = 0;
  hasCustom = 0;
  linkWriteByte(RSP_ACK);
}

static void handleGetHist(void) {
  sendHist();
}

/* ---- partite famose: replay semimossa per semimossa ---- */

/* Le partite vivono in flash (famous_games.h); l'ESP32 le applica una
 * semimossa per volta su richiesta del C64, che le disegna con la sua
 * SAN locale. CMD_FAME_LOAD prepara la partita e comunica quante
 * semimosse ha; CMD_FAME_NEXT ne applica una. A elenco esaurito si manda
 * GAME_OVER con reason 0 (fino a esaurimento, non e' un matto: il
 * risultato e' quello storico in fameResult). */
static u16 famIdx = 0;
static u16 famPos = 0;

static void handleFameLoad(void) {
  int idx = linkReadByte(2000);
  if (idx < 0 || (u16)idx >= FAME_COUNT) {
    linkWriteByte(RSP_ILLEGAL);
    return;
  }
  famIdx = (u16)idx;
  famPos = 0;
  endActive = 0xFF;
  has960 = 0;
  new_game();
  gameHistN = 0;
  linkWriteByte(RSP_ACK);
  linkWriteByte((uint8_t)(fameLen[famIdx] & 0xFF));
  linkWriteByte((uint8_t)((fameLen[famIdx] >> 8) & 0xFF));
}

static void handleFameNext(void) {
  u16 m;
  uint8_t flags = 0, over;

  if (famPos >= fameLen[famIdx]) {
    /* risultato storico della partita (reason 0 = lista esaurita) */
    linkWriteByte(RSP_GAME_OVER);
    linkWriteByte(0);
    linkWriteByte((fameResult[famIdx] == 2) ? WINNER_DRAW
                  : (fameResult[famIdx] == 0) ? WINNER_WHITE : WINNER_BLACK);
    return;
  }

  m = fameMoves[fameOff[famIdx] + famPos++];
  commit_move(m);
  recordMove(m);

  if (in_check()) flags |= F_CHECK;   /* chi deve muovere ora e' sotto scacco */
  over = gameOverReason();
  if (over) flags |= F_GAMEOVER;

  linkWriteByte(RSP_MOVED);
  linkWriteByte(flags);
  linkWriteByte((uint8_t)(m & 0xFF));
  linkWriteByte((uint8_t)((m >> 8) & 0xFF));

  if (over) sendGameOver(over);       /* mai in pratica, se il PGN e' valido */
}

/* Se e' il turno del computer muove (dopo un resync o all'avvio da UI);
 * altrimenti conferma soltanto. */
static void handleGo(void) {
  if ((uint8_t)side == humanColor) {
    linkWriteByte(RSP_ACK);
    return;
  }
  sendBestMove();
}

static void dispatch(uint8_t cmd) {
  DBG("[chess] CMD %d (0x%02X)\n", (int)cmd, (int)cmd);
  switch (cmd) {
    case CMD_NEW_GAME:  handleNewGame();  break;
    case CMD_SET_COLOR: handleSetColor(); break;
    case CMD_SET_LEVEL: handleSetLevel(); break;
    case CMD_MOVE:      handleMove();     break;
    case CMD_UNDO:      handleUndo();     break;
    case CMD_QUIT:      handleQuit();     break;
    case CMD_GET_HIST:  handleGetHist();  break;
    case CMD_GO:        handleGo();       break;
    case CMD_FAME_LOAD: handleFameLoad(); break;
    case CMD_FAME_NEXT: handleFameNext(); break;
    case CMD_END_LOAD:  handleEndLoad();  break;
    case CMD_EX_LOAD:   handleExLoad();   break;
    case CMD_960_LOAD:  handle960Load();  break;
    case CMD_CUSTOM_LOAD: handleCustomLoad(); break;
    default: break;                       /* comando ignoto: ignora */
  }
}

/* ================================================================== */

void setup() {
#if defined(USE_C64_BUS)
  /* Diagnosi dei riavvii: se dopo un "crash" del C64 compare un nuovo BOOT
   * qui, l'ESP32 si e' riavviato (non e' la UI). Motivi tipici: 3 =
   * ESP.restart() (pulsante), 5 = brownout (alimentazione), 7 = task
   * watchdog, 4 = panic. */
  Serial.begin(115200);
  DBG("[chess] BOOT reset_reason=%d\n", (int)esp_reset_reason());
#endif
  linkSetup();
  init_engine();
  new_game();
  gameHistN = 0;
  DBG("[chess] setup done, in loop\n");
}

void loop() {
#if defined(USE_C64_BUS)
  /* timeout breve invece di attesa infinita: ogni ~25 ms si riprende il
   * controllo per leggere il pulsante di reset della cartuccia. Il C64
   * resta a posto: attende D7 alto per max ~58 ms e campiona in loop
   * continuo, quindi non nota la finestra di pochi us in cui D7 e' basso */
  int cmd = linkReadByte(25);
  pollResetButton();
#else
  int cmd = linkReadByte(0);   /* attende un comando (0 = nessun timeout) */
#endif
  if (cmd < 0) return;
#if defined(USE_C64_BUS)
  if (cmd == LOADER_REQ) {     /* boot da cartuccia: serve la UI allo stub */
    loaderRun();
    return;
  }
#endif
  dispatch((uint8_t)cmd);
}
