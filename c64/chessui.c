/*
 * chessui.c - UI C64 per esp32chess: scacchiera 3x3 caratteri per casa
 * (charset custom hires in banca VIC 2, forme dei pezzi "Don's Gambit":
 * neri solidi, bianchi a contorno), effetti sonori SID,
 * joystick e due timer (giocatore e AI). La mossa del giocatore viene
 * mostrata subito sulla scacchiera, prima ancora che l'ESP32 risponda.
 * Cronologia in notazione algebrica internazionale (SAN, calcolata sul
 * C64), undo con 'u', replay manuale delle partite famose archiviate
 * sull'ESP32 (joystick destra = avanti, sinistra = indietro), scacchi 960
 * con arrocco completo, finali giocabili e credits (menu principale a
 * cinque voci). Q riporta al menu principale da qualunque punto della
 * partita; il tasto N non esiste piu'.
 *
 * Il C64 NON genera mosse ne' valuta: mantiene solo una copia della
 * posizione per il display (lboard); la legalita' la decide sempre l'ESP32.
 *
 * Schermo a $B800, charset a $B000 (banca VIC 2, in cima alla banca,
 * RAM perche' il runtime cc65 toglie il BASIC da $01; charset e schermo
 * NON si sovrappongono: charset $B000-$B7FF, schermo $B800-$BBFF). Lo
 * stack C di cc65 (>= 2.19) sta in cima al MAIN, qui sotto $B000
 * ($A000-$AFFF): non toccare quella zona. Il linker (-D __HIMEM__=0xB000)
 * confina BSS e stack C sotto $B000 e fallisce la build se sforano,
 * quindi non possono piu' invadere schermo/charset (il freeze della
 * V22) ne' la riga 0 (corruzione V21).
 */

#include <conio.h>
#include <c64.h>
#include <peekpoke.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "protocol.h"
#include "comm.h"
#include "font_writer.h"
#include "exercises.h"

/* ---- tipi (cc65: int = 16 bit) ---- */
typedef unsigned char  u8;
typedef signed char    s8;
typedef unsigned int   u16;
typedef signed int     s16;
typedef unsigned long  u32;
typedef signed long    s32;

/* ---- tipi pezzo (condivisi con il motore) ---- */
#define EMPTY  0
#define PAWN   1
#define KNIGHT 2
#define BISHOP 3
#define ROOK   4
#define QUEEN  5
#define KING   6
#define WHITE  0
#define BLACK  1

#define PT(p) ((unsigned char)((p) & 7))
#define PC(p) ((unsigned char)((p) >> 3))
#define MAKE_PIECE(t,c) ((unsigned char)((t) | ((c) << 3)))

/* timeout di ricezione (ms): la risposta a un comando puo' arrivare dopo il
 * think del motore (fino a 6s su EXPERT), i byte successivi arrivano a
 * raffica. Su timeout comm_rx_byte svuota il buffer e ritorna -1. */
#define RX_TIMEOUT_CMD   10000u
#define RX_TIMEOUT_BYTE   2000u

/* jiffy (1/60 s) per millisecondi, approssimato */
#define MS_TO_JFY(ms) ((u32)(ms) / 17UL)

/* ---- codifica mossa (identica al motore) ---- */
#define MK_MOVE(f,t,pr) ((u16)((f) | ((t) << 7) | ((pr) << 14)))
#define M_FROM(m) ((u8)((m) & 0x7F))
#define M_TO(m)   ((u8)(((m) >> 7) & 0x7F))
#define M_PROMO(m) ((u8)(((m) >> 14) & 3))
#define MOVE_NONE ((u16)0xFFFF)
#define MOVE_UNDO ((u16)0xFFFE)     /* richiede from 0x7E/to 0x7F: irraggiungibile */
#define MOVE_SOL  ((u16)0xFFFD)     /* 'v' in un esercizio: mostra la soluzione */

static const unsigned char promoType[4] = { KNIGHT, BISHOP, ROOK, QUEEN };

/* ---- layout: schermo in cima alla banca VIC 2, 3x3 caratteri per casa ---- */
#define SCR_BASE   0xB800   /* banca VIC 2: RAM per il CPU (crt0 cc65
                              * toglie il BASIC da $01) e visibile al VIC;
                              * sopra non c'e' niente, il charset sta a
                              * $B000-$B7FF, lo stack C a $A000-$AFFF e il
                              * BSS fino a $A000 (garantito da
                              * __HIMEM__=0xB000) */
#define COL_BASE   0xD800
#define CHR_BASE   0xB000

#define BOARD_X    14
#define BOARD_Y    1
#define FILE_ROW   0
#define RANK_COL_R 38

#define MOVE_ROW   1
#define TIME_YOU_ROW 2
#define TIME_AI_ROW  3              /* timer subito sotto titolo e mossa AI */
#define VAL_ROW    4               /* valutazione e profondita' sulla stessa riga */
#define MAT_YOU_ROW 5               /* bilancio materiale: pezzi persi/riga */
#define MAT_AI_ROW  6
#define MAT_BAL_ROW 7               /* saldo "bal +n/-n" */
#define CHECK_ROW  8
#define HIST_HEAD    9              /* intestazione sopra l'elenco mosse */
#define HIST_COLROW  10             /* testate delle due colonne YOU/AI   */
#define HIST_ROW     11
#define HIST_ROWS    9
#define PROMPT_ROW 20
#define MSG_ROW    21
#define OVER_ROW   22
#define OVER_WHO_ROW 23
#define OVER_KEY_ROW 24
#define PANEL_W    13

#define COL_TITLE  COLOR_YELLOW      /* titoli */
#define COL_KEY    COLOR_LIGHTGREEN  /* cursore dei menu */
#define COL_HINT   COLOR_GRAY2       /* righe di aiuto, versione */

/* cursore dei menu: freccia disegnata sul glyph '<' (0x3C), mai usato
 * dai testi (vedi cursorArrow in install_charset) */
#define CURSOR_CHR 0x3C

#define KB_COL     7                 /* prima colonna del testo digitato */

#define FAME_PER_PAGE 10
#define EX_PER_PAGE   10             /* esercizi per pagina del menu */
#define LIST_STEP     2              /* righe tra una voce e l'altra */

/* ---- stato locale (solo display) ---- */
static u8 lboard[128];
static u8 lside;
static s8 lep;                      /* casa en passant (per il display) */

/* La partita vera sta nella RAM dell'ESP32 (gameHist): la UI tiene solo
 * l'anello delle ultime HIST_SAN_N semimosse, sufficiente per la finestra
 * storia + l'ultima mossa. Undo e resync ricaricano tutto dallo storico
 * dell'ESP32 (GET_HIST) applicando le mosse in streaming. */
#define HIST_SAN_N  (2 * HIST_ROWS)
static u16 hist[HIST_SAN_N];
static u16 histN;
static u8 histSan[HIST_SAN_N][8];
static u8 pendSan[8];               /* SAN della mossa in attesa di conferma */

/* partite famose: mantieni allineato con FAME_COUNT in esp32/famous_games.h
 * (le etichette sono solo per il menu C64; le mosse stanno sull'ESP32;
 * la voce e' scelta a cursore da ask_fame) */
#define FAME_N 30
static const char * const fameLabel[FAME_N] = {
    "ANDERSSEN-KIESERITZKY 1851",
    "ANDERSSEN-DUFRESNE 1852",
    "MORPHY-BRUNSWICK 1858",
    "STEINITZ-BARDELEBEN 1895",
    "LASKER-BAUER 1889",
    "ROTLEWI-RUBINSTEIN 1907",
    "MARSHALL-LEVITSKY 1912",
    "LASKER-CAPABLANCA 1914",
    "ALEKHINE-NIMZOWITSCH 1930",
    "BYRNE-FISCHER 1956",
    "SPASSKY-BRONSTEIN 1960",
    "TAL-LARSEN 1965",
    "FISCHER-SPASSKY 1972 G6",
    "KARPOV-KASPAROV 1985 G16",
    "KASPAROV-KARPOV 1985 G24",
    "KASPAROV-ANAND 1995 G10",
    "IVANCHUK-YUSUPOV 1991",
    "SHORT-TIMMAN 1991",
    "BELIAVSKY-NUNN 1985",
    "POLUGAEVSKY-NEZHMETDINOV 1958",
    "KASPAROV-TOPALOV 1999",
    "DEEP BLUE-KASPAROV 1997 G6",
    "KARPOV-KASPAROV 1985 G22",
    "KASPAROV-KRAMNIK 2000 G2",
    "ARONIAN-ANAND 2013",
    "CARLSEN-KARJAKIN 2016 G10",
    "CARLSEN-CARUANA 2018 TB1",
    "DING-NEPOMNIACHTCHI 2023 G6",
    "CARLSEN-ANAND 2013 G5",
    "KASPAROV-TOPALOV 1999 II",
};
#define FAME_PAGES ((FAME_N + FAME_PER_PAGE - 1) / FAME_PER_PAGE)

/* esercizi in corso: indice (0xFF = partita normale). Serve a undo e resync:
 * la board locale va ricostruita dalla posizione dell'esercizio, non da quella
 * di partenza. Allineato con endActive sull'ESP32 (che ri usa per gli
 * esercizi). */
static u8 exActive = 0xFF;

/* replay di una partita famosa in corso: nomi completi e data sotto il
 * titolo, abbreviazioni nelle testate di "MOSSE" e del bilancio
 * materiale (azzerrato da game_reset_local per le partite normali) */
static u8   fameMode;               /* 1 = replay famosa attivo             */
static char fameW[15], fameB[15];   /* nomi per intero (bianco, nero); il
                                     * display mostra al massimo 13 car.    */
static char fameDate[11];           /* anno + eventuale numero di gara      */
static char fameW3[4], fameB3[4];   /* prime 3 lettere: testata "MOSSE"     */
static char fameW2[3], fameB2[3];   /* prime 2 lettere: righe su "bal"      */

static u8 humanColor;
static u8 level;
static u8 flip;                     /* 1 = scacchiera ruotata (umano nero) */
static u8 aiVsAi;                   /* 1 = partita AI (bianco) vs AI (nero) */
static u8 ai1Level, ai2Level;       /* livelli delle due AI (AI VS AI) */
static u8 mcMode;                   /* 0 = pezzi hires, 1 = multicolor */

/* Posizione custom (editor): base 8x8 a8..h1, lato al tratto e flag
 * "partita da posizione custom in corso" (come exActive per gli esercizi:
 * undo e resync ricostruiscono la board da qui). La copia validata vive
 * anche sull'ESP32, che la tiene nella sua RAM (niente spazio sprecato
 * sul C64). */
static u8 customBoard[64];
static u8 customSide;
static u8 customActive;

static void game_reset_local(void);   /* reset UI: definito sotto */

/* ultima mossa (0xFF = nessuna) e cursore joystick */
static u8 h1, h2;
static u8 joyCursor;                /* casa 0x88 del cursore */
static u8 joyFrom;                  /* casa selezionata (0xFF = nessuna) */

static u8 hasAiMove;                /* 1 = c'e' una mossa del computer da mostrare */
static s16 aiScore;
static u8 aiDepth;
static u8 checkFlag;                /* 0 = nessuno, 1 = sei sotto scacco,
                                       2 = la tua mossa ha dato scacco */
static u8 drawNote;                 /* 0 = nessuna, 1 = 50 mosse,
                                       2 = posizione ripetuta (reclamabili) */
static u8 emptyBoard;               /* 1 = scacchiera senza pezzi (menu) */

/* Chess960: layout corrente (tipi 2..6 per la traversa bianca a1..h1).
 * start960[0] = 0 nessun 960; resta impostato per tutta la partita perche'
 * undo e resync ricostruiscono la board locale dalla posizione iniziale. */
static u8 start960[8];

/* timer (jiffy): segmento aperto = l'orologio corre per quel lato */
#define SEG_PLAYER 0
#define SEG_AI     1
static u32 plSec, aiSec;            /* secondi accumulati nei segmenti chiusi */
static u8  segWho;                  /* SEG_PLAYER o SEG_AI */
static u32 segT0;                   /* clock() all'apertura del segmento */
static u8  jHz;                     /* jiffy al secondo (50 PAL, 60 NTSC) */

/* snapshot per la mossa del giocatore: visibile subito, ripristinata
 * se l'ESP32 la dichiara illegale */
/* snapshot MIRATO della mossa in corso: le case che ui_apply_move puo'
 * toccare sono al massimo 4 (from/to + le due di arrocco, o from/to +
 * la presa en passant): 8 byte al posto dei 128 di tutta la board */
static u8 snapSq[4];
static u8 snapPc[4];
static u8 snapN;               /* case catturate dallo snapshot */
static u8 move_touched(u16 m, u8 *out);   /* definita a do_undo */
static s8 snapLep;
static u8 snapSide, snapH1, snapH2;

/* ================================================================== */
/* glyph dei pezzi "Don's Gambit" (estratti da dongambit.png, 24x24):  */
/* charset HIRES, 3x3 caratteri per casa = 9 glyph per pezzo.          */
/* bit 0 = pezzo ($D021 nero), bit 1 = casa (color RAM). I neri sono   */
/* riempimenti solidi esatti, i bianchi il contorno del pezzo (in hires*/
/* il bianco pieno su casa colorata non e' rappresentabile).           */
/* ordine: [colore][tipo][cella cr*3+cc][8 byte], byte gia' decodificati */
/* ================================================================== */

