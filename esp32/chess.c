/*
 * chess.c - motore scacchi: board, generazione mosse legali, valutazione,
 *           ricerca alpha-beta con quiescenza, regole di patta.
 *
 * Scelte pensate per cc65/C64:
 *   - board 0x88 da 128 byte (casella fuori scacchiera: sq & 0x88)
 *   - mosse da 16 bit, nessuna struct nelle liste
 *   - nessun float, nessun long nella ricerca (solo nei contatori)
 *   - liste di mosse e undo statici, indicizzati dal ply
 */

#include "chess.h"
#include <string.h>
#include <time.h>

u8  board[128];
u8  side;
u8  castle;
s8  epSq;
u16 halfmove;
u8  kingSq[2];
u16 posKey;
u16 gamePly;
u16 keyHist[MAXKEYS];
u32 nodes;

static u8  histPly;                       /* ply della ricerca in corso */
static u16 moveBuf[MAXPLY][MAXMOVES];
static s16 scoreBuf[MAXPLY][MAXMOVES];

typedef struct {
    s16 eval;
    s16 npm;
    u8  captured;
    u8  capSq;
    u8  moved;
    u8  castle;
    s8  ep;
    u16 halfmove;
    u8  rookFrom;
    u8  rookTo;
    u8  kingTo;        /* arrocco: casa finale del re (960) */
    u16 key;
    u16 pawnKey;
} Undo;

static Undo undos[MAXSEARCH];

/* materiale + tabelle posizionali, mantenuto in modo incrementale
   (dal punto di vista del bianco). Azzera il costo della evaluate(). */
static s16 evalWhite;
static s16 npm;          /* materiale non-pedone totale: serve per il finale */

/* ------------------------------------------------------------------ */
/* tabelle                                                             */
/* ------------------------------------------------------------------ */

static u16 zPiece[15][64];
static u16 zCastle[16];
static u16 zEp[8];
static u16 zSide;
static u8  sq64[128];
static u8  pstIdx[2][128];

/* history heuristic: [pezzo][casa di destinazione], valori 0..90 sempre
 * sotto il minimo MVV-LVA delle catture (100) e dei killer (95) */
static u8  histTab[15][64];

/* struttura pedoni: hash 16 bit dei soli pedoni (mantenuto in modo
 * incrementale da key_piece dentro make/unmake) + cache del punteggio di
 * pawn_calc(): evaluate() gira a ogni foglia e una scansione completa
 * delle case costa troppo; il punteggio si ricalcola solo quando la
 * struttura pedoni cambia davvero. refresh_eval() invalida la cache a
 * ogni ricostruzione della board (new_game, setup custom) */
static u16 pawnKey;
static u16 pawnCache[8][2];   /* [][0] = chiave, [][1] = punteggio (s16) */
static u8  pawnCi;            /* indice round-robin di rimpiazzo */

/* lavagne di lavoro di pawn_calc(): statiche e non ricorsive (ogni voce
 * e' scritta prima di essere letta a ogni chiamata). Le tabelle sono
 * lunghe 10 con sentinelle ai bordi (0 e 9): le colonne reali stanno in
 * 1..8, cosi' i controlli f-1/f+1 non hanno casi speciali per le colonne
 * a e h. pwBBot sentinella = 8 (nessun pedone nero "avanti"), pwWTop = 0 */
static u8  pwWCnt[10], pwBCnt[10], pwWTop[10], pwBBot[10];
static u8  pwW, pwB, pwWt, pwBb;    /* temporanei di colonna */

/* stato del re calcolato una volta per nodo */
static u8 pinKind[128];       /* 0 = libero, 1 = colonna, 2 = traversa,
                                 3 = diagonale \\, 4 = diagonale / */
static u8 pinStamp[128];      /* token del nodo che ha scritto pinKind */
static u8 pinToken;           /* token del nodo corrente */
static u8 inCheckFlag;

static const s16 pieceVal[7] = { 0, 100, 320, 330, 500, 900, 0 };

static const s8 qOff[8] = { 17, 16, 15, 1, -1, -15, -16, -17 };

static const s8 promoType[4] = { KNIGHT, BISHOP, ROOK, QUEEN };

/* tipo di linea per ogni direzione di qOff:
   0=+17 \\\\ , 1=+16 |, 2=+15 /, 3=+1 -, 4=-1 -, 5=-15 /, 6=-16 |, 7=-17 \\\\ */
static const u8 pinKindOfDir[8] = { 3, 1, 4, 2, 2, 4, 1, 3 };
/* 1 = direzione ortogonale (torre/donna), 0 = diagonale (alfiere/donna) */
static const u8 orthoDir[8] = { 0, 1, 0, 1, 1, 0, 1, 0 };

/* maschera dei diritti costruita a runtime (setup_castling): per il 960
 * re e torri di partenza non stanno sulle case standard */
static u8 castleMask[128];

/* case di partenza di torri e re: [colore][0=donna, 1=re]; servono per
 * generare l'arrocco 960 (la mossa e' re -> casa della torre) */
static u8 rookHome[2][2];
static u8 kingHome[2];

/* tabelle posizionali: riga 0 = traversa 8 (prospettiva bianco) */
static const s8 pstPawn[64] = {
      0,  0,  0,  0,  0,  0,  0,  0,
     50, 50, 50, 50, 50, 50, 50, 50,
     10, 10, 20, 30, 30, 20, 10, 10,
      5,  5, 10, 25, 25, 10,  5,  5,
      0,  0,  0, 20, 20,  0,  0,  0,
      5, -5,-10,  0,  0,-10, -5,  5,
      5, 10, 10,-20,-20, 10, 10,  5,
      0,  0,  0,  0,  0,  0,  0,  0
};

static const s8 pstKnight[64] = {
    -50,-40,-30,-30,-30,-30,-40,-50,
    -40,-20,  0,  0,  0,  0,-20,-40,
    -30,  0, 10, 15, 15, 10,  0,-30,
    -30,  5, 15, 20, 20, 15,  5,-30,
    -30,  0, 15, 20, 20, 15,  0,-30,
    -30,  5, 10, 15, 15, 10,  5,-30,
    -40,-20,  0,  5,  5,  0,-20,-40,
    -50,-40,-30,-30,-30,-30,-40,-50
};

static const s8 pstBishop[64] = {
    -20,-10,-10,-10,-10,-10,-10,-20,
    -10,  0,  0,  0,  0,  0,  0,-10,
    -10,  0,  5, 10, 10,  5,  0,-10,
    -10,  5,  5, 10, 10,  5,  5,-10,
    -10,  0, 10, 10, 10, 10,  0,-10,
    -10, 10, 10, 10, 10, 10, 10,-10,
    -10,  5,  0,  0,  0,  0,  5,-10,
    -20,-10,-10,-10,-10,-10,-10,-20
};

static const s8 pstRook[64] = {
      0,  0,  0,  0,  0,  0,  0,  0,
      5, 10, 10, 10, 10, 10, 10,  5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
     -5,  0,  0,  0,  0,  0,  0, -5,
      0,  0,  0,  5,  5,  0,  0,  0
};

static const s8 pstQueen[64] = {
    -20,-10,-10, -5, -5,-10,-10,-20,
    -10,  0,  0,  0,  0,  0,  0,-10,
    -10,  0,  5,  5,  5,  5,  0,-10,
     -5,  0,  5,  5,  5,  5,  0, -5,
      0,  0,  5,  5,  5,  5,  0, -5,
    -10,  5,  5,  5,  5,  5,  0,-10,
    -10,  0,  5,  0,  0,  0,  0,-10,
    -20,-10,-10, -5, -5,-10,-10,-20
};

static const s8 pstKing[64] = {
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -30,-40,-40,-50,-50,-40,-40,-30,
    -20,-30,-30,-40,-40,-30,-30,-20,
    -10,-20,-20,-20,-20,-20,-20,-10,
     20, 20,  0,  0,  0,  0, 20, 20,
     20, 30, 10,  0,  0, 10, 30, 20
};