static const u8 glyph_hi[2][6][9][8] = {
    /* neri (solidi) */ {
        /* pawn */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xC3, 0x81, 0x00, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0x00, 0x81, 0x00, 0x81, 0xC3, 0xC3, 0x81, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFE, 0xFC, 0xFC, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0x3F, 0x3F, 0xFF, 0x1F, 0x1F, 0xFF, 0xFF },
        },
        /* knight */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0xFC, 0xF8 },
            { 0xFF, 0xFF, 0xD7, 0x83, 0x00, 0x20, 0x00, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0x3F, 0x1F },
            { 0xF0, 0xE0, 0xE0, 0xF1, 0xFF, 0xFF, 0xFE, 0xFC },
            { 0x00, 0x00, 0x00, 0x80, 0x80, 0x00, 0x00, 0x00 },
            { 0x8F, 0x4F, 0x27, 0x27, 0x17, 0x13, 0x0B, 0x0B },
            { 0xFC, 0xFE, 0xFE, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x03, 0x07, 0x07, 0xFF, 0x07, 0x07, 0xFF, 0xFF },
        },
        /* bishop */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xE7, 0xC3, 0xE7, 0xC3, 0x81, 0x08 },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFE, 0xFE, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0x10, 0x20, 0x00, 0x00, 0x00, 0x81, 0x00, 0x81 },
            { 0xFF, 0x7F, 0x7F, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFE, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0x81, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x7F, 0xFF, 0x1F, 0x1F, 0xFF, 0xFF },
        },
        /* rook */
        {
            { 0xFF, 0xFF, 0xFF, 0xF8, 0xF8, 0xF8, 0xF8, 0xFC },
            { 0xFF, 0xFF, 0xFF, 0xC3, 0xC3, 0x00, 0x00, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0x1F, 0x1F, 0x1F, 0x1F, 0x3F },
            { 0xFF, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE },
            { 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
            { 0xFF, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F },
            { 0xFF, 0xFC, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0xFF, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0xFF, 0x3F, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
        /* queen */
        {
            { 0xFF, 0xE7, 0xE7, 0xF6, 0xF2, 0xF2, 0xF8, 0xF8 },
            { 0xFF, 0xE7, 0xE7, 0x66, 0x66, 0x24, 0x24, 0x00 },
            { 0xFF, 0xE7, 0xE7, 0x6F, 0x4F, 0x4F, 0x1F, 0x1F },
            { 0xF8, 0xFC, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF, 0xFE },
            { 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00 },
            { 0x1F, 0x3F, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF, 0x7F },
            { 0xFE, 0xFC, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0x3F, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
        /* king */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xE0, 0xE0, 0xE0 },
            { 0xE7, 0x81, 0xE7, 0xE7, 0xE7, 0x42, 0x00, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x07, 0x07, 0x07 },
            { 0xE0, 0xF0, 0xF8, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF },
            { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 },
            { 0x07, 0x0F, 0x1F, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF },
            { 0xFE, 0xFC, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0x3F, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
    },
    /* bianchi (contorno) */ {
        /* pawn */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xC3, 0xBD, 0x7E, 0x7E },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0x7E, 0xBD, 0x7E, 0xBD, 0xDB, 0xDB, 0xBD, 0x7E },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFE, 0xFD, 0xFC, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0xBF, 0x3F, 0xFF, 0x1F, 0x1F, 0xFF, 0xFF },
        },
        /* knight */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0xFD, 0xFB },
            { 0xFF, 0xFF, 0xD7, 0xAB, 0x5C, 0xAF, 0xDF, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0xBF, 0x5F },
            { 0xF7, 0xEF, 0xEE, 0xF1, 0xFF, 0xFF, 0xFE, 0xFD },
            { 0xFE, 0xFF, 0x7F, 0xBF, 0xBF, 0x7F, 0xFF, 0xFF },
            { 0xAF, 0x4F, 0xA7, 0xA7, 0xD7, 0xD3, 0xEB, 0xEB },
            { 0xFD, 0xFE, 0xFE, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0xF3, 0xF7, 0x07, 0xFF, 0x07, 0x07, 0xFF, 0xFF },
        },
        /* bishop */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xE7, 0xDB, 0xE7, 0xDB, 0xB5, 0x6A },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFE, 0xFE, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0x56, 0xAF, 0xDF, 0xFF, 0x7E, 0xBD, 0x7E, 0xBD },
            { 0xFF, 0x7F, 0x7F, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0xFE, 0xFF, 0xF8, 0xF8, 0xFF, 0xFF },
            { 0xBD, 0x7E, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x7F, 0xFF, 0x1F, 0x1F, 0xFF, 0xFF },
        },
        /* rook */
        {
            { 0xFF, 0xFF, 0xFF, 0xF8, 0xFA, 0xFB, 0xFB, 0xFC },
            { 0xFF, 0xFF, 0xFF, 0xC3, 0xDB, 0x3C, 0xFF, 0x00 },
            { 0xFF, 0xFF, 0xFF, 0x1F, 0x5F, 0xDF, 0xDF, 0x3F },
            { 0xFF, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE },
            { 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 },
            { 0xFF, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F },
            { 0xFF, 0xFC, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0xFF, 0x00, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0xFF, 0x3F, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
        /* queen */
        {
            { 0xFF, 0xE7, 0xE7, 0xF6, 0xF2, 0xF2, 0xF9, 0xFB },
            { 0xFF, 0xE7, 0xE7, 0x66, 0x66, 0xA5, 0xA5, 0xDB },
            { 0xFF, 0xE7, 0xE7, 0x6F, 0x4F, 0x4F, 0x9F, 0xDF },
            { 0xFB, 0xFC, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF, 0xFE },
            { 0xFF, 0x00, 0xFF, 0x00, 0x7E, 0x7E, 0x7E, 0xFF },
            { 0xDF, 0x3F, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF, 0x7F },
            { 0xFE, 0xFD, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0xBF, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
        /* king */
        {
            { 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xEF, 0xEF, 0xEF },
            { 0xE7, 0x99, 0xE7, 0xE7, 0xE7, 0x5A, 0xBD, 0xFF },
            { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0xF7, 0xF7, 0xF7 },
            { 0xEF, 0xF7, 0xF8, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x7E, 0x7E, 0x7E },
            { 0xF7, 0xEF, 0x1F, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF },
            { 0xFE, 0xFD, 0xF8, 0xFF, 0xF0, 0xF0, 0xFF, 0xFF },
            { 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF },
            { 0x7F, 0xBF, 0x1F, 0xFF, 0x0F, 0x0F, 0xFF, 0xFF },
        },
    },
};

/* ================================================================== */
/* output testi (POKE diretto: conio scrive sempre a $0400)            */
/* ================================================================== */

static u8 to_screen(char c)
{
    if (c >= 'A' && c <= 'Z') return (u8)(c - 'A' + 1);
    if (c >= 'a' && c <= 'z') return (u8)(c - 'a' + 1);
    if (c >= '0' && c <= '9') return (u8)(c - '0' + 0x30);
    switch (c) {
        case ' ': return 0x20;
        case ':': return 0x3A;
        case '-': return 0x2D;
        case '.': return 0x2E;
        case ',': return 0x2C;
        case '/': return 0x2F;
        case '=': return 0x1F;
        case '+': return 0x2B;
        case '!': return 0x21;
        case '(': return 0x28;
        case ')': return 0x29;
        case '?': return 0x3F;
        case '\'': return 0x27;
        default:  return 0x20;
    }
}

static void scr_put(u8 x, u8 y, u8 code, u8 color)
{
    u16 o = (u16)(y * 40 + x);
    POKE((u16)(SCR_BASE + o), code);
    /* con MCM attivo i colori >= 8 rendono la cella multicolor: i testi
     * restano hires usando solo i colori 0-7 */
    POKE((u16)(COL_BASE + o), mcMode ? (u8)(color & 7) : color);
}

static void scr_puts(u8 x, u8 y, const char *s, u8 color)
{
    while (*s) {
        scr_put(x, y, to_screen(*s), color);
        x++;
        s++;
    }
}

static void scr_unum(u8 x, u8 y, unsigned int v, u8 color)
{
    char b[8];
    utoa(v, b, 10);
    scr_puts(x, y, b, color);
}

static void scr_snum(u8 x, u8 y, s16 v, u8 color)
{
    char b[8];
    itoa(v, b, 10);
    scr_puts(x, y, b, color);
}

static void scr_blank(u8 x, u8 y, u8 n, u8 color)
{
    while (n--) scr_put(x++, y, 0x20, color);
}

static void scr_clear(void)
{
    memset((void *)SCR_BASE, 0x20, 1000);
    memset((void *)COL_BASE, COLOR_WHITE, 1000);
}

/* voce di menu: colonna 0 = cursore (freccia se selezionata, spazio altrimenti);
 * il testo viene troncato a maxx, quindi non puo' mai finire sulla
 * scacchiera (pannello) o a capo (schermo intero) */
static void put_item(u8 y, u8 selected, const char *txt, u8 color, u8 maxx)
{
    u8 x = 2;
    scr_put(0, y, selected ? CURSOR_CHR : 0x20, COL_KEY);
    while (*txt && x < maxx) {
        scr_put(x, y, to_screen(*txt), color);
        x++;
        txt++;
    }
}
#define menu_item(y,s,t,c) put_item((y),(s),(t),(c),PANEL_W)
#define list_item(y,s,t)   put_item((y),(s),(t),COLOR_WHITE,40)

/* svuota il pannello sinistro sotto il titolo: niente residui */
static void menu_clear(void)
{
    u8 y;
    for (y = 2; y <= 24; y++) scr_blank(0, y, PANEL_W, COLOR_BLACK);
}

/* schermata a tutto schermo: titolo, filetto, riga di aiuto in fondo */
static void list_header(const char *title, const char *footer)
{
    u8 x;
    scr_clear();
    scr_puts(0, 0, title, COL_TITLE);
    for (x = 0; x < 40; x++) scr_put(x, 1, to_screen('-'), COL_HINT);
    scr_puts(0, 24, footer, COL_HINT);
}

/* ------------------------------------------------------------------ */
/* effetti sonori SID (voce 1): note musicali con envelope, non       */
/* semplici tonfi: l'onda quadra a frequenza bassissima del primo     */
/* draft era in pratica una serie di click.                           */
/* ------------------------------------------------------------------ */

static void sid_wait(u8 j)
{
    u32 t = (u32)clock() + j;
    while ((u32)clock() < t) {}
}

/* nota singola: f = frequency word, wave = forma d'onda SENZA il bit di
   gate (0x01), jfy = jiffy di gate. Sustain pieno e release breve: suono
   pieno che sfuma invece di troncarsi di netto. */
static void sid_note(u16 f, u8 wave, u8 jfy)
{
    POKE(0xD418, 0x0F);            /* volume massimo */
    POKE(0xD405, 0x00);            /* attacco immediato */
    POKE(0xD406, 0xF3);            /* sustain 15, release breve */
    POKE(0xD402, 0x00);            /* pulse width 50% (solo onda impulso) */
    POKE(0xD403, 0x08);
    POKE(0xD400, (u8)(f & 0xFF));
    POKE(0xD401, (u8)(f >> 8));
    POKE(0xD404, (u8)(wave | 0x01));  /* gate on */
    sid_wait(jfy);
    POKE(0xD404, wave);            /* gate off */
}

/* "tock" di mossa: tick alto; sulle catture un tonfo piu' grave */
static void sfx_move(u8 capture)
{
    if (capture) {
        sid_note(0x218A, 0x10, 8);     /* triangle C5 */
        sid_note(0x0862, 0x10, 10);    /* triangle C3: tonfo */
    } else {
        sid_note(0x4313, 0x10, 6);     /* triangle C6: tick */
    }
}

/* errore: due tonfi gravi in onda quadra */
static void sfx_error(void)
{
    sid_note(0x070D, 0x40, 7);
    sid_wait(2);
    sid_note(0x070D, 0x40, 7);
}

/* scacco: doppio beep acuto */
static void sfx_check(void)
{
    sid_note(0x2A41, 0x40, 5);
    sid_wait(2);
    sid_note(0x2A41, 0x40, 5);
}

/* fine partita: tre note discendenti */
static void sfx_gameover(void)
{
    sid_note(0x218A, 0x10, 10);
    sid_note(0x1920, 0x10, 10);
    sid_note(0x10C5, 0x10, 14);
}

/* tick breve dello scorrimento dei menu/editor (cursore su/giu', fuoco) */
static void sfx_menu(void)
{
    sid_note(0x4313, 0x10, 3);
}

/* ================================================================== */
/* charset custom                                                     */
/* ================================================================== */

/* freccia del cursore menu (verticalmente centrata) */
static const unsigned char cursorArrow[8] = {
    0x40, 0x60, 0x70, 0x78, 0x78, 0x70, 0x60, 0x40
};

/* freccia dei suggerimenti: sostituisce il glifo 0x1F, cioè il '+' grande
 * a 8 pixel con cui to_screen('=') disegna gli '=' dei testi "u=undo",
 * "Q=MENU" e dei footer dei menu */
static const unsigned char hintArrow[8] = {
    0x00, 0x00, 0x10, 0x18, 0x7C, 0x18, 0x10, 0x00
};

static void install_charset(void)
{
    u8 i;

    memset((void *)CHR_BASE, 0x00, 2048);

    /* font testo: solo i glyph 0x00-0x3F (A-Z, cifre, punteggiatura) */
    memcpy((void *)CHR_BASE, font_writer, 512);

    /* cursore dei menu: freccia al posto del glyph '<' (mai usato) */
    for (i = 0; i < 8; i++)
        POKE((u16)(CHR_BASE + CURSOR_CHR * 8 + i), cursorArrow[i]);

    /* suggerimenti: freccia al posto del glifo '=' (il '+' grande a 8
     * pixel di "u=undo", "Q=MENU" e dei footer dei menu) */
    for (i = 0; i < 8; i++)
        POKE((u16)(CHR_BASE + 0x1F * 8 + i), hintArrow[i]);

    /* blocco solido al glyph 0xE0: case vuote (tutti i bit a 1 =
     * colore casa dal color RAM) */
    for (i = 0; i < 8; i++)
        POKE((u16)(CHR_BASE + 0xE0 * 8 + i), 0xFF);

    /* pezzi Don's Gambit: glyph hires da 0x40 (neri solidi) e 0x76
     * (bianchi contorno), 9 caratteri per pezzo, byte gia' decodificati */
    memcpy((void *)(CHR_BASE + 64 * 8), glyph_hi, 108 * 8);
}

/* ================================================================== */
/* stile pezzi: hires / multicolor (da CHESS 2026)                     */
/* ================================================================== */

/* In MC le coppie di bit valgono: 00 = $D021 (contorno), 01 = $D022
 * (corpo dei bianchi), 10 = $D023 (corpo dei neri), 11 = color RAM
 * (campo della casa). Con MCM attivo la color RAM accetta solo i
 * colori 0-7: i grigi della scacchiera hires diventano giallo/verde. */
#define MC_BODY_WHITE COLOR_WHITE
#define MC_BODY_BLACK COLOR_BLACK
#define MC_SQ_DARK    COLOR_GREEN
#define MC_SQ_LIGHT   COLOR_YELLOW

/* un byte hires (campo a bit 1, corpo a bit 0) -> byte multicolor: la
 * coppia 11 resta color RAM, la coppia 00 diventa il corpo (0x55 = 01
 * bianchi, 0xAA = 10 neri), la coppia mista diventa edge (0x00 =
 * contorno nero per i neri, invisibile sul corpo nero; per i bianchi
 * 0x55, cosi' il pezzo resta tutto bianco senza profilo). */
static u8 mc_byte(u8 h, u8 body, u8 edge)
{
    u8 out = 0, m = 0xC0, i, pair;

    for (i = 0; i < 4; i++) {
        pair = (u8)(h & m);
        if (pair == 0)       pair = (u8)(body & m);
        else if (pair != m)  pair = (u8)(edge & m);
        out |= pair;
        m >>= 2;
    }
    return out;
}

/* riscrive i glifi dei pezzi nel charset (glyph 64-171) nello stile
 * corrente: la sorgente e' la tabella RODATA glyph_hi, mai toccata, quindi
 * le due passate (neri poi bianchi) non si inquinano a vicenda.
 * In MC i neri restano solidi (silhouette del glifo nero); i bianchi
 * diventano pieni: la silhouette e' l'uni-one del glifo a contorno e del
 * glifo nero dello stesso pezzo (byte AND fra le due forme, coppie 00 o
 * 11), cosi' l'interno non mostra piu' il colore della casa. */
static void pieces_apply(void)
{
    const u8 *src = (const u8 *)glyph_hi;
    u8 *dst = (u8 *)(CHR_BASE + 64 * 8);
    u16 g, o;
    u8 b;

    if (!mcMode) {
        memcpy(dst, src, 108 * 8);
        return;
    }
    for (g = 0; g < 108; g++) {
        o = (u16)(g * 8);
        if (g < 54) {
            for (b = 0; b < 8; b++)
                dst[o + b] = mc_byte(src[o + b], 0xAA, 0x00);
        } else {
            u16 ob = (u16)((g - 54) * 8);   /* glifo nero corrispondente */
            for (b = 0; b < 8; b++)
                dst[o + b] = mc_byte((u8)(src[o + b] & src[ob + b]),
                                     0x55, 0x55);
        }
    }
}

/* applica lo stile corrente: glifi dei pezzi + bit MCM del VIC */
static void style_apply(void)
{
    pieces_apply();
    if (mcMode) {
        POKE(0xD022, MC_BODY_WHITE);
        POKE(0xD023, MC_BODY_BLACK);
        POKE(0xD016, (u8)(PEEK(0xD016) | 0x10));
    } else {
        POKE(0xD016, (u8)(PEEK(0xD016) & (u8)~0x10));
    }
}

/* ================================================================== */
/* board locale                                                        */
/* ================================================================== */

static void new_board_local(void) {
    u8 i;
    memset(lboard, 0, sizeof(lboard));
    if (start960[0]) {
        for (i = 0; i < 8; i++) {
            lboard[i] = MAKE_PIECE(start960[i], WHITE);
            lboard[112 + i] = MAKE_PIECE(start960[i], BLACK);
        }
    } else {
        lboard[0]  = MAKE_PIECE(ROOK, WHITE);
        lboard[1]  = MAKE_PIECE(KNIGHT, WHITE);
        lboard[2]  = MAKE_PIECE(BISHOP, WHITE);
        lboard[3]  = MAKE_PIECE(QUEEN, WHITE);
        lboard[4]  = MAKE_PIECE(KING, WHITE);
        lboard[5]  = MAKE_PIECE(BISHOP, WHITE);
        lboard[6]  = MAKE_PIECE(KNIGHT, WHITE);
        lboard[7]  = MAKE_PIECE(ROOK, WHITE);
        lboard[112] = MAKE_PIECE(ROOK, BLACK);
        lboard[113] = MAKE_PIECE(KNIGHT, BLACK);
        lboard[114] = MAKE_PIECE(BISHOP, BLACK);
        lboard[115] = MAKE_PIECE(QUEEN, BLACK);
        lboard[116] = MAKE_PIECE(KING, BLACK);
        lboard[117] = MAKE_PIECE(BISHOP, BLACK);
        lboard[118] = MAKE_PIECE(KNIGHT, BLACK);
        lboard[119] = MAKE_PIECE(ROOK, BLACK);
    }
    for (i = 0; i < 8; i++) {
        lboard[16 + i] = MAKE_PIECE(PAWN, WHITE);
        lboard[96 + i] = MAKE_PIECE(PAWN, BLACK);
    }
    lside = WHITE;
    lep = -1;
}

/* board locale dalla posizione iniziale dell'esercizio idx (dati generati,
 * a8..h1): la struttura e' la stessa di new_board_local */
static void ex_load_local(u8 idx) {
    u8 i;

    memset(lboard, 0, sizeof(lboard));
    for (i = 0; i < 64; i++) {
        u8 p = exBoard[idx][i];
        if (p) lboard[(u8)(((7 - (i >> 3)) << 4) | (i & 7))] = p;
    }
    lside = exSide[idx];
    lep = -1;
}

/* board locale dalla posizione custom dell'editor (base 8x8, a8..h1);
 * la stessa base vive validata sull'ESP32 (customBoard lato motore) */
static void custom_load_local(void) {
    u8 i;

    memset(lboard, 0, sizeof(lboard));
    for (i = 0; i < 64; i++) {
        u8 p = customBoard[i];
        if (p) lboard[(u8)(((7 - (i >> 3)) << 4) | (i & 7))] = p;
    }
    lside = customSide;
    lep = -1;
}

/* Applica una mossa alla copia locale (solo per il display: gestisce cattura,
 * promozione, arrocco ed en passant ma non verifica la legalita'). */
static void apply_move_local(u16 m) {
    u8 from  = M_FROM(m);
    u8 to    = M_TO(m);
    u8 promo = M_PROMO(m);
    u8 p     = lboard[from];
    u8 pt    = PT(p);
    u8 pc    = PC(p);
    u8 cap   = lboard[to];   /* contenuto PRIMA della mossa: serve alla
                              * decodifica dell'arrocco 960 (re -> torre),
                              * perche' lboard[to] viene subito sovrascritto */

    lboard[to]   = p;
    lboard[from] = EMPTY;

    if (pt == PAWN && (to < 16 || to >= 112))
        lboard[to] = MAKE_PIECE(promoType[promo], pc);

    if (pt == PAWN && to == (u8)lep)
        lboard[(u8)(to + (pc == WHITE ? -16 : 16))] = EMPTY;
    lep = -1;

    if (pt == PAWN && (from - to == 32 || to - from == 32))
        lep = (s8)((from + to) >> 1);

    if (pt == KING && (to - from == 2 || from - to == 2)) {
        if (to > from) {
            lboard[(u8)(to - 1)] = lboard[(u8)(to + 1)];
            lboard[(u8)(to + 1)] = EMPTY;
        } else {
            lboard[(u8)(to + 1)] = lboard[(u8)(to - 2)];
            lboard[(u8)(to - 2)] = EMPTY;
        }
    } else if (pt == KING && PT(cap) == ROOK && PC(cap) == pc) {
        /* arrocco 960 (e classico come lo manda il motore): il re arriva
         * sulla colonna g/c e la torre lo scavalca; la torre si sposta
         * prima del re perche' kt puo' coincidere con to (torre che
         * parte dalla colonna c/g) */
        u8 wing = (u8)((to & 7) > (from & 7));
        u8 kt = (u8)((from & 0x70) | (wing ? 6 : 2));
        u8 rt = (u8)((from & 0x70) | (wing ? 5 : 3));
        lboard[to] = EMPTY;
        lboard[kt] = MAKE_PIECE(KING, pc);
        lboard[rt] = MAKE_PIECE(ROOK, pc);
    }

    lside ^= 1;
}

static u8 find_king(u8 color)
{
    u8 r, f, sq, p;
    for (r = 0; r < 8; r++)
        for (f = 0; f < 8; f++) {
            sq = (u8)((r << 4) | f);
            p = lboard[sq];
            if (PT(p) == KING && PC(p) == color) return sq;
        }
    return 0xFF;
}

/* ================================================================== */
/* scacchiera                                                         */
/* ================================================================== */

/* codice schermo della cella (cr,cc) della casa 3x3; 0xE0 = blocco casa.
 * glyph hires: neri da 0x40, bianchi da 0x76, 9 char per pezzo */
static u8 piece_code(u8 p, u8 cr, u8 cc)
{
    u8 t, base;

    if (!p) return 0xE0;

    t = (u8)(PT(p) - 1);
    base = (PC(p) == BLACK) ? 64 : 118;

    return (u8)(base + t * 9 + cr * 3 + cc);
}

/* colore della casa: giallo = selezione del giocatore o la sua ultima
   mossa, rosa = ultima mossa dell'AI, cyan = cursore joystick,
   altrimenti chiaro/scuro a scacchiera. Chi ha mosso per ultimo si ricava
   da lside (chi e' al tratto adesso e' sempre il contrario dell'ultimo che
   ha mosso, in ogni punto in cui h2 e' significativo). */
static u8 square_color(u8 sq)
{
    u8 rank = (u8)(sq >> 4);
    u8 file = (u8)(sq & 7);

    if (!emptyBoard) {
        if (sq == joyFrom) return COLOR_YELLOW;
        if (sq == h2)
            return (u8)(((u8)(lside ^ 1)) == humanColor ? COLOR_YELLOW
                                                        : COLOR_LIGHTRED);
        if (sq == joyCursor) return COLOR_CYAN;
    }
    if (mcMode) return (u8)(((rank + file) & 1) ? MC_SQ_LIGHT : MC_SQ_DARK);
    /* come CHESS 2026: case scure grigio scuro, non blu */
    return (u8)(((rank + file) & 1) ? COLOR_GRAY3 : COLOR_GRAY1);
}

/* disegna una casa 3x3: sfondo colorato (glyph 0xE0) e pezzo "scavato" */
static void draw_square(u8 sq)
{
    u8 r, f, x, y, cr, cc, p, col, code;
    u16 sbase;

    p = lboard[sq];
    if (emptyBoard) p = 0;
    col = square_color(sq);
    if (mcMode) col = (u8)(col | 8);   /* bit 3 = cella multicolor */
    r = flip ? (u8)(sq >> 4) : (u8)(7 - (sq >> 4));
    f = flip ? (u8)(7 - (sq & 7)) : (u8)(sq & 7);
    x = (u8)(BOARD_X + 3 * f);
    y = (u8)(BOARD_Y + 3 * r);
    sbase = (u16)(SCR_BASE + y * 40 + x);

    for (cr = 0; cr < 3; cr++) {
        for (cc = 0; cc < 3; cc++) {
            code = piece_code(p, cr, cc);
            POKE((u16)(sbase + cr * 40 + cc), code);
            POKE((u16)(sbase - SCR_BASE + COL_BASE + cr * 40 + cc), col);
        }
    }
}

static void draw_board(void)
{
    u8 r, f, rank, file, sq;

    scr_clear();
    scr_puts(0, 0, "ESP32CHESS", COL_TITLE);

    if (!emptyBoard)
        for (f = 0; f < 8; f++)
            scr_put((u8)(BOARD_X + 3 * f + 1), FILE_ROW,
                    to_screen((char)('a' + (flip ? (7 - f) : f))), COLOR_WHITE);

    for (r = 0; r < 8; r++) {
        rank = flip ? r : (u8)(7 - r);
        if (!emptyBoard)
            scr_put(RANK_COL_R, (u8)(BOARD_Y + 3 * r + 1),
                    to_screen((char)('1' + rank)), COLOR_WHITE);
        for (f = 0; f < 8; f++) {
            file = flip ? (u8)(7 - f) : f;
            sq = (u8)((rank << 4) | file);
            draw_square(sq);
        }
    }
}

/* ridisegna la casa sq con l'evidenziazione corrente */
static void paint_sq(u8 sq)
{
    if (sq == 0xFF) return;
    draw_square(sq);
}

/* ================================================================== */
/* timer: cronometri a jiffy (come CHESS 2026)                         */
/* ================================================================== */

/* Cronometri basati sui jiffy del CIA1 (clock() di cc65: l'IRQ di CIA1
 * Timer A conta a 50 Hz PAL / 60 Hz NTSC). I registri TOD restano fuori
 * dal gioco: la loro semantica di avvio/stop e' delicata (scrivere le
 * ORE ferma il conteggio, solo i DECIMI lo ripristinano: qui il timer
 * restava congelato a zero) e il formato 12 ore rende ambigua la
 * lettura dell'ora 0. Il flag KERNAL a $02A6 distingue PAL da NTSC.
 * Il tempo di ciascun lato e' la somma dei segmenti chiusi + il
 * segmento corrente. */
static u32 seg_secs(u32 now)
{
    return (now - segT0) / jHz;
}

static u32 player_secs(void)
{
    return plSec + (segWho == SEG_PLAYER ? seg_secs((u32)clock()) : 0UL);
}

static u32 ai_secs(void)
{
    return aiSec + (segWho == SEG_AI ? seg_secs((u32)clock()) : 0UL);
}

/* chiude il segmento corrente (se diverso) e apre quello di who */
static void seg_open(u8 who)
{
    u32 now = (u32)clock();

    if (segWho == who) return;
    if (segWho == SEG_PLAYER) plSec += seg_secs(now);
    else                      aiSec += seg_secs(now);
    segWho = who;
    segT0 = now;
}

/* azzera entrambi i cronometri (nuova partita / replay / esercizio) */
static void timers_reset(void)
{
    jHz = PEEK(0x02A6) ? 50 : 60;    /* flag PAL/NTSC del KERNAL */
    plSec = aiSec = 0;
    segWho = SEG_PLAYER;
    segT0 = (u32)clock();
}

/* m:ss da secondi */
static void scr_putsn(u8 x, u8 y, const char *s, u8 maxc, u8 color)
{
    while (*s && maxc) {
        scr_put(x, y, to_screen(*s), color);
        x++;
        s++;
        maxc--;
    }
}

static void scr_time(u8 x, u8 y, u32 s, u8 color)
{
    unsigned int m = (unsigned int)((s / 60UL) % 100);
    char b[6];
    u8 i = 0;

    if (m >= 10) b[i++] = (char)('0' + m / 10);
    b[i++] = (char)('0' + (m % 10));
    b[i++] = ':';
    b[i++] = (char)('0' + ((s % 60UL) / 10UL));
    b[i++] = (char)('0' + (s % 10UL));
    b[i] = 0;
    scr_blank(x, y, 6, COLOR_BLACK);
    scr_puts(x, y, b, color);
}

static void show_timers(void)
{
    scr_puts(0, TIME_YOU_ROW, aiVsAi ? "AI1" : "YOU", COLOR_WHITE);
    scr_time(4, TIME_YOU_ROW, player_secs(), COLOR_WHITE);
    scr_puts(0, TIME_AI_ROW, aiVsAi ? "AI2" : "AI", COLOR_WHITE);
    scr_time(4, TIME_AI_ROW, ai_secs(), COLOR_WHITE);
}

/* ================================================================== */
/* pannello di stato                                                   */
/* ================================================================== */

static void put_msg(const char *s, u8 color)
{
    scr_puts(0, MSG_ROW, s, color);
}

/* tiene il messaggio a schermo per ~1,5 s (con i timer aggiornati):
 * senza, il prompt successivo lo cancella prima di renderlo leggibile */
static void msg_hold(void)
{
    u32 t = (u32)clock() + 90;
    while ((u32)clock() < t) show_timers();
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
}

/* avviso nella riga dedicata (scacco/patta reclamabile): usato anche dal
 * replay, dove il pannello AI/val/prof non si disegna (c'e' il nome della
 * partita sotto il titolo) */
static void show_check_note(void)
{
    if (checkFlag == 1) scr_puts(0, CHECK_ROW, "SCACCO!", COLOR_LIGHTRED);
    else if (checkFlag == 2) scr_puts(0, CHECK_ROW, "SCACCO!", COLOR_YELLOW);
    else if (drawNote == 1) scr_puts(0, CHECK_ROW, "50 MOSSE", COLOR_YELLOW);
    else if (drawNote == 2) scr_puts(0, CHECK_ROW, "RIPETIZIONE", COLOR_YELLOW);
    else scr_blank(0, CHECK_ROW, PANEL_W, COLOR_BLACK);
}

/* ---- bilancio materiale (come il menu di CHESS 2026) ---------------- */

/* pezzi rimasti per colore/tipo e materiale totale (u16: anche posizioni
 * custom con molte donne). Statici: ricalcolati sempre prima dell'uso. */
static u8  matRem[2][7];
static u16 matTot[2];

/* per ogni lato le lettere dei pezzi PERSI (P N B R Q); sotto, "bal" con
 * il saldo in punti (P=1, N/B=3, R=5, Q=9) della riga superiore. Le
 * etichette seguono i cronometri (TU/AI, AI1/AI2 in AI VS AI). */
static void show_material(void)
{
    static const char pch[7]  = { 0, 'P', 'N', 'B', 'R', 'Q', 0 };
    static const u8   pval[7] = { 0, 1, 3, 3, 5, 9, 0 };
    static const u8   pini[7] = { 0, 8, 2, 2, 2, 1, 0 };
    char buf[13];
    u8 colTop, colBot, ms, t, k, x, sq, p, n;
    s8 d;
    s16 bal;
    unsigned int ab;

    memset(matRem, 0, sizeof matRem);
    matTot[0] = matTot[1] = 0;
    for (sq = 0; sq < 64; sq++) {
        p = lboard[(u8)(((7 - (sq >> 3)) << 4) | (sq & 7))];
        if (p) {
            matRem[PC(p)][PT(p)]++;
            matTot[PC(p)] = (u16)(matTot[PC(p)] + pval[PT(p)]);
        }
    }

    colTop = (fameMode || aiVsAi) ? WHITE : humanColor;
    colBot = (u8)(1 - colTop);

    for (ms = 0; ms < 2; ms++) {
        const char *lab;
        u8 capCol;
        if (fameMode)                             /* replay: 2 lettere    */
            lab = ms ? fameB2 : fameW2;
        else if (ms) { lab = aiVsAi ? "AI2" : "AI"; }
        else         { lab = aiVsAi ? "AI1" : "TU"; }
        capCol = ms ? colTop : colBot;
        x = 0;
        while ((buf[x] = lab[x]) != 0) x++;
        buf[x++] = ':';
        for (t = 1; t <= 5; t++) {
            d = (s8)(pini[t] - matRem[capCol][t]);   /* negativo dopo
                                                        * promozioni */
            n = (u8)(d > 0 ? d : 0);
            for (k = 0; k < n && x < 12; k++)
                buf[x++] = pch[t];
        }
        while (x < 12) buf[x++] = ' ';   /* pad, niente scr_blank */
        buf[x] = 0;
        scr_puts(0, (u8)(MAT_YOU_ROW + ms), buf,
                 ms ? COLOR_LIGHTRED : COLOR_YELLOW);
    }

    /* saldo firmato dalla prospettiva della riga superiore (TU/AI1),
     * calcolato sul materiale totale (le promozioni contano): sempre col
     * segno. Formattato a mano con pad fisso: itoa non pulisce e le cifre
     * residue del saldo precedente restavano a schermo ("-11" poi "3"
     * diventava "3-1") */
    bal = (s16)(colTop == WHITE ? (s16)(matTot[0] - matTot[1])
                                : (s16)(matTot[1] - matTot[0]));
    x = 0;
    buf[x++] = 'b'; buf[x++] = 'a'; buf[x++] = 'l'; buf[x++] = ' ';
    if (bal < 0)      { buf[x++] = '-'; ab = (unsigned int)(-bal); }
    else if (bal > 0) { buf[x++] = '+'; ab = (unsigned int)bal; }
    else                ab = 0;
    if (ab >= 100) buf[x++] = (char)('0' + ab / 100);
    if (ab >= 10)  buf[x++] = (char)('0' + (ab / 10) % 10);
    buf[x++] = (char)('0' + ab % 10);
    while (x < 9) buf[x++] = ' ';
    buf[x] = 0;
    scr_puts(0, MAT_BAL_ROW, buf, COLOR_WHITE);
}

static void show_status(void)
{
    scr_blank(0, VAL_ROW, PANEL_W, COLOR_BLACK);
    scr_puts(0, VAL_ROW, "val", COLOR_WHITE);
    if (hasAiMove) {
        scr_snum(4, VAL_ROW, aiScore, COLOR_WHITE);
        scr_puts(10, VAL_ROW, "d", COLOR_WHITE);
        scr_unum(12, VAL_ROW, (unsigned int)aiDepth, COLOR_WHITE);
    }

    show_material();
    show_check_note();
}

/* ================================================================== */
/* SAN (notazione algebrica internazionale) sulla board locale         */
/* ================================================================== */

/* 1 = da `from` a `to` in linea retta (diag/straight) senza ostacoli */
static int san_slide(u8 from, u8 to, int diag, int straight)
{
    int df = (int)(to & 7) - (int)(from & 7);
    int dr = (int)(to >> 4) - (int)(from >> 4);
    int sf, sr, f, r;

    if (diag && dr != 0 && dr == df)          sf = (df > 0) - (df < 0), sr = 1;
    else if (diag && dr != 0 && dr == -df)    sf = (df > 0) - (df < 0), sr = -1;
    else if (straight && dr == 0 && df != 0)  sf = (df > 0) - (df < 0), sr = 0;
    else if (straight && df == 0 && dr != 0)  sf = 0, sr = (dr > 0) - (dr < 0);
    else return 0;

    f = (int)(from & 7) + sf;
    r = (int)(from >> 4) + sr;
    for (;;) {
        if (f == (int)(to & 7) && r == (int)(to >> 4)) return 1;
        if (lboard[(u8)((r << 4) | f)] != EMPTY) return 0;
        f += sf; r += sr;
    }
}

/* 1 = il pezzo su sq (stesso tipo) puo' raggiungere `to` pseudo-legalmente */
static int san_reaches(u8 sq, u8 to, u8 pt)
{
    int df = (int)(to & 7) - (int)(sq & 7);
    int dr = (int)(to >> 4) - (int)(sq >> 4);
    int adf = df < 0 ? -df : df, adr = dr < 0 ? -dr : dr;

    if (sq == to) return 0;
    if (lboard[to] != EMPTY && PT(lboard[to]) == KING) return 0;
    switch (pt) {
        case KNIGHT:  return (adf == 1 && adr == 2) || (adf == 2 && adr == 1);
        case BISHOP:  return san_slide(sq, to, 1, 0);
        case ROOK:    return san_slide(sq, to, 0, 1);
        case QUEEN:   return san_slide(sq, to, 1, 1);
        case KING:    return (adf <= 1 && adr <= 1);
        case PAWN: {
            int fwd = (PC(lboard[sq]) == WHITE) ? 1 : -1;
            int r0 = (int)(sq >> 4);
            if (df == 0 && dr == fwd && lboard[to] == EMPTY) return 1;
            if (df == 0 && dr == 2 * fwd && (r0 == 1 || r0 == 6) &&
                lboard[(u8)(sq + 16 * fwd)] == EMPTY && lboard[to] == EMPTY) return 1;
            if ((df == 1 || df == -1) && dr == fwd && lboard[to] != EMPTY) return 1;
            return 0;
        }
        default: return 0;
    }
}

/* SAN della mossa m (board locale PRIMA di applicarla), senza suffissi
 * +/#. buf >= 8 byte: il massimo e' "Qh4xe1" (7). */
static void san_of_move(u16 m, char *buf)
{
    u8 from = M_FROM(m), to = M_TO(m), pr = M_PROMO(m);
    u8 p = lboard[from], pt = PT(p), pc = PC(p);
    u8 others[16], no = 0, k;
    u8 r, f, sq;
    int pos = 0;
    int isEp = (pt == PAWN && (u8)to == (u8)lep && (to & 7) != (from & 7));
    int capture = (lboard[to] != EMPTY) || isEp;

    if (pt == KING && ((u8)(to - from) == 2 || (u8)(from - to) == 2)) {
        strcpy(buf, (to > from) ? "O-O" : "O-O-O");
        return;
    }
    if (pt == KING && (to & 0x70) == (from & 0x70) &&
        PT(lboard[to]) == ROOK && PC(lboard[to]) == pc) {
        strcpy(buf, ((to & 7) > (from & 7)) ? "O-O" : "O-O-O");
        return;
    }

    if (pt != PAWN) {
        /* altre case con un pezzo equivalente che puo' andare su `to`:
         * serve la disambiguazione (file, rank o entrambe) */
        for (r = 0; r < 8; r++)
            for (f = 0; f < 8; f++) {
                sq = (u8)((r << 4) | f);
                if (sq != from && PT(lboard[sq]) == pt && PC(lboard[sq]) == pc &&
                    san_reaches(sq, to, pt) && no < 16)
                    others[no++] = sq;
            }
        buf[pos++] = " PNBRQK"[pt];
        if (no) {
            int fSame = 0, rSame = 0;
            for (k = 0; k < no; k++) {
                if ((others[k] & 7) == (from & 7)) fSame = 1;
                if ((others[k] >> 4) == (from >> 4)) rSame = 1;
            }
            if (!fSame)      buf[pos++] = (char)('a' + (from & 7));
            else if (!rSame) buf[pos++] = (char)('1' + (from >> 4));
            else {
                buf[pos++] = (char)('a' + (from & 7));
                buf[pos++] = (char)('1' + (from >> 4));
            }
        }
        if (capture) buf[pos++] = 'x';
    } else if (capture) {
        buf[pos++] = (char)('a' + (from & 7));
        buf[pos++] = 'x';
    }

    buf[pos++] = (char)('a' + (to & 7));
    buf[pos++] = (char)('1' + (to >> 4));
    if (pt == PAWN && ((to >> 4) == 0 || (to >> 4) == 7)) {
        buf[pos++] = '=';
        buf[pos++] = "NBRQ"[pr];
    }
    buf[pos] = 0;
}

/* ================================================================== */
/* cronologia mosse (colonna sinistra): coppie SAN "12.Nf3 Nc6",        */
/* scorre sulle ultime 2*HIST_ROWS semimosse                           */
/* ================================================================== */

/* SAN della semimossa i nell'anello (i = indice assoluto nella partita);
 * usata anche da undo/resync mentre ricostruiscono la board */
static void hist_san_set(u16 i, const char *san)
{
    memcpy(histSan[i % HIST_SAN_N], san, 8);
}

static void hist_push(u16 m, const char *san)
{
    hist[(u16)(histN % HIST_SAN_N)] = m;
    hist_san_set(histN, san);
    histN++;
}

/* ultima semimossa applicata (0xFF00 se non ce ne sono) */
static u16 hist_last(void)
{
    return histN ? hist[(u16)((histN - 1) % HIST_SAN_N)] : 0;
}

/* copia clampata: al massimo maxc caratteri di s (SENza garanzia di NUL) */
static int line_put(char *line, int pos, const u8 *s, int max, int maxc)
{
    int i;
    for (i = 0; i < maxc && s[i] && pos < max; i++)
        line[pos++] = (char)s[i];
    return pos;
}

static void show_history(void)
{
    char line[9];
    u16 npairs, first, pn;
    u8 row, pos, num;

    scr_puts(0, HIST_HEAD, aiVsAi ? "MOSSE" : "MOSSE u=undo", COLOR_WHITE);
    if (fameMode) {
        /* replay: prime 3 lettere dei giocatori, colore del giocatore */
        scr_puts(0, HIST_COLROW, fameW3, COLOR_WHITE);
        scr_puts(7, HIST_COLROW, fameB3, COLOR_CYAN);
    } else {
        scr_puts(0, HIST_COLROW, aiVsAi ? "AI1" : "YOU", COLOR_WHITE);
        scr_puts(7, HIST_COLROW, aiVsAi ? "AI2" : "AI", COLOR_WHITE);
    }
    for (row = 0; row < HIST_ROWS; row++)
        scr_blank(0, HIST_ROW + row, PANEL_W, COLOR_BLACK);

    npairs = (u16)((histN + 1) >> 1);
    first = (npairs > HIST_ROWS) ? (u16)(npairs - HIST_ROWS) : 0;

    for (pn = first; pn < npairs; pn++) {
        row = (u8)(pn - first);
        pos = 0;
        num = (u8)(pn + 1);
        if (num >= 100) line[pos++] = (char)('0' + num / 100);
        if (num >= 10)  line[pos++] = (char)('0' + (num / 10) % 10);
        line[pos++] = (char)('0' + num % 10);
        line[pos++] = '.';
        pos = line_put(line, pos, histSan[(u16)((pn * 2) % HIST_SAN_N)],
                       sizeof(line) - 1, (int)(7 - pos));
        line[pos] = 0;
        scr_puts(0, HIST_ROW + row, line, COLOR_WHITE);
        if (pn * 2 + 1 < histN) {
            char rb[7];
            u8 k;
            for (k = 0; k < 6 && histSan[(u16)((pn * 2 + 1) % HIST_SAN_N)][k]; k++)
                rb[k] = (char)histSan[(u16)((pn * 2 + 1) % HIST_SAN_N)][k];
            rb[k] = 0;
            scr_puts(7, HIST_ROW + row, rb, COLOR_WHITE);
        }
    }
}

/* ================================================================== */
/* mossa del giocatore visibile subito                                 */
/* ================================================================== */

static void snap_save(u16 m)
{
    u8 i;
    snapN = move_touched(m, snapSq);
    for (i = 0; i < snapN; i++) snapPc[i] = lboard[snapSq[i]];
    snapLep = lep;
    snapSide = lside;
    snapH1 = h1;
    snapH2 = h2;
}

static void snap_restore(void)
{
    u8 i;
    for (i = 0; i < snapN; i++) lboard[snapSq[i]] = snapPc[i];
    lep = snapLep;
    lside = snapSide;
    h1 = snapH1;
    h2 = snapH2;
}

/* case toccate dall'ultima ui_apply_move: servono a ripristinare il
 * disegno dopo una mossa rifiutata dall'ESP32 (solo quelle, non tutta
 * la scacchiera) */
static u8 drawnSq[6];
static u8 drawnN;

/* applica una mossa alla copia locale e ridisegna SOLO le case toccate
 * (arrocco ed en passant compresi) */
static void ui_apply_move(u16 m)
{
    u8 from = M_FROM(m);
    u8 to = M_TO(m);
    u8 p = lboard[from];
    u8 t = PT(p);
    u8 pc = PC(p);
    u8 oh2 = h2;
    u8 capture = (u8)(lboard[to] != EMPTY);
    u8 rookFrom = 0xFF, rookTo = 0xFF, epCap = 0xFF, kingTo = 0xFF;

    if (t == KING && ((u8)(to - from) == 2 || (u8)(from - to) == 2)) {
        if (to > from) { rookFrom = (u8)(to + 1); rookTo = (u8)(to - 1); }
        else           { rookFrom = (u8)(to - 2); rookTo = (u8)(to + 1); }
        capture = 0;
    } else if (t == KING && PT(lboard[to]) == ROOK && PC(lboard[to]) == pc) {
        /* 960: re -> casa della propria torre; il re atterra su g/c */
        u8 wing = (u8)((to & 7) > (from & 7));
        rookFrom = to;
        rookTo = (u8)((from & 0x70) | (wing ? 5 : 3));
        kingTo = (u8)((from & 0x70) | (wing ? 6 : 2));
        capture = 0;
    } else if (t == PAWN && lboard[to] == EMPTY && (to & 7) != (from & 7)) {
        epCap = (u8)(to + (pc == WHITE ? -16 : 16));
        capture = 1;
    }

    apply_move_local(m);
    h1 = from;
    h2 = to;
    joyFrom = 0xFF;
    joyCursor = 0xFF;
    checkFlag = 0;
    drawNote = 0;
    sfx_move(capture);

    drawnN = 0;
    if (oh2 != 0xFF)      drawnSq[drawnN++] = oh2;
    drawnSq[drawnN++] = from;
    drawnSq[drawnN++] = to;
    if (rookFrom != 0xFF) { drawnSq[drawnN++] = rookFrom; drawnSq[drawnN++] = rookTo; }
    if (kingTo != 0xFF && kingTo != from) drawnSq[drawnN++] = kingTo;
    if (epCap != 0xFF)    drawnSq[drawnN++] = epCap;

    for (pc = 0; pc < drawnN; pc++)      /* pc riusato come indice */
        draw_square(drawnSq[pc]);

    scr_blank(0, CHECK_ROW, PANEL_W, COLOR_BLACK);   /* via il vecchio avviso */
}

/* ================================================================== */
/* input                                                               */
/* ================================================================== */

/* "e2e4", "e2-e4", "e2 e4", "e7e8q" -> mossa 16 bit (o MOVE_NONE).
 * La promozione di default e' la donna (solo per i pedoni che promuovono). */
static u16 parse_local(const char *s) {
    u8 f0, r0, f1, r1, promo = 3, isPromo;
    u8 p;

    while (*s == ' ') s++;
    if (*s >= 'a' && *s <= 'h')      f0 = (u8)(*s - 'a');
    else if (*s >= 'A' && *s <= 'H') f0 = (u8)(*s - 'A');
    else return MOVE_NONE;
    s++;
    if (*s < '1' || *s > '8') return MOVE_NONE;
    r0 = (u8)(*s - '1');
    s++;
    if (*s == '-' || *s == ' ') s++;
    if (*s >= 'a' && *s <= 'h')      f1 = (u8)(*s - 'a');
    else if (*s >= 'A' && *s <= 'H') f1 = (u8)(*s - 'A');
    else return MOVE_NONE;
    s++;
    if (*s < '1' || *s > '8') return MOVE_NONE;
    r1 = (u8)(*s - '1');
    s++;
    if (*s == '-' || *s == ' ') s++;
    if (*s) {
        if (*s == 'q' || *s == 'Q')      promo = 3;
        else if (*s == 'n' || *s == 'N') promo = 0;
        else if (*s == 'b' || *s == 'B') promo = 1;
        else if (*s == 'r' || *s == 'R') promo = 2;
        else return MOVE_NONE;
    }

    p = lboard[(u8)((r0 << 4) | f0)];
    isPromo = (u8)(PT(p) == PAWN && (r1 == 0 || r1 == 7));
    if (!isPromo) promo = 0;

    return MK_MOVE((u8)((r0 << 4) | f0),
                   (u8)((r1 << 4) | f1),
                   promo);
}

/* ------------------------------------------------------------------ */
/* joystick                                                            */
/* ------------------------------------------------------------------ */

#define JB_UP    0x01
#define JB_DOWN  0x02
#define JB_LEFT  0x04
#define JB_RIGHT 0x08
#define JB_FIRE  0x10

static u8 joy_read_raw(void)
{
    u8 p2 = (u8)((PEEK(0xDC00) ^ 0x1F) & 0x1F);
    u8 p1 = (u8)((PEEK(0xDC01) ^ 0x1F) & 0x1F);
    return p2 ? p2 : p1;   /* 1 = premuto */
}

/* stato interno di joy_poll a livello di file: joy_reset() lo riporta a
 * riposo dopo un'attesa di rilascio, altrimenti stable/holdT0 conservano
 * lo stato "tenuto" e l'auto-repeat riparte subito */
static u8 joyStable = 0;        /* ultimo stato stabile (debounced) */
static u8 joyCand = 0;          /* stato in stabilizzazione */
static u8 joyCandCnt = 0;
static u8 joyPrev = 0;
static u32 joyLastTick = 0;
static u32 joyHoldT0 = 0;       /* inizio della tenuta dello stato stabile */
static u32 joyLastRep = 0;      /* ultimo auto-repeat */

static void joy_reset(void)
{
    joyStable = joyCand = joyCandCnt = joyPrev = 0;
    joyLastTick = joyHoldT0 = joyLastRep = (u32)clock();
}

/* attende il rilascio fisico dei bottoni in mask con debounce a jiffy:
 * servono REL_JIFFY jiffy consecutivi con nessun bottone premuto (il
 * rimbalzo produce letture a intermittenza anche col bastone fermo) */
#define REL_JIFFY 4
static void joy_wait_release(u8 mask)
{
    u8 cnt = 0;
    u32 last = (u32)clock();
    for (;;) {
        u32 now = (u32)clock();
        if (now != last) {
            last = now;
            if (joy_read_raw() & mask) cnt = 0;
            else if (cnt < REL_JIFFY) cnt++;
            if (cnt >= REL_JIFFY) break;
        }
    }
    joy_reset();
}

static u8 joy_poll(void)
{
    u32 now = (u32)clock();
    u8 raw = joy_read_raw();
    u8 e;

    if (raw != joyCand) {
        joyCand = raw;
        joyCandCnt = 0;
    }
    if (now != joyLastTick) {
        joyLastTick = now;
        if (joyCandCnt < 2) joyCandCnt++;
        if (joyCandCnt == 2 && joyStable != joyCand) {
            joyStable = joyCand;    /* nuovo stato stabile: reset del repeat */
            joyHoldT0 = now;
            joyLastRep = now;
        }
    }

    e = (u8)(joyStable & (joyStable ^ joyPrev));  /* press: nuovo evento */
    joyPrev = joyStable;
    if (e) return e;

    /* auto-repeat delle direzioni se tenute (non con il fire premuto):
     * dopo ~1/4 s di tenuta, un passo ogni ~2 jiffy */
    if (!(joyStable & JB_FIRE) && (joyStable & 0x0F) &&
        now - joyHoldT0 > 15 && now - joyLastRep >= 2) {
        joyLastRep = now;
        return (u8)(joyStable & 0x0F);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* selettore di menu a cursore                                         */
/* ------------------------------------------------------------------ */

/* eventi restituiti da menu_nav */
#define MENU_SEL    0       /* fire (o RETURN): voce confermata */
#define MENU_BACK   1       /* '.' o RUN-STOP: indietro          */
#define MENU_LEFT   2       /* sinistra: pagina indietro         */
#define MENU_RIGHT  3       /* destra o SPAZIO: pagina avanti    */

typedef void (*menu_draw_t)(u8 idx, u8 selected);

/* cursore su nItems voci (riga y = ys[i]): su/giu muovono con ricircolo
 * (joystick o tasti CRSR), fire conferma, '.'/RUN-STOP esce, sinistra/
 * destra tornano al chiamante (pagine). Il chiamante ridisegna la voce i
 * tramite draw (selected = 1 con cursore, 0 senza). */
static u8 menu_nav(u8 nItems, const u8 *ys, u8 *sel, menu_draw_t draw)
{
    u8 cur = *sel;

    draw(cur, 1);
    for (;;) {
        int c;
        u8 e, nxt;

        if (kbhit()) {
            c = cgetc();
            switch (c) {
                case 0x11: e = JB_DOWN;  break;   /* CRSR giu'  */
                case 0x91: e = JB_UP;    break;   /* CRSR su    */
                case 0x1D: e = JB_RIGHT; break;   /* CRSR destra*/
                case 0x9D: e = JB_LEFT;  break;   /* CRSR sinistra*/
                case 13: case 10: e = JB_FIRE; break;
                case ' ':  e = JB_RIGHT; break;   /* SPAZIO = pagina */
                case 3: case '.': return MENU_BACK;
                default:  continue;
            }
        } else {
            e = joy_poll();
            if (!e) continue;
            if (e & (JB_LEFT | JB_RIGHT)) {
                /* cambio pagina: attende il rilascio reale (debounced) e
                 * azzera lo stato di joy_poll: il rimbalzo fa leggere 0
                 * col bastone ancora tenuto e l'auto-repeat, partendo da
                 * stable/holdT0 vecchi, risparmierebbe altre pagine */
                joy_wait_release((u8)(JB_LEFT | JB_RIGHT));
            }
        }

        if (e & JB_FIRE)  { *sel = cur; return MENU_SEL; }
        if (e & JB_LEFT)  return MENU_LEFT;
        if (e & JB_RIGHT) return MENU_RIGHT;

        nxt = cur;
        if (e & JB_UP)   nxt = (u8)((cur + nItems - 1) % nItems);
        if (e & JB_DOWN) nxt = (u8)((cur + 1) % nItems);
        if (nxt != cur) {
            draw(cur, 0);
            cur = nxt;
            draw(cur, 1);
        }
    }
}

static u16 move_from_squares(u8 from, u8 to)
{
    char s[6];

    s[0] = (char)('a' + (from & 7));
    s[1] = (char)('1' + (from >> 4));
    s[2] = (char)('a' + (to & 7));
    s[3] = (char)('1' + (to >> 4));
    s[4] = 'q';                 /* promozione default: la valida l'ESP32 */
    s[5] = 0;
    return parse_local(s);
}

/* obiettivo dell'esercizio sul MSG_ROW: richiamata a ogni ingresso in
 * get_human_move (che prima lo svuota); in partita normale non fa nulla */
static void show_goal(void)
{
    if (exActive == 0xFF) return;
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
    scr_puts(0, MSG_ROW, exGoal[exActive], COL_TITLE);
}

/* soluzione dell'esercizio ('v'): prima parte sul PROMPT_ROW dopo "SOL:"
 * (fino a 9 caratteri, spezzata preferibilmente su uno spazio), resto sul
 * MSG_ROW; i mati hanno al piu' 3 semimosse, quindi entrano. Sugli
 * esercizi tecnici non c'e' una linea fissa: tocca trovarla. Resta a
 * schermo finche' non si preme un tasto, poi si riparte dal prompt. */
static void show_solution(void)
{
    const char *s;
    char part2[14];
    u8 len = 0, brk, i, l2;

    if (exActive == 0xFF) return;
    s = exSol[exActive];
    if (s[0] == '-') {
        put_msg("TROVALA TU!", COL_TITLE);
        return;
    }
    while (s[len]) len++;

    brk = (u8)((len <= 9) ? len : 9);
    for (i = 0; i < brk; i++)
        if (s[i] == ' ') { brk = i; break; }
    l2 = 0;
    if (brk < len) {
        l2 = (u8)(len - brk - 1);
        if (l2 > 13) l2 = 13;
        for (i = 0; i < l2; i++)
            part2[i] = s[brk + 1 + i];
    }
    part2[l2] = 0;

    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
    scr_puts(0, PROMPT_ROW, "SOL:", COLOR_WHITE);
    {
        char part1[10];
        for (i = 0; i < brk; i++) part1[i] = s[i];
        part1[brk] = 0;
        scr_puts(4, PROMPT_ROW, part1, COLOR_YELLOW);
    }
    if (brk < len) scr_puts(0, MSG_ROW, part2, COLOR_YELLOW);
    (void)cgetc();
}

/* input della mossa umana: tastiera (e2e4) oppure joystick (cursore).
   Ritorna la mossa scelta, MOVE_UNDO per 'u', MOVE_SOL per 'v',
   MOVE_NONE per uscire. */
static u16 get_human_move(void)
{
    char kb[8];
    u8 klen = 0;
    u8 r, f, sq, e;
    u32 lastJfy;
    int c;

    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
    scr_puts(0, PROMPT_ROW, "MOSSA:", COLOR_WHITE);
    show_goal();

    joyCursor = find_king(lside);
    joyFrom = 0xFF;
    paint_sq(joyCursor);

    lastJfy = (u32)clock();
    for (;;) {
        if ((u32)clock() != lastJfy) {      /* timer giocatore live */
            lastJfy = (u32)clock();
            show_timers();
        }

        if (kbhit()) {
            c = cgetc();
            if (c == 'u' || c == 'U') return MOVE_UNDO;   /* undo immediato */
            if ((c == 'v' || c == 'V') && exActive != 0xFF)
                return MOVE_SOL;                          /* soluzione esercizio */
            if (c == 13 || c == 10) {
                u16 mv;
                if (klen == 0) continue;
                kb[klen] = 0;
                mv = parse_local(kb);
                if (mv != MOVE_NONE) return mv;
                put_msg("MOSSA ERRATA", COLOR_LIGHTRED);
                sfx_error();
                while (klen) {
                    klen--;
                    scr_put((u8)(KB_COL + klen), PROMPT_ROW, 0x20, COLOR_WHITE);
                }
                continue;
            }
            if (c == 20 || c == 8) {
                if (klen) {
                    klen--;
                    scr_put((u8)(KB_COL + klen), PROMPT_ROW, 0x20, COLOR_WHITE);
                }
                continue;
            }
            if (c == 3 || c == '.' || c == 'q' || c == 'Q') return MOVE_NONE;
            if (klen < 5) {
                scr_put((u8)(KB_COL + klen), PROMPT_ROW, to_screen((char)c), COLOR_WHITE);
                kb[klen++] = (char)c;
            }
        } else {
            e = joy_poll();
            if (!e) continue;

            r = (u8)(joyCursor >> 4);
            f = (u8)(joyCursor & 7);
            if ((e & JB_UP)    && (flip ? r > 0 : r < 7)) r = (u8)(r + (flip ? -1 : 1));
            if ((e & JB_DOWN)  && (flip ? r < 7 : r > 0)) r = (u8)(r + (flip ? 1 : -1));
            if ((e & JB_LEFT)  && (flip ? f < 7 : f > 0)) f = (u8)(f + (flip ? 1 : -1));
            if ((e & JB_RIGHT) && (flip ? f > 0 : f < 7)) f = (u8)(f + (flip ? -1 : 1));
            sq = (u8)((r << 4) | f);

            if (sq != joyCursor) {
                u8 old = joyCursor;
                joyCursor = sq;
                paint_sq(old);
                paint_sq(joyCursor);
            }

            if (e & JB_FIRE) {
                if (joyFrom == 0xFF) {
                    if (lboard[joyCursor] && PC(lboard[joyCursor]) == lside) {
                        joyFrom = joyCursor;
                        paint_sq(joyFrom);
                    } else {
                        put_msg("PEZZO NON TUO", COLOR_LIGHTRED);
                        sfx_error();
                    }
                } else {
                    u16 mv = move_from_squares(joyFrom, joyCursor);
                    if (mv != MOVE_NONE) return mv;
                    put_msg("MOSSA ERRATA", COLOR_LIGHTRED);
                    sfx_error();
                    {
                        u8 oldFrom = joyFrom;
                        joyFrom = 0xFF;
                        if (lboard[joyCursor] && PC(lboard[joyCursor]) == lside)
                            joyFrom = joyCursor;
                        if (oldFrom != joyCursor) paint_sq(oldFrom);
                        paint_sq(joyCursor);
                    }
                }
            }
        }
    }
}

/* ================================================================== */
/* protocollo                                                          */
/* ================================================================== */

/* Errore di collegamento: svuota il buffer e segnala; il chiamante decide
 * se provare a risincronizzare o uscire. */
static void link_error(void) {
    comm_rx_flush();
    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
    put_msg("ERRORE LINK", COLOR_LIGHTRED);
    scr_puts(0, OVER_KEY_ROW, "PREMI TASTO", COLOR_WHITE);
    (void)cgetc();
    scr_blank(0, OVER_KEY_ROW, PANEL_W, COLOR_BLACK);
}

#define DRAIN_GAP_JFY 3u        /* ~50 ms di attesa per passata (jiffy 60 Hz) */
#define DRAIN_GUARD   20000u    /* tetto di poll se il clock non ticchetta */

/* Consuma i byte gia' arrivati + una coda in volo: due passate di poll
 * separate da ~50 ms misurati sul jiffy clock (clock() = RDTIM). ~100 ms in
 * tutto; il tetto DRAIN_GUARD copre il caso di clock fermo.
 * Prima il ritardo era "a loop contato" (2 x 40000 iterazioni = 7,1 s
 * misurati in VICE): un workaround per il clock creduto morto, che in
 * realta' era solo il byte sbagliato ($A0 invece di $A2, vedi BUGS.md).
 * Contatore a schermo (x=8, MSG_ROW) e limite FLOOD: se arrivano piu' di
 * 200 byte l'ESP32 trasmette senza sosta e il drain non finirebbe mai. */
static void drain_link(void) {
    u16 n = 0, guard;
    u8 pass;
    for (pass = 0; pass < 2; pass++) {
        u32 deadline = (u32)clock() + DRAIN_GAP_JFY;
        guard = 0;
        while ((u32)clock() < deadline && ++guard < DRAIN_GUARD) {
            int b = comm_rx_poll();
            if (b < 0) continue;
            n++;
            scr_unum(8, MSG_ROW, n, COLOR_YELLOW);
            if (n > 200) { put_msg("FLOOD", COLOR_LIGHTRED); return; }
        }
    }
    /* via il contatore: resta scritto sotto "PENSO..." alla partita
     * successiva (solo FLOOD resta visibile: e' un vero allarme) */
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
}

/* Ritorna 1 se e' arrivato l'ACK, 0 su timeout/errore. La consegna dei
 * comandi e' affidabile (tx con ack): se l'ACK si perde il comando e'
 * comunque stato eseguito dall'ESP32. */
static unsigned char wait_ack(void) {
    return (comm_rx_byte(RX_TIMEOUT_CMD) == RSP_ACK) ? 1 : 0;
}

/* Ritorna 0 ok, -1 su errore di trasmissione. */
static int send_move(u16 m) {
    if (comm_tx_byte(CMD_MOVE) != 0) return -1;
    if (comm_tx_byte((unsigned char)(m & 0xFF)) != 0) return -1;
    if (comm_tx_byte((unsigned char)((m >> 8) & 0xFF)) != 0) return -1;
    return 0;
}

/* Attende il primo byte di risposta aggiornando il timer dell'AI; usato
 * quando l'ESP32 puo' impiegarci il tempo del think. Ritorna il byte,
 * -1 su deadline scaduta.
 * Usa comm_rx_poll (mai il flush di comm_rx_byte): il flush ripetuto ad
 * ogni timeout puo' buttare via il byte che arriva proprio nella finestra
 * tra l'ultimo controllo e lo svuotamento (~30us per poll) ed era la
 * causa di LINK ERROR sporadici a partita avanzata. */
/* Attende il primo byte di risposta aggiornando il timer dell'AI; usato
 * quando l'ESP32 puo' impiegarci il tempo del think. Ritorna il byte,
 * -1 su deadline scaduta.
 * Usa comm_rx_poll (mai il flush di comm_rx_byte): il flush ripetuto ad
 * ogni timeout puo' buttare via il byte che arriva proprio nella finestra
 * tra l'ultimo controllo e lo svuotamento (~30us per poll) ed era la
 * causa di LINK ERROR sporadici a partita avanzata.
 * Con rspQ a 1 (AI VS AI) la tastiera viene consumata: 'q' (o '.'/
 * RUN-STOP) interrompe lo spettacolo e ritorna -2. */
static u8 rspQ;
static int wait_rsp(void) {
    u32 deadline = (u32)clock() + MS_TO_JFY(RX_TIMEOUT_CMD);
    u32 lastJfy = (u32)clock();
    int r;

    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_puts(0, PROMPT_ROW, "PENSO...", COLOR_WHITE);
    for (;;) {
        r = comm_rx_poll();
        if (r >= 0) return r;
        if (rspQ && kbhit()) {
            int c = cgetc();
            if (c == 'q' || c == 'Q' || c == 3 || c == '.') return -2;
        }
        if ((u32)clock() != lastJfy) {
            lastJfy = (u32)clock();
            show_timers();
            if (lastJfy >= deadline) return -1;
        }
    }
}

/* Legge reason/winner di GAME_OVER. Ritorna 1 ok, 0 su timeout. */
static unsigned char read_over_tail(unsigned char *reason, unsigned char *winner) {
    int r = comm_rx_byte(RX_TIMEOUT_BYTE);
    int w = comm_rx_byte(RX_TIMEOUT_BYTE);
    if (r < 0 || w < 0) { link_error(); return 0; }
    *reason = (unsigned char)r;
    *winner = (unsigned char)w;
    return 1;
}

/* Mostra il risultato; l'unica via d'uscita e' Q, che riporta al menu
 * principale. Il chiamante sa che dopo show_game_over si torna al menu. */
static void show_game_over(u8 reason, u8 winner) {
    static const char *rtxt[5] = {
        "SCACCO MATTO", "STALLO", "150 MOSSE", "RIPETIZIONE", "MATERIALE"
    };
    char c;

    sfx_gameover();
    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, OVER_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, OVER_WHO_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, OVER_KEY_ROW, PANEL_W, COLOR_BLACK);

    if (reason >= 1 && reason <= 5)
        scr_puts(0, OVER_ROW, rtxt[reason - 1], COLOR_YELLOW);
    else
        scr_puts(0, OVER_ROW, "FINE PARTITA", COLOR_YELLOW);
    if (reason == OVER_MATE || (reason == 0 && winner != WINNER_DRAW))
        scr_puts(0, OVER_WHO_ROW,
                 winner == WINNER_WHITE ? "BIANCO VINCE" : "NERO VINCE", COLOR_YELLOW);
    else
        scr_puts(0, OVER_WHO_ROW, "PATTA", COLOR_YELLOW);
    scr_puts(0, OVER_KEY_ROW, "Q=MENU", COLOR_WHITE);

    for (;;) {
        c = cgetc();
        if (c == 'q' || c == 'Q') return;
    }
}

/* Legge il payload di BEST_MOVE (il byte RSP_BEST_MOVE e' gia' stato letto),
 * applica la mossa del computer e aggiorna pannello e timer.
 * NOTA: la mossa dell'umano e' gia' stata applicata e mostrata: qui si
 * applica SOLO la mossa del computer.
 * Ritorna 1 se la partita e' finita, 0 se prosegue, 2 su errore di link. */
static unsigned char recv_best_payload(void) {
    u16 m;
    int b, score;
    unsigned char depth, flags, reason, winner;

    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    m = (u16)b;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    m |= (u16)b << 8;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    score = b;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    score |= b << 8;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    depth = (unsigned char)b;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
    flags = (unsigned char)b;

    aiScore = (s16)score;
    aiDepth = depth;

    san_of_move(m, pendSan);          /* SAN: board PRIMA della mossa */
    ui_apply_move(m);
    hist_push(m, (const char *)pendSan);
    show_history();

    /* DOPO ui_apply_move: la mossa azzera checkFlag/drawNote, il flag del
     * protocollo deve quindi venir applicato dopo (era il bug dello
     * "SCACCO!" che non compariva quando eri tu sotto scacco) */
    checkFlag = (u8)(flags & F_CHECK);
    if (flags & F_DRAW50)       drawNote = 1;
    else if (flags & F_DRAWREP) drawNote = 2;

    hasAiMove = 1;

    show_status();
    show_timers();
    if (checkFlag) sfx_check();

    if (flags & F_GAMEOVER) {
        if (!read_over_tail(&reason, &winner)) return 2;
        show_game_over(reason, winner);
        return 1;
    }
    return 0;
}

/* Legge la risposta del computer a NEW_GAME/GO (dopo l'eventuale ACK).
 * Ritorna 0 ok, 1 partita finita (mostrato il risultato, l'utente ha
 * premuto Q), 2 errore di link. */
static unsigned char recv_engine_move(void) {
    int r;
    unsigned char reason, winner;

    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, MSG_ROW, 12, COLOR_BLACK);      /* via la scritta THINKING */
    r = wait_rsp();
    if (r < 0) { link_error(); return 2; }
    scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
    if (r == RSP_BEST_MOVE) return recv_best_payload();
    if (r == RSP_GAME_OVER) {
        if (!read_over_tail(&reason, &winner)) return 2;
        show_game_over(reason, winner);
        return 1;
    }
    link_error();
    return 2;
}

/* Manda NEW_GAME e, se l'umano e' nero, consuma l'apertura del computer.
 * Ricostruisce anche la board locale e azzera timer e pannello.
 * Ritorna 0 ok, 1 partita finita subito, 2 errore di link. */
static unsigned char start_new_game(void) {
    game_reset_local();
    new_board_local();
    draw_board();

    drain_link();
    if (comm_tx_byte(CMD_NEW_GAME) != 0) { link_error(); return 2; }
    (void)wait_ack();
    show_history();
    show_status();
    if (humanColor != BLACK) return 0;
    return recv_engine_move();
}

/* Riceve RSP_HIST e ricostruisce board + anello mosse/SAN applicando le
 * semimosse in streaming (nessun buffer completo: la storia vera sta
 * nell'ESP32). Usata da resync e undo. Ritorna 1 ok, 0 su errore link. */
static unsigned char hist_recv(void) {
    u16 n, i, m;
    int b;

    b = comm_rx_byte(RX_TIMEOUT_BYTE);
    if (b != RSP_HIST) return 0;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) return 0;
    n = (u16)b;
    b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) return 0;
    n |= (u16)b << 8;

    histN = 0;
    if (exActive != 0xFF)      ex_load_local(exActive);
    else if (customActive)     custom_load_local();
    else                       new_board_local();
    for (i = 0; i < n; i++) {
        b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) return 0;
        m = (u16)b;
        b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) return 0;
        m |= (u16)b << 8;
        san_of_move(m, pendSan);      /* board PRIMA della mossa */
        apply_move_local(m);
        hist_push(m, (const char *)pendSan);
    }
    if (histN) {
        h1 = M_FROM(hist_last());
        h2 = M_TO(hist_last());
    } else {
        h1 = h2 = 0xFF;
    }
    hasAiMove = 0;
    checkFlag = 0;
    drawNote = 0;
    joyFrom = 0xFF;
    joyCursor = 0xFF;
    return 1;
}