static const s8 pstKingEnd[64] = {
    -50,-40,-30,-20,-20,-30,-40,-50,
    -30,-20,-10,  0,  0,-10,-20,-30,
    -30,-10, 20, 30, 30, 20,-10,-30,
    -30,-10, 30, 40, 40, 30,-10,-30,
    -30,-10, 30, 40, 40, 30,-10,-30,
    -30,-10, 20, 30, 30, 20,-10,-30,
    -30,-30,  0,  0,  0,  0,-30,-30,
    -50,-30,-30,-30,-30,-30,-30,-50
};

static const s8 *pst_tab(u8 t)
{
    switch (t) {
        case PAWN:   return pstPawn;
        case KNIGHT: return pstKnight;
        case BISHOP: return pstBishop;
        case ROOK:   return pstRook;
        case QUEEN:  return pstQueen;
        default:     return pstKing;
    }
}

/* ------------------------------------------------------------------ */
/* inizializzazione                                                    */
/* ------------------------------------------------------------------ */

void init_engine(void)
{
    u8  t, sq, rank, file, q;
    u16 s = 0x1234;

    for (t = 0; t < 15; t++)
        for (sq = 0; sq < 64; sq++) {
            s = (u16)(s * 25173u + 13849u);
            zPiece[t][sq] = s;
        }
    for (t = 0; t < 16; t++) {
        s = (u16)(s * 25173u + 13849u);
        zCastle[t] = s;
    }
    for (t = 0; t < 8; t++) {
        s = (u16)(s * 25173u + 13849u);
        zEp[t] = s;
    }
    s = (u16)(s * 25173u + 13849u);
    zSide = s;

    for (rank = 0; rank < 8; rank++)
        for (file = 0; file < 8; file++) {
            sq = (u8)((rank << 4) | file);
            q = (u8)((rank << 3) | file);
            sq64[sq] = q;
            pstIdx[WHITE][sq] = (u8)(((7 - rank) << 3) | file);
            pstIdx[BLACK][sq] = q;
        }

    memset(histTab, 0, sizeof(histTab));

    /* struttura pedoni: chiave a zero e cache invalidata con chiavi
     * impossibili (0xFFFF non puo' coincidere con pawnKey = 0) */
    pawnKey = 0;
    pawnCi = 0;
    for (t = 0; t < 8; t++) pawnCache[t][0] = 0xFFFFu;
}

void new_game(void)
{
    u8 i;

    memset(board, 0, sizeof(board));
    board[0]  = MAKE_PIECE(ROOK, WHITE);
    board[1]  = MAKE_PIECE(KNIGHT, WHITE);
    board[2]  = MAKE_PIECE(BISHOP, WHITE);
    board[3]  = MAKE_PIECE(QUEEN, WHITE);
    board[4]  = MAKE_PIECE(KING, WHITE);
    board[5]  = MAKE_PIECE(BISHOP, WHITE);
    board[6]  = MAKE_PIECE(KNIGHT, WHITE);
    board[7]  = MAKE_PIECE(ROOK, WHITE);

    board[112] = MAKE_PIECE(ROOK, BLACK);
    board[113] = MAKE_PIECE(KNIGHT, BLACK);
    board[114] = MAKE_PIECE(BISHOP, BLACK);
    board[115] = MAKE_PIECE(QUEEN, BLACK);
    board[116] = MAKE_PIECE(KING, BLACK);
    board[117] = MAKE_PIECE(BISHOP, BLACK);
    board[118] = MAKE_PIECE(KNIGHT, BLACK);
    board[119] = MAKE_PIECE(ROOK, BLACK);

    for (i = 0; i < 8; i++) {
        board[16 + i] = MAKE_PIECE(PAWN, WHITE);
        board[96 + i] = MAKE_PIECE(PAWN, BLACK);
    }

    side = WHITE;
    setup_castling(0, 7, 112, 119);
    epSq = -1;
    halfmove = 0;
    kingSq[WHITE] = 4;
    kingSq[BLACK] = 116;
    refresh_eval();
    compute_key();
    reset_history();
}

void reset_history(void)
{
    gamePly = 0;
    histPly = 0;
    keyHist[0] = posKey;
}

void compute_key(void)
{
    u8 sq, p;

    posKey = 0;
    for (sq = 0; sq < 128; sq++) {
        if (sq & 0x88) continue;
        p = board[sq];
        if (p) posKey ^= zPiece[p][sq64[sq]];
    }
    posKey ^= zCastle[castle];
    if (epSq >= 0) posKey ^= zEp[epSq & 7];
    if (side == BLACK) posKey ^= zSide;
}

/* ------------------------------------------------------------------ */
/* attacco                                                             */
/* ------------------------------------------------------------------ */

static u8 attacked(u8 sq, u8 by)
{
    VLOCAL u8 s, p;

    /* pedoni: un pedone bianco attacca sq da sq-15/sq-17 */
    if (by == WHITE) {
        s = (u8)(sq - 15);
        if (!(s & 0x88) && board[s] == MAKE_PIECE(PAWN, WHITE)) return 1;
        s = (u8)(sq - 17);
        if (!(s & 0x88) && board[s] == MAKE_PIECE(PAWN, WHITE)) return 1;
    } else {
        s = (u8)(sq + 15);
        if (!(s & 0x88) && board[s] == MAKE_PIECE(PAWN, BLACK)) return 1;
        s = (u8)(sq + 17);
        if (!(s & 0x88) && board[s] == MAKE_PIECE(PAWN, BLACK)) return 1;
    }

/* il cavallo e il re si controllano con offset costanti srotolati:
   su 6502 costa meno di una tabella indicizzata (niente moltipliche) */
#define CHK(O,T) { s = (u8)(sq + (O)); \
        if (!(s & 0x88) && board[s] == MAKE_PIECE((T), by)) return 1; }
    CHK(33, KNIGHT) CHK(31, KNIGHT) CHK(18, KNIGHT) CHK(14, KNIGHT)
    CHK(-33, KNIGHT) CHK(-31, KNIGHT) CHK(-18, KNIGHT) CHK(-14, KNIGHT)
    CHK(17, KING) CHK(16, KING) CHK(15, KING) CHK(1, KING)
    CHK(-1, KING) CHK(-15, KING) CHK(-16, KING) CHK(-17, KING)
#undef CHK

#define RAY(O,T1,T2) \
    s = (u8)(sq + (O)); \
    while (!(s & 0x88)) { \
        p = board[s]; \
        if (p) { \
            if (PC(p) == by && (PT(p) == (T1) || PT(p) == (T2))) return 1; \
            break; \
        } \
        s = (u8)(s + (O)); \
    }
    RAY(17, BISHOP, QUEEN) RAY(15, BISHOP, QUEEN)
    RAY(-15, BISHOP, QUEEN) RAY(-17, BISHOP, QUEEN)
    RAY(16, ROOK, QUEEN) RAY(-16, ROOK, QUEEN)
    RAY(1, ROOK, QUEEN) RAY(-1, ROOK, QUEEN)
#undef RAY
    return 0;
}

u8 in_check(void)
{
    return attacked(kingSq[side], (u8)(side ^ 1));
}

/* il re del colore c e' sotto scacco nella posizione attuale (senza
 * toccare il lato al tratto): serve all'INK per segnalare lo scacco
 * dato dall'umano */
u8 in_check_of(u8 c)
{
    return attacked(kingSq[c], (u8)(c ^ 1));
}

/* ------------------------------------------------------------------ */
/* generazione mosse                                                   */
/* ------------------------------------------------------------------ */

/* NB: su cc65 le locali finiscono sullo stack software e ogni accesso
   diventa un (sp),y: per le funzioni calde conviene tenerle in BSS.
   gen_moves non e' ricorsiva, quindi e' sicuro. */