/* Riallinea la UI allo stato vero dell'ESP32 senza buttare la partita:
 * (ri)invia colore e livello (copre anche un reboot dell'ESP32), chiede lo
 * storico mosse (GET_HIST) e ricostruisce la board locale; se dopo il resync
 * tocca al computer lo fa muovere (GO).
 * Ritorna 1 se la partita puo' continuare, 0 su errore di link. */
static unsigned char resync_board(void) {
    drain_link();
    if (comm_tx_byte(CMD_SET_COLOR) != 0 ||
        comm_tx_byte(humanColor) != 0) return 0;
    (void)wait_ack();
    if (comm_tx_byte(CMD_SET_LEVEL) != 0 ||
        comm_tx_byte(level) != 0) return 0;
    (void)wait_ack();
    if (comm_tx_byte(CMD_GET_HIST) != 0) return 0;
    if (!hist_recv()) { link_error(); return 0; }
    draw_board();
    show_history();
    show_status();
    show_timers();

    if (lside != humanColor) {            /* tocca al computer: falla muovere */
        if (comm_tx_byte(CMD_GO) != 0) { link_error(); return 0; }
        if (recv_engine_move() == 2) return 0;
    }
    return 1;
}

/* Recupero automatico SENZA interrompere la partita: un byte perso in volo
 * non deve piu' mostrare LINK ERROR (sintomo su hardware: dopo ~20 mosse).
 * Prova un resync silenzioso (drain + colore/livello + GET_HIST: la board
 * viene ricostruita dallo stato vero dell'ESP32); solo se anche il resync
 * fallisce mostra LINK ERROR. Ritorna 1 se la partita puo' continuare. */