static u8 gm_n;
#ifndef USE_ASM_MOVEGEN
static u8 gm_rank, gm_file, gm_sq, gm_p, gm_t, gm_c, gm_to;
#endif

/* add_move come macro: su 6502 la chiamata costava piu' dello store */
#if MAXMOVES < 256
#define ADD_MOVE(mv) do { if ((u16)gm_n < (u16)MAXMOVES) { list[gm_n] = (mv); gm_n++; } } while (0)
#else
#define ADD_MOVE(mv) do { list[gm_n] = (mv); gm_n++; } while (0)
#endif

#ifdef USE_ASM_MOVEGEN
/* implementata in gen6502.s */
u8 asm_caps;
u8 __fastcall__ gen_moves6502(u16 *list);
#endif

#ifndef USE_ASM_MOVEGEN
static void add_promos(u16 *list, u8 from, u8 to)
{
    u16 b = (u16)(from | (to << 7));
    ADD_MOVE((u16)(b | (PROMO_Q << 14)));
    ADD_MOVE((u16)(b | (PROMO_R << 14)));
    ADD_MOVE((u16)(b | (PROMO_B << 14)));
    ADD_MOVE((u16)(b | (PROMO_N << 14)));
}
#endif

/* Imposta re e torri di partenza (case 0x88) e abilita l'arrocco: la
 * maschera dei diritti viene costruita su quelle case, cosi' il 960 usa
 * lo stesso percorso della partita standard. Da chiamare con la board
 * gia' riempita (serve per trovare i re). */
void setup_castling(u8 wq, u8 wk, u8 bq, u8 bk)
{
    u8 s;

    rookHome[0][0] = wq; rookHome[0][1] = wk;
    rookHome[1][0] = bq; rookHome[1][1] = bk;
    for (s = 0; s < 128; s++) castleMask[s] = 15;
    for (s = 0; s < 128; s++) {
        if (s & 0x88) continue;
        if (PT(board[s]) == KING) {
            u8 c = PC(board[s]);
            kingHome[c] = s;
            castleMask[s] = (u8)(castleMask[s] &
                (c == WHITE ? (u8)~(C_WK | C_WQ) : (u8)~(C_BK | C_BQ)));
        }
    }
    castleMask[wq] = (u8)(castleMask[wq] & (u8)~C_WQ);
    castleMask[wk] = (u8)(castleMask[wk] & (u8)~C_WK);
    castleMask[bq] = (u8)(castleMask[bq] & (u8)~C_BQ);
    castleMask[bk] = (u8)(castleMask[bk] & (u8)~C_BK);
    castle = C_WK | C_WQ | C_BK | C_BQ;
}

/* arrocco (960): la mossa e' re -> casa della propria torre; in alternativa
 * accetta la codifica standard re +/-2 (mosse archiviate delle famose).
 * Controlla diritti, percorsi liberi (re e torre si scavalcano a vicenda)
 * e case battute: il re non deve essere sotto scacco ne' attraversare o
 * arrivare su una casa battuta (la torre puo', e puo' anche scoprirla). */
static u8 castle_ok(u16 m)
{
    VLOCAL u8 from, to, c, wing, kingTo, rookTo, f, f1, st, sq, ok;

    from = M_FROM(m); to = M_TO(m);
    c = side;
    if (PT(board[from]) != KING || PC(board[from]) != c) return 0;
    if ((from & 0x70) != (to & 0x70)) return 0;

    if (board[to] == MAKE_PIECE(ROOK, c)) {
        wing = (u8)((to & 7) > (from & 7));
    } else if (to == (u8)(from + 2) || (from >= 2 && to == (u8)(from - 2))) {
        wing = (u8)(to > from);
        to = (u8)((from & 0x70) | (wing ? 7 : 0));
        if (board[to] != MAKE_PIECE(ROOK, c)) return 0;
    } else {
        return 0;
    }

    if (!(castle & ((c == WHITE) ? (wing ? C_WK : C_WQ)
                                 : (wing ? C_BK : C_BQ)))) return 0;

    kingTo = (u8)((from & 0x70) | (wing ? 6 : 2));
    rookTo = (u8)((from & 0x70) | (wing ? 5 : 3));

    /* percorso del re: tutte libere salvo la casa della torre */
    if ((from & 7) != (kingTo & 7)) {
        f = from & 7; f1 = kingTo & 7;
        st = (u8)(f < f1 ? 1 : 7);          /* 7 = -1 nel giro del file (mod 8) */
        for (f = (u8)(f + st); ; f = (u8)((f + st) & 7)) {
            sq = (u8)((from & 0x70) | f);
            if (sq != to && board[sq] != EMPTY) return 0;
            if (f == f1) break;
        }
    }
    /* percorso della torre: tutte libere salvo la casa del re */
    if ((to & 7) != (rookTo & 7)) {
        f = to & 7; f1 = rookTo & 7;
        st = (u8)(f < f1 ? 1 : 7);
        for (f = (u8)(f + st); ; f = (u8)((f + st) & 7)) {
            sq = (u8)((from & 0x70) | f);
            if (sq != from && board[sq] != EMPTY) return 0;
            if (f == f1) break;
        }
    }

    /* case battute: re e torre tolti (il re scopre linee, la torre lascia
     * il varco); si controlla re al tratto, attraversamento e arrivo */
    board[from] = EMPTY;
    board[to] = EMPTY;
    ok = (u8)(!attacked(from, (u8)(c ^ 1)) &&
              !attacked(kingTo, (u8)(c ^ 1)));
    if (ok && (from & 7) != (kingTo & 7)) {
        f = from & 7; f1 = kingTo & 7;
        st = (u8)(f < f1 ? 1 : 7);
        for (f = (u8)(f + st); ok && f != f1; f = (u8)((f + st) & 7)) {
            sq = (u8)((from & 0x70) | f);
            if (attacked(sq, (u8)(c ^ 1))) ok = 0;
        }
    }
    board[from] = MAKE_PIECE(KING, c);
    board[to] = MAKE_PIECE(ROOK, c);
    return ok;
}

/* arrocco: generato a parte (serve attacked()), usato anche dal path asm */
static void add_castling(u16 *list)
{
    u8 w, fl;

    if (kingSq[side] != kingHome[side]) return;
    for (w = 0; w < 2; w++) {
        fl = (u8)((side == WHITE) ? (w ? C_WK : C_WQ) : (w ? C_BK : C_BQ));
        if ((castle & fl) &&
            board[rookHome[side][w]] == MAKE_PIECE(ROOK, side) &&
            castle_ok(MK_MOVE(kingSq[side], rookHome[side][w], 0)))
            ADD_MOVE(MK_MOVE(kingSq[side], rookHome[side][w], 0));
    }
}

u8 gen_moves(u16 *list, u8 capsOnly)
{
#ifdef USE_ASM_MOVEGEN
    asm_caps = capsOnly;
    gm_n = gen_moves6502(list);
    if (!capsOnly) add_castling(list);
    return gm_n;
#else
    gm_n = 0;

    for (gm_rank = 0; gm_rank < 8; gm_rank++) {
        for (gm_file = 0; gm_file < 8; gm_file++) {
            gm_sq = (u8)((gm_rank << 4) | gm_file);
            gm_p = board[gm_sq];
            if (!gm_p) continue;
            gm_c = PC(gm_p);
            if (gm_c != side) continue;
            gm_t = PT(gm_p);

            if (gm_t == PAWN) {
                if (gm_c == WHITE) {
                    gm_to = (u8)(gm_sq + 16);
                    if (!(gm_to & 0x88) && !board[gm_to]) {
                        if (gm_rank == 6) add_promos(list, gm_sq, gm_to);
                        else {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            if (gm_rank == 1) {
                                gm_to = (u8)(gm_sq + 32);
                                if (!board[gm_to]) ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        }
                    }
                    gm_to = (u8)(gm_sq + 15);
                    if (!(gm_to & 0x88)) {
                        if (board[gm_to]) {
                            if (PC(board[gm_to]) != gm_c) {
                                if (gm_rank == 6) add_promos(list, gm_sq, gm_to);
                                else ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        } else if (epSq >= 0 && gm_to == (u8)epSq) {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                        }
                    }
                    gm_to = (u8)(gm_sq + 17);
                    if (!(gm_to & 0x88)) {
                        if (board[gm_to]) {
                            if (PC(board[gm_to]) != gm_c) {
                                if (gm_rank == 6) add_promos(list, gm_sq, gm_to);
                                else ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        } else if (epSq >= 0 && gm_to == (u8)epSq) {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                        }
                    }
                } else {
                    gm_to = (u8)(gm_sq - 16);
                    if (!(gm_to & 0x88) && !board[gm_to]) {
                        if (gm_rank == 1) add_promos(list, gm_sq, gm_to);
                        else {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            if (gm_rank == 6) {
                                gm_to = (u8)(gm_sq - 32);
                                if (!board[gm_to]) ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        }
                    }
                    gm_to = (u8)(gm_sq - 15);
                    if (!(gm_to & 0x88)) {
                        if (board[gm_to]) {
                            if (PC(board[gm_to]) != gm_c) {
                                if (gm_rank == 1) add_promos(list, gm_sq, gm_to);
                                else ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        } else if (epSq >= 0 && gm_to == (u8)epSq) {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                        }
                    }
                    gm_to = (u8)(gm_sq - 17);
                    if (!(gm_to & 0x88)) {
                        if (board[gm_to]) {
                            if (PC(board[gm_to]) != gm_c) {
                                if (gm_rank == 1) add_promos(list, gm_sq, gm_to);
                                else ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                            }
                        } else if (epSq >= 0 && gm_to == (u8)epSq) {
                            ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0));
                        }
                    }
                }
            } else if (gm_t == KNIGHT) {
#define JUMP(O) { \
                gm_to = (u8)(gm_sq + (O)); \
                if (!(gm_to & 0x88)) { \
                    gm_p = board[gm_to]; \
                    if ((!gm_p || PC(gm_p) != gm_c) && (!capsOnly || gm_p)) \
                        ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0)); \
                } }
                JUMP(33) JUMP(31) JUMP(18) JUMP(14)
                JUMP(-33) JUMP(-31) JUMP(-18) JUMP(-14)
#undef JUMP
            } else if (gm_t == KING) {
#define STEP(O) { \
                gm_to = (u8)(gm_sq + (O)); \
                if (!(gm_to & 0x88)) { \
                    gm_p = board[gm_to]; \
                    if ((!gm_p || PC(gm_p) != gm_c) && (!capsOnly || gm_p)) \
                        ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0)); \
                } }
                STEP(17) STEP(16) STEP(15) STEP(1)
                STEP(-1) STEP(-15) STEP(-16) STEP(-17)
#undef STEP
            } else {
#define SLIDE(O) \
                gm_to = (u8)(gm_sq + (O)); \
                while (!(gm_to & 0x88)) { \
                    gm_p = board[gm_to]; \
                    if (gm_p) { \
                        if (PC(gm_p) != gm_c) ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0)); \
                        break; \
                    } \
                    if (!capsOnly) ADD_MOVE(MK_MOVE(gm_sq, gm_to, 0)); \
                    gm_to = (u8)(gm_to + (O)); \
                }
                if (gm_t == BISHOP) {
                    SLIDE(17) SLIDE(15) SLIDE(-15) SLIDE(-17)
                } else if (gm_t == ROOK) {
                    SLIDE(16) SLIDE(-16) SLIDE(1) SLIDE(-1)
                } else {
                    SLIDE(17) SLIDE(16) SLIDE(15) SLIDE(1)
                    SLIDE(-1) SLIDE(-15) SLIDE(-16) SLIDE(-17)
                }
#undef SLIDE
            }
        }
    }

    add_castling(list);
    return gm_n;
#endif
}

/* ------------------------------------------------------------------ */
/* make / unmake                                                       */
/* ------------------------------------------------------------------ */

static s16 pval(u8 p, u8 sq)
{
    s16 v;
    if (!p) return 0;
    v = (s16)(pieceVal[PT(p)] + pst_tab(PT(p))[pstIdx[PC(p)][sq]]);
    return (PC(p) == WHITE) ? v : (s16)(-v);
}

void refresh_eval(void)
{
    u8 rank, file, sq, p, t, i;

    evalWhite = 0;
    npm = 0;
    pawnKey = 0;
    for (rank = 0; rank < 8; rank++)
        for (file = 0; file < 8; file++) {
            sq = (u8)((rank << 4) | file);
            p = board[sq];
            if (!p) continue;
            evalWhite = (s16)(evalWhite + pval(p, sq));
            t = PT(p);
            if (t != PAWN && t != KING) npm = (s16)(npm + pieceVal[t]);
            else if (t == PAWN) pawnKey ^= zPiece[p][sq64[sq]];
        }
    /* cache invalidata con chiavi impossibili rispetto al pawnKey
     * corrente: nessun falso hit dopo setup, new_game o undo di coppia */
    for (i = 0; i < 8; i++) pawnCache[i][0] = (u16)(pawnKey ^ 0xFFFFu);
    pawnCi = 0;
}

static u8 is_promo(u16 m)
{
    return (u8)(PT(board[M_FROM(m)]) == PAWN &&
                (M_TO(m) >= 112 || M_TO(m) < 16));
}

static void key_piece(u8 sq, u8 pc)
{
    if (pc) {
        posKey ^= zPiece[pc][sq64[sq]];
        /* le chiamate in make_move coprono gia' partenze, arrivi, catture
         * (anche en passant) e promozioni: la stessa mossa aggiorna
         * l'hash della sola struttura pedoni */
        if (PT(pc) == PAWN) pawnKey ^= zPiece[pc][sq64[sq]];
    }
}