static unsigned char recover_link(void) {
    if (resync_board()) {
        scr_blank(0, MSG_ROW, PANEL_W, COLOR_BLACK);   /* via il contatore drain */
        return 1;
    }
    link_error();
    return 0;
}

/* Case toccate da una semimossa RITRATTA, per il ridisegno selettivo.
 * La board deve essere nello stato PRECEDENTE alla mossa (decodifica
 * arrocco/en passant); per la mossa dell'AI vale anche la board
 * precedente alla mossa umana che l'ha seguita: le case di re e torri
 * dell'AI non cambiano per una mossa dell'umano (salvo cattura,
 * incompatibile con l'arrocco che l'AI giocerebbe dopo). Riempie out e
 * ritorna quante case aggiunte (max 4). */
static u8 move_touched(u16 m, u8 *out)
{
    u8 from = M_FROM(m), to = M_TO(m);
    u8 p = lboard[from], t = PT(p), pc = PC(p);
    u8 rn = 0;

    out[rn++] = from;
    out[rn++] = to;
    if (t == KING && ((u8)(to - from) == 2 || (u8)(from - to) == 2)) {
        if (to > from) { out[rn++] = (u8)(to + 1); out[rn++] = (u8)(to - 1); }
        else           { out[rn++] = (u8)(to - 2); out[rn++] = (u8)(to + 1); }
    } else if (t == KING && PT(lboard[to]) == ROOK && PC(lboard[to]) == pc) {
        u8 wing = (u8)((to & 7) > (from & 7));
        out[rn++] = to;                               /* casa torre */
        out[rn++] = (u8)((from & 0x70) | (wing ? 5 : 3));
        out[rn++] = (u8)((from & 0x70) | (wing ? 6 : 2));
    } else if (t == PAWN && lboard[to] == EMPTY && (to & 7) != (from & 7)) {
        out[rn++] = (u8)(to + (pc == WHITE ? -16 : 16));      /* ep */
    }
    return rn;
}