static void make_move(u16 m)
{
    VLOCAL Undo *u;
    VLOCAL u8 from, to, pr, pc, cap, t, c, capSq, np, r, kingTo;

    u = &undos[histPly];
    from = M_FROM(m); to = M_TO(m); pr = M_PROMO(m);
    pc = board[from];

    /* salva lo stato PRIMA di toccare la chiave */
    u->castle   = castle;
    u->ep       = epSq;
    u->halfmove = halfmove;
    u->moved    = pc;
    u->rookFrom = 0xFF;
    u->rookTo   = 0xFF;
    u->kingTo   = to;
    u->key      = posKey;
    u->pawnKey  = pawnKey;
    u->eval     = evalWhite;
    u->npm      = npm;

    t = PT(pc);
    c = PC(pc);
    cap = board[to];
    capSq = to;
    kingTo = to;

    /* arrocco (960): il re arriva sulla casa della propria torre; in
     * alternativa la codifica standard re +/-2 (mosse archiviate). In
     * entrambi i casi non e' una cattura: la torre e' la nostra */
    if (t == KING && (from & 0x70) == (to & 0x70) &&
        (board[to] == MAKE_PIECE(ROOK, c) || to == (u8)(from + 2) ||
         (from >= 2 && to == (u8)(from - 2)))) {
        if (board[to] == MAKE_PIECE(ROOK, c)) {
            u8 kside = (u8)((to & 7) > (from & 7));
            kingTo = (u8)((from & 0x70) | (kside ? 6 : 2));
            u->rookFrom = to;
            u->rookTo   = (u8)((from & 0x70) | (kside ? 5 : 3));
        } else if (to == (u8)(from + 2)) {
            u->rookFrom = (u8)(to + 1);
            u->rookTo   = (u8)(to - 1);
        } else {
            u->rookFrom = (u8)(to - 2);
            u->rookTo   = (u8)(to + 1);
        }
        u->kingTo = kingTo;
        cap = 0;
    }

    if (t == PAWN && cap == 0 && epSq >= 0 && to == (u8)epSq) {
        /* en passant */
        capSq = (u8)((c == WHITE) ? (to - 16) : (to + 16));
        cap = board[capSq];
        board[capSq] = 0;
        key_piece(capSq, cap);
        evalWhite = (s16)(evalWhite - pval(cap, capSq));
        if (PT(cap) != PAWN && PT(cap) != KING) npm = (s16)(npm - pieceVal[PT(cap)]);
    } else if (cap) {
        key_piece(to, cap);
        evalWhite = (s16)(evalWhite - pval(cap, to));
        if (PT(cap) != PAWN && PT(cap) != KING) npm = (s16)(npm - pieceVal[PT(cap)]);
    }
    u->captured = cap;
    u->capSq = capSq;

    board[from] = 0;
    board[to] = pc;
    key_piece(from, pc);
    key_piece(to, pc);
    evalWhite = (s16)(evalWhite + pval(pc, to) - pval(pc, from));

    if (t == PAWN && (to >= 112 || to < 16)) {
        np = MAKE_PIECE(promoType[pr], c);
        board[to] = np;
        key_piece(to, pc);
        key_piece(to, np);
        evalWhite = (s16)(evalWhite + pval(np, to) - pval(pc, to));
        npm = (s16)(npm + pieceVal[promoType[pr]]);
    }
    if (t == PAWN || cap) halfmove = 0;
    else                  halfmove++;   /* altrimenti la regola delle 50 mosse
                                                 * (e il conteggio ripetizioni) non
                                                 * scatta mai */

    if (t == KING) {
        if (u->rookFrom != 0xFF) {
            r = MAKE_PIECE(ROOK, c);
            /* in 960 le case to (= casa della torre), kingTo (colonna
             * c/g) e rookTo (colonna d/f) possono sovrapporsi a coppie:
             * prima si libera la casa della torre, poi si sposta la
             * torre, infine atterra il re */
            board[to] = 0;
            if (u->rookFrom != to) board[u->rookFrom] = 0;
            board[u->rookTo] = r;
            board[kingTo] = pc;
            kingSq[c] = kingTo;
            key_piece(u->rookFrom, r);
            key_piece(u->rookTo, r);
            evalWhite = (s16)(evalWhite + pval(r, u->rookTo) - pval(r, u->rookFrom));
            key_piece(to, pc);
            key_piece(kingTo, pc);
            evalWhite = (s16)(evalWhite - pval(pc, to) + pval(pc, kingTo));
        } else {
            kingSq[c] = to;
        }
    }

    posKey ^= zCastle[castle];
    castle = (u8)(castle & castleMask[from] & castleMask[to]);
    posKey ^= zCastle[castle];

    if (epSq >= 0) posKey ^= zEp[epSq & 7];
    if (t == PAWN && to == (u8)(from + 32)) epSq = (s8)(from + 16);
    else if (t == PAWN && from >= 32 && to == (u8)(from - 32)) epSq = (s8)(from - 16);
    else epSq = -1;
    if (epSq >= 0) posKey ^= zEp[epSq & 7];

    side ^= 1;
    posKey ^= zSide;

    histPly++;
    keyHist[(u16)gamePly + (u16)histPly] = posKey;
}

static void unmake_move(u16 m)
{
    VLOCAL Undo *u;
    VLOCAL u8 from, to;

    from = M_FROM(m); to = M_TO(m);

    histPly--;
    u = &undos[histPly];
    side ^= 1;

    board[from] = u->moved;
    board[to] = 0;
    if (u->captured) board[u->capSq] = u->captured;
    if (u->rookFrom != 0xFF) {            /* arrocco */
        if (u->kingTo != from) board[u->kingTo] = 0;
        board[u->rookFrom] = MAKE_PIECE(ROOK, side);
        /* in 960 rookTo puo' coincidere con rookFrom (torre sulla
         * colonna c/f: non si muove) oppure con from (re che parte
         * dalla colonna d): in entrambi i casi non va azzerata */
        if (u->rookTo != from && u->rookTo != u->rookFrom)
            board[u->rookTo] = 0;
    }
    if (PT(u->moved) == KING) kingSq[PC(u->moved)] = from;

    castle = u->castle;
    epSq = u->ep;
    halfmove = u->halfmove;
    posKey = u->key;
    pawnKey = u->pawnKey;
    evalWhite = u->eval;
    npm = u->npm;
}

u8 push_move(u16 m)
{
    u8 me = side;

    make_move(m);
    if (attacked(kingSq[me], side)) {
        unmake_move(m);
        return 0;
    }
    return 1;
}

void pop_move(u16 m)
{
    unmake_move(m);
}

void commit_move(u16 m)
{
    u16 i;

    make_move(m);
    gamePly++;
    histPly = 0;
    /* La ricerca scrive keyHist[gamePly + histPly] fino a
       gamePly + (MAXSEARCH - 1): compatta PRIMA che gamePly possa
       far sforare il buffer (il vecchio limite MAXKEYS-4 era troppo
       alto e con gamePly=315 + 9 ply scriveva oltre keyHist[319]). */
    if (gamePly >= (u16)(MAXKEYS - MAXSEARCH - 1)) {
        /* compatta la storia: restano le ultime 64 posizioni */
        for (i = 0; i < 64; i++) keyHist[i] = keyHist[gamePly - 63 + i];
        gamePly = 63;
    }
}


/* ------------------------------------------------------------------ */
/* legalita' rapida: scacco e inchiodature calcolati una volta per nodo */
/* ------------------------------------------------------------------ */

static void compute_king_info(void)
{
    VLOCAL u8 s, p, t, k, d, first, us, them;
    VLOCAL s8 off;

    pinToken++;
    if (pinToken == 0) {          /* wrap: invalida tutto, capita ogni 256 nodi */
        u8 z;
        for (z = 0; z < 128; z++) pinStamp[z] = 0;
        pinToken = 1;
    }

    us = side;
    them = (u8)(side ^ 1);
    k = kingSq[us];
    inCheckFlag = attacked(k, them);

    for (d = 0; d < 8; d++) {
        off = qOff[d];
        first = 0xFF;
        s = (u8)(k + off);
        while (!(s & 0x88)) {
            p = board[s];
            if (p) {
                if (first == 0xFF) {
                    if (PC(p) != us) break;
                    first = s;
                } else {
                    if (PC(p) == them) {
                        t = PT(p);
                        if (orthoDir[d] ? (t == ROOK || t == QUEEN)
                                        : (t == BISHOP || t == QUEEN)) {
                            pinKind[first] = pinKindOfDir[d];
                            pinStamp[first] = pinToken;
                        }
                    }
                    break;
                }
            }
            s = (u8)(s + off);
        }
    }
}

/* versione lenta e sempre corretta: applica, verifica, annulla */
static u8 test_legal(u16 m)
{
    VLOCAL u8 me;

    me = side;

    make_move(m);
    if (attacked(kingSq[me], (u8)(me ^ 1))) {
        unmake_move(m);
        return 0;
    }
    unmake_move(m);
    return 1;
}

/* applica la mossa e la tiene: un solo make, usato quando serve il test
   completo (sotto scacco) o per l'en passant */
static u8 push_legal(u16 m)
{
    VLOCAL u8 me;

    me = side;

    make_move(m);
    if (attacked(kingSq[me], (u8)(me ^ 1))) {
        unmake_move(m);
        return 0;
    }
    return 1;
}