/* Ritorna 0 ok, 1 se il collegamento e' morto (game_loop torna al menu). */
static unsigned char do_undo(void) {
    u16 mAI, mHu;
    u8 redraw[12];
    u8 rn = 0, i;
    u8 prevH1 = h1, prevH2 = h2;

    if (histN < 2) {
        put_msg("NIENTE UNDO", COLOR_LIGHTRED);
        sfx_error();
        return 0;
    }
    /* ultime due semimosse (l'undo le annulla entrambe): mAI = risposta
     * dell'AI, mHu = mossa dell'umano che l'ha preceduta */
    mAI = hist_last();
    mHu = hist[(u16)((histN - 2) % HIST_SAN_N)];

    if (comm_tx_byte(CMD_UNDO) != 0)
        return recover_link() ? 0 : 1;
    (void)wait_ack();

    /* la board ricostruita e' quella vera dell'ESP32: chiede lo storico e
     * riapplica le semimosse in streaming (niente replay locale). La board
     * ricostruita e' lo stato PRECEDENTE a mHu, ed e' anche precedente a
     * mAI per le case di re/torri/pedone dell'AI: la decodifica vale per
     * entrambe (v. move_touched) */
    if (comm_tx_byte(CMD_GET_HIST) != 0)
        return recover_link() ? 0 : 1;
    if (!hist_recv())
        return recover_link() ? 0 : 1;

    rn += move_touched(mAI, redraw + rn);
    rn += move_touched(mHu, redraw + rn);
    /* evidenziazioni: vecchie (ultimi due pezzi mossi) e nuove (l'ultima
     * mossa rimasta in storia); draw_square usa lo stato corrente di
     * h1/h2/joyFrom/joyCursor */
    for (i = 0; i < rn; i++) draw_square(redraw[i]);
    paint_sq(prevH1);
    paint_sq(prevH2);
    paint_sq(h1);
    paint_sq(h2);
    show_history();
    show_status();
    show_timers();
    return 0;
}