/* filtro veloce: usa scacco e inchiodature del nodo corrente */
static u8 is_legal(u16 m)
{
    VLOCAL u8 from, to, pc, kind;

#ifdef FORCE_SLOW_LEGAL
    return test_legal(m);          /* usato solo dai test differenziali */
#else
    if (inCheckFlag) return test_legal(m);

    from = M_FROM(m);
    to = M_TO(m);
    pc = board[from];

    if (PT(pc) == KING) {
        VLOCAL u8 ok;
        /* arrocco: i controlli completi sono in castle_ok (percorsi e
         * case battute); il test generico qui sotto non basterebbe */
        if ((from & 0x70) == (to & 0x70) &&
            (board[to] == MAKE_PIECE(ROOK, side) || to == (u8)(from + 2) ||
             (from >= 2 && to == (u8)(from - 2))))
            return castle_ok(m);
        /* il re va tolto dalla scacchiera: puo' scoprire una linea */
        board[from] = 0;
        ok = (u8)(!attacked(to, (u8)(side ^ 1)));
        board[from] = pc;
        return ok;
    }

    kind = (pinStamp[from] == pinToken) ? pinKind[from] : 0;
    if (kind) {
        switch (kind) {
        case 1:  return (u8)((from & 7) == (to & 7));
        case 2:  return (u8)((from >> 4) == (to >> 4));
        case 3:  return (u8)(((from >> 4) - (from & 7)) == ((to >> 4) - (to & 7)));
        default: return (u8)(((from >> 4) + (from & 7)) == ((to >> 4) + (to & 7)));
        }
    }

    /* l'en passant puo' scoprire il re anche senza pedone inchiodato */
    if (PT(pc) == PAWN && epSq >= 0 && to == (u8)epSq) return test_legal(m);
    return 1;
#endif
}

u8 legal_moves(u16 *list)
{
    u8 n, i, k = 0;

    n = gen_moves(list, 0);
    compute_king_info();
    for (i = 0; i < n; i++)
        if (is_legal(list[i])) {
            list[k] = list[i];
            k++;
        }
    return k;
}

u8 has_legal_moves(void)
{
    static u16 buf[MAXMOVES];
    return (u8)(legal_moves(buf) != 0);
}

/* 1 se chi ha il tratto puo' dare matto con una sola mossa: il matto
 * imminente prevale sulle patte automatiche (regola dei 75 halfmove,
 * ripetizione), che altrimenti chiuderebbero la partita con "PATTA"
 * proprio quando il matto e' a portata. */
u8 mate_in_one(void)
{
    static u16 list[MAXMOVES];
    static u16 buf[MAXMOVES];
    u8 n = legal_moves(list);
    u8 i;

    for (i = 0; i < n; i++) {
        u8 mate;
        if (!push_move(list[i])) continue;
        mate = (u8)(legal_moves(buf) == 0 && in_check());
        pop_move(list[i]);
        if (mate) return 1;
    }
    return 0;
}

/* L'UI puo' mandare l'arrocco come re +/-2 (tastiera e1g1): lo si traduce
 * nella forma re-prende-torre usata dal 960; le mosse normali restano
 * invariate. */
u16 castle_normalize(u16 m)
{
    u8 from = M_FROM(m), to = M_TO(m);

    if (PT(board[from]) == KING && PC(board[from]) == side &&
        (from & 0x70) == (to & 0x70) &&
        board[to] != MAKE_PIECE(ROOK, side)) {
        if (to == (u8)(from + 2))
            return MK_MOVE(from, rookHome[side][1], 0);
        if (from >= 2 && to == (u8)(from - 2))
            return MK_MOVE(from, rookHome[side][0], 0);
    }
    return m;
}

/* ------------------------------------------------------------------ */
/* struttura pedoni (da chess2026)                                     */
/* ------------------------------------------------------------------ */

/* bonus pedone passato per traversa di avanzamento (bianco: r = 1..6,
 * nero: 7 - r): cresce veloce vicino alla promozione, 0 sulle traverse
 * impossibili per un pedone. dblPen/isoPen indicizzate per numero di
 * pedoni: raddoppiati -12 per pedone in eccesso, isolati -14 a pedone.
 * Bonus max 80 < minimo MVV-LVA 100: l'ordinamento resta stabile */
static const s8 passBonus[8] = { 0, 2, 6, 14, 28, 50, 80, 0 };
static const s8 dblPen[8]    = { 0, 12, 24, 36, 48, 60, 72, 84 };
static const s8 isoPen[9]    = { 0, 14, 28, 42, 56, 70, 84, 98, 112 };

static s16 pawn_calc(void)
{
    u8 f, r, s, p;
    s16 v;

    for (f = 0; f < 10; f++) {
        pwWCnt[f] = 0; pwBCnt[f] = 0;
        pwWTop[f] = 0; pwBBot[f] = 8;
    }
    /* una colonna alla volta: il bianco piu' spinto e' l'ultimo visto
     * (le traverse crescono), il nero piu' avanzato e' il primo visto */
    for (f = 0; f < 8; f++) {
        pwW = 0; pwB = 0; pwWt = 0; pwBb = 8;
        for (r = 0, s = f; r < 8; r++, s += 16) {
            p = board[s];
            if (!p || PT(p) != PAWN) continue;
            if (PC(p) == WHITE) { pwW++; pwWt = r; }
            else { if (pwB == 0) pwBb = r; pwB++; }
        }
        pwWCnt[f + 1] = pwW; pwBCnt[f + 1] = pwB;
        pwWTop[f + 1] = pwWt; pwBBot[f + 1] = pwBb;
    }
    /* penalita' e passati nella stessa passata: il bianco in colonna f
     * alla traversa r e' passato se non esiste pedone nero (traversa < r)
     * in f-1..f+1, cioe' pwBBot >= r su tutte; per il nero vale il
     * simmetrico con pwWTop <= r. Bonus solo al pedone piu' avanzato */
    v = 0;
    for (f = 1; f < 9; f++) {
        r = pwWTop[f];
        if (pwWCnt[f]) {
            v = (s16)(v - dblPen[pwWCnt[f] - 1]);
            if (pwWCnt[f - 1] == 0 && pwWCnt[f + 1] == 0)
                v = (s16)(v - isoPen[pwWCnt[f]]);
            if (pwBBot[f - 1] >= r && pwBBot[f] >= r && pwBBot[f + 1] >= r)
                v = (s16)(v + passBonus[r]);
        }
        r = pwBBot[f];
        if (pwBCnt[f]) {
            v = (s16)(v + dblPen[pwBCnt[f] - 1]);
            if (pwBCnt[f - 1] == 0 && pwBCnt[f + 1] == 0)
                v = (s16)(v + isoPen[pwBCnt[f]]);
            if (pwWTop[f - 1] <= r && pwWTop[f] <= r && pwWTop[f + 1] <= r)
                v = (s16)(v - passBonus[7 - r]);
        }
    }
    return v;
}

/* cache a 8 voci indicizzata dal pawnKey: il punteggio dipende solo dalla
 * struttura pedoni, quindi ogni struttura si calcola una volta per ricerca
 * anche se evaluate() gira a migliaia di foglie */
static s16 pawn_struct(void)
{
    u8 i;
    s16 v;

    for (i = 0; i < 8; i++)
        if (pawnCache[i][0] == pawnKey)
            return (s16)pawnCache[i][1];
    v = pawn_calc();
    pawnCache[pawnCi][0] = pawnKey;
    pawnCache[pawnCi][1] = (u16)v;
    pawnCi = (u8)((pawnCi + 1) & 7);
    return v;
}

/* ------------------------------------------------------------------ */
/* valutazione                                                         */
/* ------------------------------------------------------------------ */

s16 evaluate(void)
{
    VLOCAL s16 v;
    VLOCAL u8 iw, ib;

    v = evalWhite;

    v = (s16)(v + pawn_struct());

    if (npm <= 1300) {
        iw = pstIdx[WHITE][kingSq[WHITE]];
        ib = pstIdx[BLACK][kingSq[BLACK]];
        v = (s16)(v + pstKingEnd[iw] - pstKing[iw]);
        v = (s16)(v - (pstKingEnd[ib] - pstKing[ib]));
    }
    return (side == WHITE) ? v : (s16)(-v);
}