/* ================================================================== */
/* partite famose: replay con l'archivio dell'ESP32                    */
/* ================================================================== */

/* Sottomenu: 3 pagine da 10 a tutto schermo; il cursore si muove con
 * su/giu del joystick e si conferma con fire; sinistra/destra (o SPAZIO)
 * cambiano pagina, '.' o RUN-STOP indietro. Ritorna 0..FAME_N-1 o 0xFF
 * se l'utente ripensa. */
static u8 famePage;                    /* pagina corrente (per fame_item_draw) */

static void fame_item_draw(u8 i, u8 selected)
{
    u8 first = (u8)(famePage * FAME_PER_PAGE);

    if ((u8)(first + i) < FAME_N)
        list_item((u8)(3 + LIST_STEP * i), selected, fameLabel[first + i]);
}

static void fame_draw(u8 page)
{
    u8 i, first = (u8)(page * FAME_PER_PAGE), cnt = FAME_PER_PAGE;

    if ((u8)(first + cnt) > FAME_N) cnt = (u8)(FAME_N - first);
    list_header("PARTITE FAMOSE", "SU/GIU=VOCE  SIN/DES=PAGINA .=INDIETRO");
    scr_put(37, 0, to_screen((char)('1' + page)), COL_HINT);
    scr_put(38, 0, to_screen('/'), COL_HINT);
    scr_put(39, 0, to_screen((char)('0' + FAME_PAGES)), COL_HINT);
    for (i = 0; i < cnt; i++)
        fame_item_draw(i, 0);
}

static u8 ask_fame(void)
{
    static const u8 ys[FAME_PER_PAGE] = { 3, 5, 7, 9, 11, 13, 15, 17, 19, 21 };
    u8 page = 0, sel = 0, n;

    famePage = 0;
    fame_draw(page);
    for (;;) {
        u8 first = (u8)(page * FAME_PER_PAGE);

        n = (u8)(FAME_N - first);
        if (n > FAME_PER_PAGE) n = FAME_PER_PAGE;
        if (sel >= n) sel = (u8)(n - 1);

        switch (menu_nav(n, ys, &sel, fame_item_draw)) {
            case MENU_SEL:
                return (u8)(first + sel);
            case MENU_RIGHT:
                page = (u8)((page + 1) % FAME_PAGES);
                break;
            case MENU_LEFT:
                page = (u8)((page + FAME_PAGES - 1) % FAME_PAGES);
                break;
            default:                        /* MENU_BACK */
                return 0xFF;
        }
        famePage = page;
        sel = 0;
        fame_draw(page);
    }
}

/* L'etichetta e' "BIANCO-NERO anno game": i nomi per intero e la data
 * (anno e numero di gara) stanno sotto "ESP32CHESS" nelle righe dei
 * cronometri/valutazione, libere nel replay (niente nomi su MOVE_ROW e
 * sull'ultima riga). Bianco = fino al primo '-', nero dal '-' fino allo
 * spazio, il resto e' la data. Colori: bianco=bianco, nero=cyan,
 * data=grigio. */
static void fame_show_name(u8 idx)
{
    const char *s = fameLabel[idx];
    u8 i = 0, j;

    fameMode = 1;
    for (j = 0; j < 14; j++) { fameW[j] = 0; fameB[j] = 0; }
    fameW[14] = fameB[14] = 0;
    for (j = 0; j < 10; j++) fameDate[j] = 0;

    while (s[i] && s[i] != '-' && i < 14) { fameW[i] = s[i]; i++; }
    if (s[i] == '-') i++;
    while (s[i] == ' ') i++;
    for (j = 0; s[i] && s[i] != ' ' && j < 14; i++) fameB[j++] = s[i];
    while (s[i] == ' ') i++;                       /* resto = data/gara */
    for (j = 0; s[i] && j < 10; i++) fameDate[j++] = s[i];

    for (j = 0; j < 3; j++) {
        fameW3[j] = fameW[j];                      /* nomi piu' corti di 3 */
        fameB3[j] = fameB[j];                      /* non esistono (TAL)   */
    }
    fameW3[3] = fameB3[3] = 0;
    fameW2[0] = fameW[0]; fameW2[1] = fameW[1]; fameW2[2] = 0;
    fameB2[0] = fameB[0]; fameB2[1] = fameB[1]; fameB2[2] = 0;

    /* niente nomi su MOVE_ROW e sull'ultima riga del pannello */
    scr_blank(0, MOVE_ROW, PANEL_W, COLOR_BLACK);
    scr_blank(0, OVER_KEY_ROW, PANEL_W, COLOR_BLACK);

    scr_putsn(0, TIME_YOU_ROW, fameW, PANEL_W, COLOR_WHITE);
    scr_putsn(0, TIME_AI_ROW, fameB, PANEL_W, COLOR_CYAN);
    scr_puts(0, VAL_ROW, fameDate, COL_HINT);
}

/* evento nel replay: 1 = avanti (joystick destra / CRSR), 2 = indietro
 * (sinistra / CRSR), 0 = esci verso il menu (Q, '.' o RUN-STOP) */
static u8 wait_replay_event(void)
{
    for (;;) {
        if (kbhit()) {
            int c = cgetc();
            if (c == 0x1D) return 1;
            if (c == 0x9D) return 2;
            if (c == 'q' || c == 'Q' || c == 3 || c == '.') return 0;
            continue;
        } else {
            u8 e = joy_poll();
            if (e & JB_RIGHT) return 1;
            if (e & JB_LEFT)  return 2;
        }
    }
}

/* Riproduce la partita idx dell'archivio ESP32: solo avanzamento MANUALE,
 * joystick destra = semimossa avanti, sinistra = semimossa indietro.
 * Q, '.' o RUN-STOP escono verso il menu principale.
 * Ritorna 1 se si torna al menu, 0 se il link e' morto. */
static u8 replay_loop(u8 idx)
{
    u16 k;
    int b;

    histN = 0;
    new_board_local();
    h1 = h2 = 0xFF;
    hasAiMove = 0;
    checkFlag = 0;
    drawNote = 0;
    joyFrom = 0xFF;
    joyCursor = 0xFF;
    draw_board();
    fame_show_name(idx);
    show_history();
    show_material();

    drain_link();
    if (comm_tx_byte(CMD_FAME_LOAD) != 0 || comm_tx_byte(idx) != 0) {
        link_error(); return 2;
    }
    (void)wait_ack();
    /* n lo + n hi: il conteggio vero lo tiene k */
    (void)comm_rx_byte(RX_TIMEOUT_BYTE);
    (void)comm_rx_byte(RX_TIMEOUT_BYTE);
    k = 0;                          /* semimosse gia' applicate */

    for (;;) {
        u8 ev = wait_replay_event();

        if (ev == 0) {              /* Q: menu (rimetti il firmware in attesa) */
            if (comm_tx_byte(CMD_QUIT) == 0) (void)wait_ack();
            return 1;
        }
        if (ev == 2 && k == 0) continue;    /* indietro all'inizio: niente */

        if (ev == 1) {
            if (comm_tx_byte(CMD_FAME_NEXT) != 0) { link_error(); return 2; }
            b = comm_rx_byte(RX_TIMEOUT_CMD);
            if (b == RSP_MOVED) {
                int f = comm_rx_byte(RX_TIMEOUT_BYTE);
                int mlo = comm_rx_byte(RX_TIMEOUT_BYTE);
                int mhi = comm_rx_byte(RX_TIMEOUT_BYTE);
                u16 m;
                if (f < 0 || mlo < 0 || mhi < 0) { link_error(); return 2; }
                m = (u16)(mlo | ((u16)mhi << 8));
                san_of_move(m, pendSan);        /* board PRIMA della mossa */
                ui_apply_move(m);
                hist_push(m, (const char *)pendSan);
                show_history();
                checkFlag = (u8)(f & F_CHECK);
                drawNote = (u8)((f & F_DRAW50) ? 1 : (f & F_DRAWREP) ? 2 : 0);
                show_check_note();
                show_material();
                if (checkFlag) sfx_check();
                k++;
            } else if (b == RSP_GAME_OVER) {
                unsigned char reason, winner;
                if (!read_over_tail(&reason, &winner)) return 2;
                show_game_over(reason, winner);  /* reason 0 = risultato storico */
                return 1;                        /* Q premuto: menu */
            } else {
                link_error(); return 2;
            }
        } else {
            /* indietro di una semimossa: ricarica la partita e riapplica
             * k-1 mosse in silenzio, poi ridisegna SOLO le case toccate
             * dalla semimossa ritratta (niente ridisegno completo) */
            u16 i;
            u16 mLast;
            u8 redraw[6];
            u8 rn = 0;
            u8 lastFlags = 0;

            mLast = hist[(u16)((k - 1) % HIST_SAN_N)];   /* anello: resta dentro la finestra */
            if (comm_tx_byte(CMD_FAME_LOAD) != 0 || comm_tx_byte(idx) != 0) {
                link_error(); return 2;
            }
            (void)wait_ack();
            b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
            b = comm_rx_byte(RX_TIMEOUT_BYTE); if (b < 0) { link_error(); return 2; }
            histN = 0;
            new_board_local();
            h1 = h2 = 0xFF;
            checkFlag = 0;
            drawNote = 0;
            for (i = 0; i + 1 < k; i++) {
                int f, mlo, mhi;
                u16 m;
                if (comm_tx_byte(CMD_FAME_NEXT) != 0) { link_error(); return 2; }
                b = comm_rx_byte(RX_TIMEOUT_CMD);
                if (b != RSP_MOVED) { link_error(); return 2; }
                f = comm_rx_byte(RX_TIMEOUT_BYTE);
                mlo = comm_rx_byte(RX_TIMEOUT_BYTE);
                mhi = comm_rx_byte(RX_TIMEOUT_BYTE);
                if (f < 0 || mlo < 0 || mhi < 0) { link_error(); return 2; }
                m = (u16)(mlo | ((u16)mhi << 8));
                san_of_move(m, pendSan);
                apply_move_local(m);
                hist_push(m, (const char *)pendSan);
                lastFlags = (u8)f;
                h1 = M_FROM(m);
                h2 = M_TO(m);
            }
            checkFlag = (u8)(lastFlags & F_CHECK);
            drawNote = (u8)((lastFlags & F_DRAW50) ? 1 : (lastFlags & F_DRAWREP) ? 2 : 0);
            /* case toccate dalla semimossa ritratta: la board locale e'
             * ora nello stato precedente alla mossa, quindi la decodifica
             * arrocco vede torre e re come prima che fosse giocata; h1/h2
             * puntano gia' all'ultima mossa riapplicata */
            {
                u8 from = M_FROM(mLast), to = M_TO(mLast);
                u8 p = lboard[from], t = PT(p), pc = PC(p);

                redraw[rn++] = from;
                redraw[rn++] = to;
                if (t == KING && ((u8)(to - from) == 2 || (u8)(from - to) == 2)) {
                    if (to > from) { redraw[rn++] = (u8)(to + 1); redraw[rn++] = (u8)(to - 1); }
                    else           { redraw[rn++] = (u8)(to - 2); redraw[rn++] = (u8)(to + 1); }
                } else if (t == KING && PT(lboard[to]) == ROOK && PC(lboard[to]) == pc) {
                    u8 wing = (u8)((to & 7) > (from & 7));
                    redraw[rn++] = to;                            /* casa torre */
                    redraw[rn++] = (u8)((from & 0x70) | (wing ? 5 : 3));
                    redraw[rn++] = (u8)((from & 0x70) | (wing ? 6 : 2));
                } else if (t == PAWN && lboard[to] == EMPTY && (to & 7) != (from & 7)) {
                    redraw[rn++] = (u8)(to + (pc == WHITE ? -16 : 16));      /* ep */
                }
            }
            for (i = 0; i < rn; i++) draw_square(redraw[i]);
            show_history();
            show_material();
            show_check_note();
            k--;
        }
    }
}