/* ------------------------------------------------------------------ */
/* regole di patta                                                     */
/* ------------------------------------------------------------------ */

u8 repetition_count(void)
{
    u16 i;                    /* u16: lim puo' superare 255 (halfmove e' u16) */
    u8  cnt = 0;
    u16 base = (u16)((u16)gamePly + (u16)histPly);
    u16 lim = halfmove;

    /* la chiave contiene il lato al tratto: bastano le posizioni a
       distanza pari (meta' del lavoro), e sotto le 8 semimosse una
       ripetizione e' impossibile */
    if (halfmove < 8) return 0;
    if (lim > base) lim = base;
    for (i = 2; i <= lim; i += 2)
        if (keyHist[base - i] == keyHist[base]) cnt++;
    return cnt;
}

u8 fifty_moves(void)
{
    return (u8)(halfmove >= 100);
}

u8 insufficient_material(void)
{
    u8 rank, file, sq, p, t, c;
    u8 nw = 0, nb = 0, bw = 0, bb = 0, bwcol = 0, bbcol = 0;

    for (rank = 0; rank < 8; rank++)
        for (file = 0; file < 8; file++) {
            sq = (u8)((rank << 4) | file);
            p = board[sq];
            if (!p) continue;
            t = PT(p);
            c = PC(p);
            if (t == PAWN || t == ROOK || t == QUEEN) return 0;
            if (t == KNIGHT) {
                if (c == WHITE) nw++; else nb++;
            } else if (t == BISHOP) {
                if (c == WHITE) { bw++; bwcol = (u8)(((rank + file) & 1)); }
                else            { bb++; bbcol = (u8)(((rank + file) & 1)); }
            }
        }

    if (nw + nb + bw + bb == 0) return 1;      /* K vs K */
    if (nw + nb + bw + bb == 1) return 1;      /* K+pezzo minore vs K */
    if (nw == 0 && nb == 0 && bw == 1 && bb == 1 && bwcol == bbcol)
        return 1;                              /* alfieri dello stesso colore */
    if (nw == 2 && nb == 0 && bw == 0 && bb == 0) return 1;  /* KNN vs K */
    return 0;
}

/* ------------------------------------------------------------------ */
/* ricerca                                                             */
/* ------------------------------------------------------------------ */

u8 quiesceMax = 4;      /* profondita' massima della quiescenza */
u8 thinkSeconds = 0;    /* 0 = nessun limite di tempo */
u8 thinkDepth;          /* ultima profondita' completata */
/* 1 = la ricerca ignora i tagli di patta automatica (50/75 halfmove e
 * ripetizione): serve al probe dei matti in orizzonte del firmware */
u8 blindDraws = 0;

static u16 killer[MAXPLY][2];   /* mosse che hanno causato un taglio */

static u32 nodeLimit;
static u32 deadlineTicks;
static u8  stopFlag;
static u16 prevBest;

static void time_check(void)
{
    if (deadlineTicks && (nodes & 0x0F) == 0 && (u32)clock() >= deadlineTicks)
        stopFlag = 1;
}

static s16 move_score(u16 m)
{
    VLOCAL u8 from, to, pc, cap;
    VLOCAL s16 s;

    from = M_FROM(m); to = M_TO(m);
    pc = board[from]; cap = board[to];
    s = 0;

    if (cap) s = (s16)(10 * pieceVal[PT(cap)] - pieceVal[PT(pc)]);
    else if (PT(pc) == PAWN && epSq >= 0 && to == (u8)epSq)
        s = (s16)(10 * pieceVal[PAWN] - pieceVal[PAWN]);
    if (PT(pc) == PAWN && (to >= 112 || to < 16))
        s = (s16)(s + 800 + pieceVal[promoType[M_PROMO(m)]]);
    return s;
}

static void pick_swap(u16 *list, s16 *sc, u8 i, u8 bj)
{
    VLOCAL u16 tm;
    VLOCAL s16 ts;
    tm = list[i]; list[i] = list[bj]; list[bj] = tm;
    ts = sc[i];   sc[i] = sc[bj];     sc[bj] = ts;
}

static u8 is_tactical(u16 m)
{
    VLOCAL u8 to, pc;

    to = M_TO(m);
    pc = board[M_FROM(m)];

    if (board[to]) return 1;
    if (PT(pc) == PAWN) {
        if (to >= 112 || to < 16) return 1;              /* promozione */
        if (epSq >= 0 && to == (u8)epSq) return 1;       /* en passant */
    }
    return 0;
}

/* porta davanti le mosse tattiche: cosi' l'ordinamento alpha-beta
   costa O(n) invece di O(n^2) su tutte le mosse */
static u8 partition_tactical(u16 *list, u8 n)
{
    VLOCAL u8 i, k;
    VLOCAL u16 t;

    k = 0;

    for (i = 0; i < n; i++)
        if (is_tactical(list[i])) {
            t = list[i]; list[i] = list[k]; list[k] = t;
            k++;
        }
    return k;
}

/* sposta mv in posizione pos (se presente in [pos,n)) */
static u8 promote_move(u16 *list, u8 n, u8 pos, u16 mv)
{
    VLOCAL u8 j;
    VLOCAL u16 t;

    for (j = pos; j < n; j++)
        if (list[j] == mv) {
            t = list[j]; list[j] = list[pos]; list[pos] = t;
            return (u8)(pos + 1);
        }
    return pos;
}

static u16 pick(u16 *list, s16 *sc, u8 n, u8 i)
{
    VLOCAL u8 j, bj;
    VLOCAL s16 bs, v;

    bj = i; bs = -30000;

    for (j = i; j < n; j++) {
        v = sc[j];
        if (v > bs) { bs = v; bj = j; }
    }
    pick_swap(list, sc, i, bj);
    return list[i];
}

static u16 pick_root(u16 *list, s16 *sc, u8 n, u8 i, u16 pref)
{
    static u8 j, bj;
    static s16 bs, v;

    bj = i; bs = -30000;

    for (j = i; j < n; j++) {
        v = sc[j];
        if (list[j] == pref) v = (s16)(v + 20000);
        if (v > bs) { bs = v; bj = j; }
    }
    pick_swap(list, sc, i, bj);
    return list[i];
}

static s16 quiesce(s16 alpha, s16 beta, u8 ply, u8 qd)
{
    u16 *list;
    s16 *sc;
    u8 n, i, from, to, pc, chk, legal = 0, svTok;
    u16 m;
    s16 stand = 0, score, best;

    nodes++;
    if (nodes >= nodeLimit) { stopFlag = 1; return alpha; }
    time_check();
    if (stopFlag) return alpha;
    if (ply >= (u8)(MAXPLY - 1) || qd >= quiesceMax) return evaluate();

    list = moveBuf[ply];
    sc = scoreBuf[ply];
    n = gen_moves(list, 1);
    compute_king_info();
    chk = inCheckFlag;
    svTok = pinToken;

    if (chk) {
        /* sotto scacco: niente stand-pat, si cercano tutte le evasioni */
        n = gen_moves(list, 0);
        best = -EVAL_INF;
    } else {
        stand = evaluate();
        if (stand >= beta) return beta;
        if (stand > alpha) alpha = stand;
        best = alpha;
    }

    for (i = 0; i < n; i++) sc[i] = move_score(list[i]);
    for (i = 0; i < n; i++) {
        m = pick(list, sc, n, i);
        if (!chk) {
            from = M_FROM(m);
            to = M_TO(m);
            pc = board[from];
            if (PT(pc) != PAWN && board[to] &&
                (s16)(stand + pieceVal[PT(board[to])] + 200) <= alpha)
                continue;
        }
        if (chk) {
            if (!push_legal(m)) continue;
        } else {
            if (!is_legal(m)) continue;
            make_move(m);
        }
        legal = 1;
        score = (s16)(-quiesce((s16)-beta, (s16)-alpha, (u8)(ply + 1), (u8)(qd + 1)));
        unmake_move(m);
        pinToken = svTok;           /* invalida le inchiodature del figlio */
        inCheckFlag = chk;
        if (stopFlag) return alpha;
        if (score > best) best = score;
        if (best > alpha) alpha = best;
        if (alpha >= beta) return beta;
    }
    if (chk && !legal) return (s16)(-(EVAL_MATE - (s16)ply));
    return best;
}

static s16 search(s8 depth, s16 alpha, s16 beta, u8 ply)
{
    u16 *list;
    s16 *sc;
    u8 n, i, k, kq, ord, chk, legal = 0, svTok;
    u16 m;
    s16 score, best = -EVAL_INF;

    nodes++;
    if (nodes >= nodeLimit) { stopFlag = 1; return 0; }
    time_check();
    if (stopFlag) return 0;
    if (ply >= (u8)(MAXPLY - 1)) return evaluate();
    if (!blindDraws) {
        if (halfmove >= 100) return 0;
    }
    /* il taglio ripetizione resta attivo ANCHE in ricerca cieca: senza,
     * chi ha un vantaggio netto spazza avanti e indietro (le ripetizioni
     * valgono quanto il vantaggio) e la partita chiude su tripla/75
     * mentre il matto tecnico era a portata di mano; con il taglio, le
     * posizioni ripetute valgono 0: chi vince le evita e progredisce
     * verso il matto, chi perde le cerca e si salva con la patta */
    if (halfmove >= 8 && repetition_count()) return 0;
    if (depth <= 0) return quiesce(alpha, beta, ply, 0);

    list = moveBuf[ply];
    sc = scoreBuf[ply];
    n = gen_moves(list, 0);
    compute_king_info();
    chk = inCheckFlag;
    svTok = pinToken;

    k = partition_tactical(list, n);
    for (i = 0; i < k; i++) sc[i] = move_score(list[i]);
    i = k;
    if (killer[ply][0]) i = promote_move(list, n, i, killer[ply][0]);
    if (killer[ply][1]) i = promote_move(list, n, i, killer[ply][1]);
    kq = i;
    if (kq > k) {                   /* i killer sopra la history (95) */
        sc[k] = 95;
        if (kq > k + 1) sc[k + 1] = 95;
    }
    ord = kq;
    if (depth >= 2) {
        /* dai nodi a depth 2 in su ordina anche le tranquille con la
         * history: il costo della selezione e' ripagato dai tagli */
        ord = n;
        for (i = kq; i < n; i++)
            sc[i] = (s16)histTab[board[M_FROM(list[i])]][sq64[M_TO(list[i])]];
    }
    for (i = 0; i < n; i++) {
        m = (i < ord) ? pick(list, sc, ord, i) : list[i];
        if (chk) {
            if (!push_legal(m)) continue;
        } else {
            if (!is_legal(m)) continue;
            make_move(m);
        }
        legal = 1;
        score = (s16)(-search((s8)(depth - 1), (s16)-beta, (s16)-alpha, (u8)(ply + 1)));
        unmake_move(m);
        pinToken = svTok;
        inCheckFlag = chk;
        if (stopFlag) return 0;
        if (score > best) best = score;
        if (best > alpha) alpha = best;
        if (alpha >= beta) {
            if (!is_tactical(m)) {          /* killer e history: solo tranquille */
                /* history limitata: l'incremento netto e' bonus - v/4, cosi'
                 * il valore si assesta verso 4*bonus senza incollarsi al
                 * tetto come la vecchia saturazione. Nessuna moltiplica
                 * o divisione: solo shift */
                u8 pc2 = board[M_FROM(m)];
                u8 *hp = &histTab[pc2][sq64[M_TO(m)]];
                s16 hv = (s16)((s16)*hp + (s16)((depth + 1) * (depth + 1))
                               - (s16)(*hp >> 2));
                *hp = (u8)((hv > 90) ? 90 : hv);
                killer[ply][1] = killer[ply][0];
                killer[ply][0] = m;
            }
            break;
        }
    }
    if (!legal) return chk ? (s16)(-(EVAL_MATE - (s16)ply)) : 0;
    return best;
}

u16 think(u8 maxDepth, u32 maxNodes, s16 *score)
{
    static u16 rootList[MAXMOVES];
    static s16 rootSc[MAXMOVES];
    u8 n, i, d;
    u16 m, bestMove;
    s16 alpha, best, s;

    nodes = 0;
    thinkDepth = 0;
    stopFlag = 0;
    for (i = 0; i < MAXPLY; i++) {
        killer[i][0] = 0;
        killer[i][1] = 0;
    }
    nodeLimit = (maxNodes == 0) ? 0xFFFFFFFFUL : maxNodes;
    deadlineTicks = 0;
    if (thinkSeconds)
        deadlineTicks = (u32)clock() + (u32)thinkSeconds * (u32)CLOCKS_PER_SEC;
    histPly = 0;
    prevBest = 0;

    n = legal_moves(rootList);
    if (n == 0) { *score = 0; return MOVE_NONE; }

    for (i = 0; i < n; i++) rootSc[i] = move_score(rootList[i]);
    bestMove = rootList[0];
    *score = 0;

    for (d = 1; d <= maxDepth; d++) {
        alpha = -EVAL_INF;
        best = -EVAL_INF;
        for (i = 0; i < n; i++) {
            m = pick_root(rootList, rootSc, n, i, prevBest);
            if (!push_move(m)) continue;
            s = (s16)(-search((s8)(d - 1), (s16)-EVAL_INF, (s16)-alpha, 1));
            pop_move(m);
            if (stopFlag) break;
            if (s > best) { best = s; bestMove = m; }
            if (best > alpha) alpha = best;
        }
        if (stopFlag) break;
        *score = best;
        thinkDepth = d;
        prevBest = bestMove;
        if (best >= EVAL_MATE - 200 || best <= -(EVAL_MATE - 200)) break;
        if (maxNodes && nodes >= maxNodes) break;
    }

    histPly = 0;
    return bestMove;
}

/* ------------------------------------------------------------------ */
/* parsing mosse                                                       */
/* ------------------------------------------------------------------ */

static char lowerc(char ch)
{
    if (ch >= 'A' && ch <= 'Z') return (char)(ch - 'A' + 'a');
    return ch;
}

u16 parse_move(const char *s)
{
    static u16 list[MAXMOVES];
    char f1, r1, f2, r2;
    u8 from, to, promo = PROMO_Q;
    u8 n, i;

    while (*s == ' ' || *s == '\t') s++;
    f1 = lowerc(*s);
    if (f1 < 'a' || f1 > 'h') return MOVE_NONE;
    s++;
    r1 = *s;
    if (r1 < '1' || r1 > '8') return MOVE_NONE;
    s++;
    if (*s == '-' || *s == 'x' || *s == ' ' || *s == ':') s++;
    f2 = lowerc(*s);
    if (f2 < 'a' || f2 > 'h') return MOVE_NONE;
    s++;
    r2 = *s;
    if (r2 < '1' || r2 > '8') return MOVE_NONE;
    s++;
    switch (lowerc(*s)) {
        case 'n': promo = PROMO_N; break;
        case 'b': promo = PROMO_B; break;
        case 'r': promo = PROMO_R; break;
        case 'q': promo = PROMO_Q; break;
        default: break;
    }

    from = (u8)(((r1 - '1') << 4) | (f1 - 'a'));
    to   = (u8)(((r2 - '1') << 4) | (f2 - 'a'));

    n = legal_moves(list);
    for (i = 0; i < n; i++) {
        if (M_FROM(list[i]) != from || M_TO(list[i]) != to) continue;
        if (is_promo(list[i])) {
            if (M_PROMO(list[i]) == promo) return list[i];
        } else {
            return list[i];
        }
    }
    return MOVE_NONE;
}