/* ================================================================== */
/* esercizi: posizioni archiviate, l'umano gioca il lato che risolve   */
/* ================================================================== */

/* Sottomenu esercizi: 5 pagine da 10 a tutto schermo, come le partite
 * famose; il cursore si muove con su/giu e si conferma con fire;
 * sinistra/destra (o SPAZIO) cambiano pagina, '.' o RUN-STOP indietro.
 * Ritorna 0..EX_COUNT-1 o 0xFF se l'utente ripensa. */
#define EX_PAGES ((EX_COUNT + EX_PER_PAGE - 1) / EX_PER_PAGE)

static u8 exPage;                      /* pagina corrente (per ex_item_draw) */

static void ex_item_draw(u8 i, u8 selected)
{
    u8 first = (u8)(exPage * EX_PER_PAGE);

    if ((u8)(first + i) < EX_COUNT)
        list_item((u8)(3 + LIST_STEP * i), selected, exLabel[first + i]);
}

static void ex_draw(u8 page)
{
    u8 i, first = (u8)(page * EX_PER_PAGE), cnt = EX_PER_PAGE;

    if ((u8)(first + cnt) > EX_COUNT) cnt = (u8)(EX_COUNT - first);
    list_header("ESERCIZI", "SU/GIU=VOCE  SIN/DES=PAGINA .=INDIETRO");
    scr_put(37, 0, to_screen((char)('1' + page)), COL_HINT);
    scr_put(38, 0, to_screen('/'), COL_HINT);
    scr_put(39, 0, to_screen((char)('0' + EX_PAGES)), COL_HINT);
    for (i = 0; i < cnt; i++)
        ex_item_draw(i, 0);
}

static u8 ask_exercises(void)
{
    static const u8 ys[EX_PER_PAGE] = { 3, 5, 7, 9, 11, 13, 15, 17, 19, 21 };
    u8 page = 0, sel = 0, n;

    exPage = 0;
    ex_draw(page);
    for (;;) {
        u8 first = (u8)(page * EX_PER_PAGE);

        n = (u8)(EX_COUNT - first);
        if (n > EX_PER_PAGE) n = EX_PER_PAGE;
        if (sel >= n) sel = (u8)(n - 1);

        switch (menu_nav(n, ys, &sel, ex_item_draw)) {
            case MENU_SEL:
                return (u8)(first + sel);
            case MENU_RIGHT:
                page = (u8)((page + 1) % EX_PAGES);
                break;
            case MENU_LEFT:
                page = (u8)((page + EX_PAGES - 1) % EX_PAGES);
                break;
            default:                        /* MENU_BACK */
                return 0xFF;
        }
        exPage = page;
        sel = 0;
        ex_draw(page);
    }
}

/* Prepara l'esercizio idx: board locale dai dati generati, EX_LOAD
 * sull'ESP32 (che imposta humanColor = lato che risolve) e, se tocca al
 * motore (difensore), GO. Ritorna come start_new_game:
 * 0 ok, 1 partita finita subito, 2 errore di link. */
static unsigned char start_exercise(u8 idx)
{
    game_reset_local();
    ex_load_local(idx);
    flip = (humanColor == BLACK) ? 1 : 0;
    draw_board();
    show_history();
    show_status();

    drain_link();
    if (comm_tx_byte(CMD_EX_LOAD) != 0 || comm_tx_byte(idx) != 0) {
        link_error(); return 2;
    }
    (void)wait_ack();
    if (lside != humanColor) {            /* difensore al tratto: muove il motore */
        if (comm_tx_byte(CMD_GO) != 0) { link_error(); return 2; }
        return recv_engine_move();
    }
    return 0;
}

/* ================================================================== */
/* scacchi 960: posizione iniziale casuale, arrocco completo FIDE      */
/* ================================================================== */

/* xorshift32 seedato dal jiffy clock */
static u16 rnd960(void)
{
    static u32 s = 0;

    if (!s) s = (u32)clock() | 1;
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return (u16)(s & 0x7FFF);
}

/* Algoritmo di Laszlo: alfieri su file di colore opposto, donna, due
 * cavalli, poi sulle tre case restanti torre-re-torre: il re resta
 * sempre fra le torri, nessun tentativo da rifare. */
static void gen_960(void)
{
    u8 taken[8];
    u8 i, n;

    for (i = 0; i < 8; i++) { start960[i] = 0; taken[i] = 0; }
    i = (u8)((rnd960() & 3) * 2);           /* alfiere su file pari */
    taken[i] = 1; start960[i] = BISHOP;
    do { i = (u8)(rnd960() & 7); } while (taken[i] || !(i & 1));
    taken[i] = 1; start960[i] = BISHOP;     /* alfiere su file dispari */
    do { i = (u8)(rnd960() & 7); } while (taken[i]);
    taken[i] = 1; start960[i] = QUEEN;
    for (n = 0; n < 2; n++) {
        do { i = (u8)(rnd960() & 7); } while (taken[i]);
        taken[i] = 1; start960[i] = KNIGHT;
    }
    n = 0;
    for (i = 0; i < 8; i++)
        if (!taken[i]) {
            start960[i] = (u8)((n == 1) ? KING : ROOK);
            n++;
        }
}

/* Nuova partita 960: manda colore, livello e CMD_960_LOAD col layout in
 * start960; se l'umano e' nero consuma l'apertura del computer.
 * Ritorna come start_new_game: 0 ok, 1 partita finita subito, 2 errore. */
static unsigned char start_960_game(void)
{
    u8 i;

    game_reset_local();
    new_board_local();
    draw_board();
    show_history();
    show_status();

    drain_link();
    if (comm_tx_byte(CMD_SET_COLOR) != 0 || comm_tx_byte(humanColor) != 0 ||
        comm_tx_byte(CMD_SET_LEVEL) != 0 || comm_tx_byte(level) != 0 ||
        comm_tx_byte(CMD_960_LOAD) != 0) {
        link_error(); return 2;
    }
    (void)wait_ack();
    (void)wait_ack();
    for (i = 0; i < 8; i++)
        if (comm_tx_byte(start960[i]) != 0) { link_error(); return 2; }
    (void)wait_ack();
    show_history();
    if (humanColor != BLACK) return 0;
    return recv_engine_move();
}

/* Schermata dei crediti (voce CREDITS del menu): testo nel pannello e
 * attesa di fire/'.'/RETURN per tornare. */
static void show_credits(void)
{
    list_header("CREDITS", "FIRE=OK  .=INDIETRO");
    list_item(3, 0, "MOTORE SCACCHI: ESP32");
    list_item(5, 0, "UI E SUONO: C64");
    list_item(7, 0, "PEZZI: DON'S GAMBIT");
    list_item(9, 0, "SCACCHI 960: REGOLE FIDE");
    for (;;) {
        if (kbhit()) {
            int c = cgetc();
            if (c == 3 || c == '.' || c == 13 || c == 10 || c == ' ') return;
            continue;
        } else {
            u8 e = joy_poll();
            if (e & (JB_FIRE | JB_LEFT | JB_RIGHT)) return;
        }
    }
}

/* ================================================================== */
/* AI VS AI (da CHESS 2026): il motore gioca contro se stesso           */
/* ================================================================== */

/* i livelli delle due AI si scelgono con ask_level_t ("LIVELLO AI1",
 * "LIVELLO AI2"); qui c'e' solo l'avvio e il loop di gioco */

/* reset comune dello stato UI all'avvio di una partita (la board la
 * installa il chiamante: standard, 960, esercizio o custom) */
static void game_reset_local(void)
{
    histN = 0;
    h1 = h2 = 0xFF;
    hasAiMove = 0;
    checkFlag = 0;
    drawNote = 0;
    joyFrom = 0xFF;
    joyCursor = 0xFF;
    fameMode = 0;                  /* testate normali YOU/AI e TU:/AI: */
    timers_reset();
}

/* prepara la UI per una partita fra due AI (posizione standard o custom) */
static void aia_setup_local(void)
{
    game_reset_local();
    if (customActive) custom_load_local();
    else              new_board_local();
    draw_board();
    show_history();
    show_status();
}

/* il motore (che non ha un lato umano: SET_COLOR 2) muove sempre al GO:
 * prima di ogni GO si imposta il livello del lato al tratto (AI1 bianco,
 * AI2 nero). Q interrompe (senza QUIT: durante il think il C64 resterebbe
 * in attesa dell'ack di tx; la prossima partita fa drain e NEW_GAME). */
static void aia_loop(void)
{
    u8 reason, winner, rc;
    int r;

    for (;;) {
        seg_open((u8)(lside == WHITE ? SEG_PLAYER : SEG_AI));
        if (comm_tx_byte(CMD_SET_LEVEL) != 0 ||
            comm_tx_byte((u8)(lside == WHITE ? ai1Level : ai2Level)) != 0) {
            link_error(); return;
        }
        (void)wait_ack();
        if (comm_tx_byte(CMD_GO) != 0) { link_error(); return; }

        rspQ = 1;
        r = wait_rsp();
        rspQ = 0;
        if (r == -2) return;               /* Q: menu */
        if (r < 0) { link_error(); return; }
        scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);

        if (r == RSP_BEST_MOVE) {
            rc = recv_best_payload();
            if (rc == 1) return;           /* finita: Q premuto sul risultato */
            if (rc == 2) { link_error(); return; }
        } else if (r == RSP_GAME_OVER) {
            if (!read_over_tail(&reason, &winner)) return;
            show_game_over(reason, winner);
            return;
        } else {
            link_error(); return;
        }
    }
}

/* partita AI VS AI da posizione standard */
static void ai_vs_ai_game(void)
{
    aiVsAi = 1;
    exActive = 0xFF;
    customActive = 0;
    start960[0] = 0;
    flip = 0;

    aia_setup_local();
    drain_link();
    if (comm_tx_byte(CMD_SET_COLOR) != 0 || comm_tx_byte(2) != 0 ||
        comm_tx_byte(CMD_SET_LEVEL) != 0 || comm_tx_byte(ai1Level) != 0) {
        link_error(); return;
    }
    (void)wait_ack();
    (void)wait_ack();
    if (comm_tx_byte(CMD_NEW_GAME) != 0) { link_error(); return; }
    (void)wait_ack();
    aia_loop();
}

/* partita AI VS AI da posizione 960: il layout in start960 (generato dal
 * menu) va caricato sul motore con 960_LOAD, che NON va seguito da
 * NEW_GAME (ripartirebbe dallo standard): load_960 azzera gia' lato e
 * halfmove e setup_castling riparte dalle case di re e torri del layout.
 * Il flusso e' quello di ai_vs_ai_game ma senza CMD_NEW_GAME. */
static void ai_vs_ai_960_game(void)
{
    u8 i;

    aiVsAi = 1;
    exActive = 0xFF;
    customActive = 0;
    flip = 0;

    aia_setup_local();      /* new_board_local() installa start960 */
    drain_link();
    if (comm_tx_byte(CMD_SET_COLOR) != 0 || comm_tx_byte(2) != 0 ||
        comm_tx_byte(CMD_SET_LEVEL) != 0 || comm_tx_byte(ai1Level) != 0 ||
        comm_tx_byte(CMD_960_LOAD) != 0) {
        link_error(); return;
    }
    (void)wait_ack();
    (void)wait_ack();
    for (i = 0; i < 8; i++)
        if (comm_tx_byte(start960[i]) != 0) { link_error(); return; }
    (void)wait_ack();
    aia_loop();
}

/* ================================================================== */
/* CUSTOM: editor di posizione (da CHESS 2026)                          */
/* ================================================================== */

static const u8 custCycle[13] = {
    0,
    MAKE_PIECE(PAWN, WHITE), MAKE_PIECE(KNIGHT, WHITE),
    MAKE_PIECE(BISHOP, WHITE), MAKE_PIECE(ROOK, WHITE),
    MAKE_PIECE(QUEEN, WHITE), MAKE_PIECE(KING, WHITE),
    MAKE_PIECE(PAWN, BLACK), MAKE_PIECE(KNIGHT, BLACK),
    MAKE_PIECE(BISHOP, BLACK), MAKE_PIECE(ROOK, BLACK),
    MAKE_PIECE(QUEEN, BLACK), MAKE_PIECE(KING, BLACK)
};

/* schermo dell'editor: scacchiera (cursore ciano) + pannello istruzioni.
 * S = avvia umano vs AI, A = avvia AI vs AI. */
static void custom_draw(u8 stm)
{
    draw_board();
    scr_puts(0, 2, "CUSTOM", COL_TITLE);
    scr_puts(0, 4, "JOY: MUOVI", COLOR_WHITE);
    scr_puts(0, 5, "FIRE: PEZZO", COLOR_WHITE);
    scr_puts(0, 6, "C: SVUOTA", COLOR_WHITE);
    scr_puts(0, 7, stm ? "T: TRATTO NERO" : "T: TRATTO BIANCO", COLOR_WHITE);
    scr_puts(0, 8, "S: START", COLOR_WHITE);
    scr_puts(0, 9, "A: AI VS AI", COLOR_WHITE);
    scr_puts(0, 10, "Q: INDIETRO", COLOR_WHITE);
}

/* editor: FIRE scorre il pezzo sulla casa (cursore ciano), C svuota,
 * T cambia il tratto, S avvia (umano vs AI), A avvia (AI vs AI), Q
 * indietro. Ritorna 0 = annullato, 1 = umano vs ai, 2 = ai vs ai
 * (posizione validata dall'ESP32 in customBoard/customSide). */
static u8 custom_menu(void)
{
    u8 cur = 0x14;                /* e2 */
    u8 stm = WHITE;
    u8 e, i;

    customActive = 0;
    memset(lboard, 0, sizeof(lboard));
    lside = stm;
    lep = -1;
    h1 = h2 = 0xFF;
    joyFrom = 0xFF;
    joyCursor = cur;
    flip = 0;
    custom_draw(stm);

    for (;;) {
        if (kbhit()) {
            int c = cgetc();
            if (c == 'q' || c == 'Q' || c == 3 || c == '.') {
                joyCursor = 0xFF;
                return 0;
            }
            if (c == 'c' || c == 'C') e = 0x40;
            else if (c == 't' || c == 'T') e = 0x80;
            else if (c == 's' || c == 'S') e = 0x20;
            else if (c == 'a' || c == 'A') e = 0x41;
            else if (c == 0x11) e = JB_DOWN;
            else if (c == 0x91) e = JB_UP;
            else if (c == 0x1D) e = JB_RIGHT;
            else if (c == 0x9D) e = JB_LEFT;
            else if (c == 13 || c == 10 || c == ' ') e = JB_FIRE;
            else continue;
        } else {
            e = joy_poll();
            if (!e) continue;
        }
        if (e == 0x40) {               /* C: svuota */
            sfx_move(0);
            memset(lboard, 0, sizeof(lboard));
            custom_draw(stm);
            continue;
        }
        if (e == 0x80) {               /* T: tratto */
            sfx_menu();
            stm ^= 1;
            lside = stm;
            custom_draw(stm);
            continue;
        }
        if (e == 0x20 || e == 0x41) {  /* S: umano vs AI, A: AI vs AI */
            u8 sm;
            int r;
            sfx_move(0);
            sm = (u8)(e == 0x41 ? 2 : 1);
            for (i = 0; i < 64; i++)
                customBoard[i] = lboard[(u8)(((7 - (i >> 3)) << 4) | (i & 7))];
            customSide = stm;
            /* la posizione va convalidata dall'ESP32 (esattamente i due
             * re, re del lato non di turno non in presa): ACK o errore */
            drain_link();
            if (comm_tx_byte(CMD_CUSTOM_LOAD) != 0) { link_error(); return 0; }
            for (i = 0; i < 64; i++)
                if (comm_tx_byte(customBoard[i]) != 0) { link_error(); return 0; }
            if (comm_tx_byte(customSide) != 0) { link_error(); return 0; }
            r = comm_rx_byte(RX_TIMEOUT_CMD);
            if (r < 0) { link_error(); return 0; }
            if (r != RSP_ACK) {
                sfx_error();
                scr_puts(0, 23, r == RSP_ERR_KINGS ? "SERVONO 2 RE"
                                                   : "RE IN SCACCO",
                         COLOR_LIGHTRED);
                continue;
            }
            joyCursor = 0xFF;
            customActive = 1;
            return sm;
        }
        if (e & JB_FIRE) {             /* pezzo successivo sulla casa */
            u8 nxt;
            for (i = 0; i < 13 && custCycle[i] != lboard[cur]; i++) ;
            nxt = (u8)((i + 1) % 13);
            lboard[cur] = custCycle[nxt];
            sfx_menu();
            draw_square(cur);
            continue;
        }
        {
            u8 old = cur;
            if ((e & JB_UP)    && (cur >> 4) < 7) cur = (u8)(cur + 0x10);
            if ((e & JB_DOWN)  && (cur >> 4) > 0) cur = (u8)(cur - 0x10);
            if ((e & JB_LEFT)  && (cur & 7) > 0)  cur = (u8)(cur - 1);
            if ((e & JB_RIGHT) && (cur & 7) < 7)  cur = (u8)(cur + 1);
            if (cur != old) {
                joyCursor = cur;
                sfx_menu();
                draw_square(old);
                draw_square(cur);
            }
        }
    }
}

/* ================================================================== */
/* loop di gioco                                                       */
/* ================================================================== */

static u8 game_loop(void) {
    u16 m;
    u8 from, p, reason, winner, rc;
    int rsp;

    for (;;) {
        show_timers();
        seg_open(SEG_PLAYER);
        m = get_human_move();

        if (m == MOVE_NONE) {                 /* Q, '.' o RUN-STOP: menu */
            if (comm_tx_byte(CMD_QUIT) == 0) (void)wait_ack();
            return 2;
        }
        if (m == MOVE_UNDO) {                 /* 'u': annulla l'ultimo turno */
            if (do_undo()) return 2;
            continue;
        }
        if (m == MOVE_SOL) {                  /* 'v': soluzione dell'esercizio */
            show_solution();
            continue;
        }

        from = M_FROM(m);
        p = lboard[from];
        if (p == EMPTY || PC(p) != lside) {
            put_msg("PEZZO NON TUO", COLOR_LIGHTRED);
            sfx_error();
            msg_hold();
            continue;
        }

        san_of_move(m, pendSan);      /* board PRIMA della mossa */
        snap_save(m);
        ui_apply_move(m);          /* mossa del giocatore visibile subito */
        comm_rx_flush();
        if (send_move(m) != 0) {   /* l'ESP32 non ha confermato: resync */
            if (!recover_link()) return 2;
            continue;
        }

        seg_open(SEG_AI);          /* il tempo d'attesa e' tempo dell'AI */
        /* la conferma della mossa (MOVED) e l'eventuale rifiuto arrivano
         * subito; con firmware vecchio (senza MOVED) si passa dritti a
         * BEST_MOVE/GAME_OVER */
        rsp = comm_rx_byte(RX_TIMEOUT_BYTE);

        if (rsp == RSP_MOVED) {
            int f = comm_rx_byte(RX_TIMEOUT_BYTE);
            if (f < 0) {
                if (!recover_link()) return 2;
                continue;
            }
            if (f & F_CHECK) {                /* la tua mossa ha dato scacco */
                checkFlag = 2;
                show_status();
                sfx_check();
            }
            /* patte reclamabili: solo avviso, la partita continua */
            if (f & F_DRAW50)       drawNote = 1;
            else if (f & F_DRAWREP) drawNote = 2;
            if (drawNote) show_status();
            rsp = wait_rsp();                 /* poi GAME_OVER o BEST_MOVE */
        }

        if (rsp == RSP_ILLEGAL) {
            u8 i;
            snap_restore();
            for (i = 0; i < drawnN; i++)   /* ridisegna solo le case toccate */
                draw_square(drawnSq[i]);
            scr_blank(0, PROMPT_ROW, PANEL_W, COLOR_BLACK);
            put_msg("MOSSA ERRATA", COLOR_LIGHTRED);
            sfx_error();
            msg_hold();
            continue;
        }
        if (rsp == RSP_GAME_OVER) {           /* l'umano ha chiuso la partita */
            hist_push(m, (const char *)pendSan);
            show_history();
            if (!read_over_tail(&reason, &winner)) return 2;
            show_game_over(reason, winner);
            return 1;                         /* Q premuto: menu */
        }
        if (rsp == RSP_BEST_MOVE) {           /* partita che prosegue */
            hist_push(m, (const char *)pendSan);
            rc = recv_best_payload();
            if (rc == 2) {
                if (!recover_link()) return 2;
                continue;
            }
            if (rc == 1) {          /* game over: Q premuto al risultato */
                return 1;
            }
            continue;
        }
        /* risposta ignota o assente: protocollo sfasato, non prosegue a vuoto */
        if (!recover_link()) return 2;
    }
}

/* ================================================================== */
/* menu                                                                */
/* ================================================================== */

static void lv_draw(u8 i, u8 selected)
{
    static const char * const lv[4] = { "FACILE", "MEDIO", "DIFFICILE", "ESPERTO" };

    menu_item((u8)(4 + i), selected, lv[i],
              selected ? COLOR_YELLOW : COLOR_WHITE);
}

/* scelta livello (usata anche per i livelli delle due AI): titolo
 * parametrico; ritorna 0xFF se l'utente esce con '.'/RUN-STOP */
static u8 ask_level_t(const char *title)
{
    static const u8 ys[4] = { 4, 5, 6, 7 };
    u8 sel = level, i;

    menu_clear();
    scr_puts(0, 2, title, COL_TITLE);
    for (i = 0; i < 4; i++)
        lv_draw(i, 0);
    for (;;) {
        u8 r = menu_nav(4, ys, &sel, lv_draw);
        if (r == MENU_SEL) return sel;
        if (r == MENU_BACK) return 0xFF;
    }
}

#define ask_level() ask_level_t("LIVELLO")

static void cl_draw(u8 i, u8 selected)
{
    static const char * const cl[2] = { "BIANCO", "NERO" };

    menu_item((u8)(12 + i), selected, cl[i],
              selected ? COLOR_YELLOW : COLOR_WHITE);
}

static u8 ask_color(void)
{
    static const u8 ys[2] = { 12, 13 };
    u8 sel = humanColor, i;

    scr_puts(0, 10, "COLORE", COL_TITLE);
    for (i = 0; i < 2; i++)
        cl_draw(i, 0);
    while (menu_nav(2, ys, &sel, cl_draw) != MENU_SEL) {}
    return sel;
}

/* colore per gli scacchi 960: come ask_color piu' la voce AI VS AI
 * (0 bianco, 1 nero, 2 = AI vs AI) */
static void c9_draw(u8 i, u8 selected)
{
    static const char * const c9[3] = { "BIANCO", "NERO", "AI VS AI" };

    menu_item((u8)(12 + i), selected, c9[i],
              selected ? COLOR_YELLOW : COLOR_WHITE);
}

static u8 ask_color960(void)
{
    static const u8 ys[3] = { 12, 13, 14 };
    u8 sel = 0, i;

    menu_clear();                    /* via il menu principale: prima del
                                      * clear il sottomenu si sovrapponeva */
    scr_puts(0, 10, "COLORE", COL_TITLE);
    for (i = 0; i < 3; i++)
        c9_draw(i, 0);
    while (menu_nav(3, ys, &sel, c9_draw) != MENU_SEL) {}
    return sel;
}

/* menu principale nel pannello (max 13 colonne): 8 voci; la voce dello
 * stile pezzi mostra lo stato corrente (HIRES/MULTICOLOR) */
static void main_draw(u8 i, u8 selected)
{
    static const char * const items[8] = {
        "FAMOSE", "GIOCA", "SCACCHI 960", "ESERCIZI",
        "AI VS AI", "CUSTOM", "HIRES", "CREDITS"
    };
    const char *txt = items[i];

    if (i == 6) txt = mcMode ? "MULTICOLOR" : "HIRES";
    menu_item((u8)(3 + 2 * i), selected, txt,
              selected ? COLOR_YELLOW : COLOR_WHITE);
}

/* scacchiera vuota + menu: stessa schermata al primo giro (prima del flip
 * video) e a fine partita */
static void show_menu_screen(void)
{
    emptyBoard = 1;
    draw_board();
    emptyBoard = 0;
    {
        u8 i;
        for (i = 0; i < 8; i++) main_draw(i, 0);
    }
}

/* ================================================================== */

int main(void)
{
    static const u8 mainYs[8] = { 3, 5, 7, 9, 11, 13, 15, 17 };
    u8 rc, first, menuSel;

    POKE(0xD020, COLOR_BLACK);               /* bordo */
    POKE(0xD021, COLOR_BLACK);               /* sfondo */

    comm_install();                          /* handler NMI al piu' presto */
    install_charset();                       /* charset a $B000: finche' il VIC
                                                resta in banca 0 non si vede */
    new_board_local();
    humanColor = WHITE;
    level = LEVEL_MEDIUM;
    h1 = h2 = 0xFF;
    joyCursor = 0xFF;
    joyFrom = 0xFF;
    hasAiMove = 0;
    timers_reset();

    /* il menu si prepara in RAM ($B800) mentre a video c'e' ancora lo
     * schermo del BASIC: al flip appare gia' completo (scacchiera vuota
     * E menu), senza la flash di scacchiera malformata (che prima si
     * vedeva finche' charset e screen non erano pronti dopo la
     * commutazione di $D018) */
    show_menu_screen();
    POKE(0xDD00, (u8)((PEEK(0xDD00) & 0xFC) | 0x01));  /* banca VIC 2 */
    POKE(0xD018, 0xEC);                      /* schermo $B800, charset $B000 */

    first = 1;
    menuSel = 0;                     /* il cursore resta dove l'hai lasciato */
    for (;;) {
        u8 choice;

        aiVsAi = 0;             /* resta 1 solo dentro ai_vs_ai_game/custom */
        if (!first) show_menu_screen();
        first = 0;

            while (menu_nav(8, mainYs, &menuSel, main_draw) != MENU_SEL) {}
        choice = menuSel;

        if (choice != 2) start960[0] = 0;      /* 960 solo con la voce dedicata */
        if (choice != 5) customActive = 0;     /* custom solo con la voce dedicata */

        if (choice == 0) {                     /* partite famose */
            u8 idx = ask_fame();
            exActive = 0xFF;
            if (idx != 0xFF) {
                (void)replay_loop(idx);   /* errore di link: rc 2 = menu */
            }
            continue;                     /* fine partita/Q/ripensa: menu */
        }

        if (choice == 2) {                     /* scacchi 960 */
            u8 col = ask_color960();
            exActive = 0xFF;
            gen_960();
            if (col == 2) {                    /* AI vs AI sul 960 */
                u8 l1 = ask_level_t("LIVELLO AI1");
                if (l1 == 0xFF) continue;
                ai1Level = l1;
                l1 = ask_level_t("LIVELLO AI2");
                if (l1 == 0xFF) continue;
                ai2Level = l1;
                ai_vs_ai_960_game();
                exActive = 0xFF;
                continue;                      /* game over, Q o link */
            }
            level = ask_level();
            humanColor = col;
            flip = (humanColor == BLACK) ? 1 : 0;
            rc = start_960_game();
            if (rc == 2) { exActive = 0xFF; continue; }  /* link morto: menu */
            if (rc == 1) {          /* finita subito: Q gia' premuto */
                exActive = 0xFF;
                continue;
            }
            (void)game_loop();    /* game over, Q o link morto: menu */
            exActive = 0xFF;
            continue;
        }

        if (choice == 3) {                     /* esercizi */
            u8 idx = ask_exercises();
            if (idx != 0xFF) {
                humanColor = exWinner[idx];  /* l'umano gioca il lato che vince */
                exActive = idx;
                flip = (humanColor == BLACK) ? 1 : 0;
                rc = start_exercise(idx);
                if (rc == 2) { exActive = 0xFF; continue; }  /* link morto: menu */
                if (rc == 1) {          /* finita subito: Q gia' premuto */
                    exActive = 0xFF;
                    continue;
                }
                (void)game_loop();    /* game over, Q o link morto: menu */
                exActive = 0xFF;
                continue;
            }
            continue;
        }

        if (choice == 4) {                     /* AI VS AI */
            u8 l1 = ask_level_t("LIVELLO AI1");
            if (l1 == 0xFF) continue;
            ai1Level = l1;
            l1 = ask_level_t("LIVELLO AI2");
            if (l1 == 0xFF) continue;
            ai2Level = l1;
            ai_vs_ai_game();
            continue;
        }

        if (choice == 5) {                     /* posizione custom */
            u8 cm;
            exActive = 0xFF;
            level = ask_level();
            cm = custom_menu();
            if (cm == 0) continue;
            if (cm == 2) {                     /* AI VS AI dalla posizione custom */
                aiVsAi = 1;
                flip = 0;
                aia_setup_local();
                drain_link();
                if (comm_tx_byte(CMD_SET_COLOR) != 0 ||
                    comm_tx_byte(2) != 0) { link_error(); continue; }
                (void)wait_ack();
                aia_loop();
                continue;
            }
            /* umano vs AI: l'umano gioca il lato al tratto */
            aiVsAi = 0;
            humanColor = customSide;
            flip = (u8)(humanColor == BLACK);
            game_reset_local();
            custom_load_local();
            draw_board();
            show_history();
            show_status();
            if (comm_tx_byte(CMD_SET_COLOR) != 0 ||
                comm_tx_byte(humanColor) != 0 ||
                comm_tx_byte(CMD_SET_LEVEL) != 0 ||
                comm_tx_byte(level) != 0) {
                link_error();
                continue;
            }
            (void)wait_ack();
            (void)wait_ack();
            (void)game_loop();    /* game over, Q o link morto: menu */
            continue;
        }

        if (choice == 6) {                     /* HIRES <-> MULTICOLOR */
            sfx_move(0);
            mcMode ^= 1;
            style_apply();
            show_menu_screen();                /* ridisegna col nuovo stile */
            continue;
        }

        if (choice == 7) {                     /* credits */
            show_credits();
            continue;
        }

        /* gioco normale: livello e colore, poi partita */
        level = ask_level();
        humanColor = ask_color();
        exActive = 0xFF;

        flip = (humanColor == BLACK) ? 1 : 0;

        draw_board();

        comm_rx_flush();
        if (comm_tx_byte(CMD_SET_COLOR) != 0 || comm_tx_byte(humanColor) != 0 ||
            comm_tx_byte(CMD_SET_LEVEL) != 0 || comm_tx_byte(level) != 0) {
            link_error();
            continue;
        }
        (void)wait_ack();
        (void)wait_ack();

        rc = start_new_game();
        if (rc == 2) { exActive = 0xFF; continue; }  /* link morto: menu */
        if (rc == 1) {          /* partita finita subito (es. apertura):
                                   Q gia' premuto sul risultato */
            continue;               /* si ripassa dal menu */
        }
        (void)game_loop();          /* game over, Q o link morto: menu */
    }
    return 0;        /* mai raggiunto: silenzia l'avviso cc65 su main */
}
