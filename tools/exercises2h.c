/*
 * exercises2h.c - genera esp32/exercises.h e c64/exercises.h da
 * tools/exercises.txt, validando posizioni e soluzioni con il motore
 * vero (legal_moves, in_check).
 *
 * Formato di tools/exercises.txt: blocchi di 4 righe separati da una
 * riga vuota (righe che iniziano con '#' ignorate):
 *   nome (per il menu C64, max 31 caratteri)
 *   FEN
 *   target vincitore obiettivo   (target: 0 = tecnica, N = matto in N;
 *                                 vincitore: 'w' o 'b'; obiettivo max 13)
 *   soluzione SAN ('-' = nessuna fissata: esercizio tecnico, max 22)
 *
 * Per ogni esercizio:
 *  - il FEN viene caricato nel motore (legalita': un re per lato, il
 *    lato NON di tratto non deve essere in scacco, mosse legali > 0);
 *  - se target > 0 la soluzione SAN viene applicata mossa per mossa con
 *    legal_moves(), deve terminare con SCACCO MATTO e il numero di mosse
 *    del vincitore deve corrispondere al TARGET;
 *  - se target = 0 la soluzione e' '-' (l'esercizio e' tecnico: la linea
 *    giusta dipende dalle risposte del difensore).
 *
 * Le posizioni e le soluzioni dei mati sono verificate anche a monte con
 * python-chess (ricerca esaustiva) e Stockfish; qui il motore fa da
 * controllore finale della coerenza FEN/SAN/dati generati.
 *
 * Build (PC): gcc -I esp32 tools/exercises2h.c esp32/chess.c -o /tmp/exercises2h
 * Run:        /tmp/exercises2h tools/exercises.txt esp32/exercises.h c64/exercises.h
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "chess.h"
#include "san_tool.h"

#define MAXEX    64
#define LABELMAX 32
#define GOALMAX  14          /* 13 caratteri + nul: entra nel pannello  */
#define SOLMAX   24          /* 22 caratteri + nul: SOL:9 + riga 13     */

static char  xlabel[MAXEX][LABELMAX];
static char  xgoal[MAXEX][GOALMAX];
static char  xsol[MAXEX][SOLMAX];
static u8    xboard[MAXEX][64];     /* a8..h1 */
static u8    xside[MAXEX];
static u8    xcastle[MAXEX];
static u8    xep[MAXEX];            /* 0xFF = nessuna */
static u8    xwinner[MAXEX];
static u8    xtarget[MAXEX];
static int   nex = 0;

static int piece_from_char(char c)
{
    switch (c) {
        case 'P': case 'p': return PAWN;
        case 'N': case 'n': return KNIGHT;
        case 'B': case 'b': return BISHOP;
        case 'R': case 'r': return ROOK;
        case 'Q': case 'q': return QUEEN;
        case 'K': case 'k': return KING;
    }
    return -1;
}

/* carica il FEN nella board del motore; ritorna 0 ok */
static int parse_fen(const char *fen, u8 *castleOut, s8 *epOut, u8 *sideOut)
{
    char buf[128];
    char *f[8];
    int nf = 0, rank = 7, file = 0, i;
    char *p;

    strncpy(buf, fen, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    p = strtok(buf, " \t");
    while (p && nf < 8) { f[nf++] = p; p = strtok(NULL, " \t"); }
    if (nf < 2) return -1;

    for (i = 0; i < 128; i++) board[i] = 0;
    p = f[0];
    while (*p) {
        char c = *p++;
        if (c == '/') { rank--; file = 0; continue; }
        if (c >= '1' && c <= '8') { file += c - '0'; continue; }
        {
            int t = piece_from_char(c);
            u8 col = (c >= 'a' && c <= 'z') ? BLACK : WHITE;
            if (t < 0 || rank < 0 || file > 7) return -1;
            board[(rank << 4) | file] = (u8)(t | (col << 3));
            file++;
        }
    }
    if (rank != 0 || file != 8) return -1;

    *sideOut = (f[1][0] == 'b') ? BLACK : WHITE;

    *castleOut = 0;
    if (nf >= 3 && strcmp(f[2], "-") != 0)
        for (p = f[2]; *p; p++) {
            if (*p == 'K') *castleOut |= C_WK;
            if (*p == 'Q') *castleOut |= C_WQ;
            if (*p == 'k') *castleOut |= C_BK;
            if (*p == 'q') *castleOut |= C_BQ;
        }

    *epOut = -1;
    if (nf >= 4 && f[3][0] >= 'a' && f[3][0] <= 'h')
        *epOut = (s8)(((f[3][1] - '1') << 4) | (f[3][0] - 'a'));

    return 0;
}

/* posizione corrente del motore -> board a8..h1 (64 byte) */
static void board_to_64(u8 *out)
{
    int i;
    for (i = 0; i < 64; i++)
        out[i] = board[(u8)(((7 - (i >> 3)) << 4) | (i & 7))];
}

static int load_position(const char *name, const char *fen)
{
    u8 castle, s;
    s8 ep;
    u8 sq, kw, kb;

    if (parse_fen(fen, &castle, &ep, &s) != 0) {
        fprintf(stderr, "ERRORE %s: FEN non valido: %s\n", name, fen);
        return 1;
    }
    side = s;
    castle = castle;
    epSq = ep;
    halfmove = 0;

    kw = kb = 0;
    for (sq = 0; sq < 128; sq++) {
        if (sq & 0x88) continue;
        if (PT(board[sq]) == KING) {
            kingSq[PC(board[sq])] = sq;
            if (PC(board[sq]) == WHITE) kw++; else kb++;
        }
    }
    if (kw != 1 || kb != 1) {
        fprintf(stderr, "ERRORE %s: %d re bianchi, %d neri\n", name, kw, kb);
        return 1;
    }

    refresh_eval();
    compute_key();
    reset_history();

    /* il lato NON di tratto non deve essere in scacco (posizione illegale) */
    if (in_check_of((u8)(side ^ 1))) {
        fprintf(stderr, "ERRORE %s: il lato non di tratto e' in scacco\n", name);
        return 1;
    }
    if (legal_moves(sanList) == 0) {
        fprintf(stderr, "ERRORE %s: nessuna mossa legale per il lato di tratto\n", name);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    FILE *in, *out;
    char line[8192];
    int warn = 0, i, j;
    int labW, goalW, solW;

    if (argc < 4) {
        fprintf(stderr, "uso: %s <exercises.txt> <esp32/exercises.h> <c64/exercises.h>\n",
                argv[0]);
        return 1;
    }
    in = fopen(argv[1], "r");
    if (!in) { perror(argv[1]); return 1; }

    init_engine();

    while (fgets(line, sizeof(line), in)) {
        char name[LABELMAX], fen[128], meta[64], sans[512], *tok;
        char goal[GOALMAX], wch;
        int target, glen, plies = 0;
        u8 winner, firstSide, lastMover;

        if (line[0] == '#') continue;
        if (sscanf(line, " %31[^\n]", name) != 1) continue;
        if (!fgets(line, sizeof(line), in) ||
            sscanf(line, " %127[^\n]", fen) != 1) { fprintf(stderr, "file malformato\n"); return 1; }
        if (!fgets(line, sizeof(line), in) ||
            sscanf(line, " %63[^\n]", meta) != 1) { fprintf(stderr, "file malformato\n"); return 1; }
        if (!fgets(line, sizeof(line), in) ||
            sscanf(line, " %511[^\n]", sans) != 1) { fprintf(stderr, "file malformato\n"); return 1; }
        (void)fgets(line, sizeof(line), in);    /* riga vuota */

        if (nex >= MAXEX) { fprintf(stderr, "troppi esercizi\n"); return 1; }

        goal[0] = 0;
        if (sscanf(meta, " %d %c %13[^\n]", &target, &wch, goal) < 2) {
            fprintf(stderr, "ERRORE %s: riga TARGET illeggibile: %s\n", name, meta);
            return 1;
        }
        if (target < 0 || target > 2) {
            fprintf(stderr, "ERRORE %s: target %d non valido (0, 1 o 2)\n", name, target);
            return 1;
        }
        winner = (wch == 'b') ? BLACK : WHITE;
        glen = (int)strlen(goal);

        if (load_position(name, fen)) return 1;

        board_to_64(xboard[nex]);
        xside[nex]   = side;
        xcastle[nex] = castle;
        xep[nex]     = (epSq < 0) ? 0xFF : (u8)epSq;
        xwinner[nex] = winner;
        xtarget[nex] = (u8)target;
        strncpy(xlabel[nex], name, LABELMAX - 1);
        xlabel[nex][LABELMAX - 1] = 0;
        strncpy(xgoal[nex], goal, GOALMAX - 1);
        xgoal[nex][GOALMAX - 1] = 0;
        firstSide = side;

        if (strcmp(sans, "-") != 0) {
            if (strlen(sans) > SOLMAX - 2) {
                fprintf(stderr, "ERRORE %s: soluzione di %d caratteri (max %d)\n",
                        name, (int)strlen(sans), SOLMAX - 2);
                return 1;
            }
            /* la copia va fatta PRIMA: strtok qui sotto spezza sans in proprio */
            strncpy(xsol[nex], sans, SOLMAX - 1);
            xsol[nex][SOLMAX - 1] = 0;
            tok = strtok(sans, " \t");
            while (tok) {
                u16 m = match_san(tok);
                char want[16], got[16];
                if (m == MOVE_NONE) {
                    fprintf(stderr, "ERRORE %s: mossa illegale/non trovata: %s "
                            "(semimossa %d)\n", name, tok, plies);
                    return 1;
                }
                san_of_move(m, got);
                norm(tok, want);
                if (strcmp(got, want) != 0) {
                    printf("NOTA %s: SAN '%s' ricalcolata '%s'\n", name, want, got);
                    warn++;
                }
                commit_move(m);
                plies++;
                tok = strtok(NULL, " \t");
            }

            /* conta le mosse del vincitore (chi muove per primo alterna) */
            lastMover = (u8)((firstSide + (plies - 1)) & 1);
            if (target > 0) {
                int wPlies = (firstSide == winner) ? (plies + 1) / 2 : plies / 2;
                if (legal_moves(sanList) != 0 || !in_check()) {
                    fprintf(stderr, "ERRORE %s: la soluzione NON termina con scacco matto\n", name);
                    return 1;
                }
                if (lastMover != winner) {
                    fprintf(stderr, "ERRORE %s: l'ultima mossa non e' del vincitore\n", name);
                    return 1;
                }
                if (wPlies != target) {
                    fprintf(stderr, "ERRORE %s: TARGET %d ma la soluzione ne usa %d\n",
                            name, target, wPlies);
                    return 1;
                }
            } else if (lastMover != winner) {
                fprintf(stderr, "NOTA %s: l'ultima mossa della linea non e' del vincitore\n", name);
            }
        } else {
            if (target > 0) {
                fprintf(stderr, "ERRORE %s: TARGET > 0 richiede una soluzione\n", name);
                return 1;
            }
            strcpy(xsol[nex], "-");
        }

        printf("%2d. %-24s FEN ok, obiettivo '%s', %d semimosse validate\n",
               nex + 1, name, goal, plies);
        nex++;
    }
    fclose(in);
    if (nex == 0) { fprintf(stderr, "nessun esercizio nel file\n"); return 1; }

    /* larghezze esatte per l'header C64: ogni byte di RODATA risparmiato
     * e' un byte che la BSS (che deve fermarsi a $A000, con lo stack sopra)
     * non viene spinto oltre il limite */
    {
        int maxL = 1, maxG = 1, maxS = 2;
        for (i = 0; i < nex; i++) {
            int l = (int)strlen(xlabel[i]);
            int g = (int)strlen(xgoal[i]);
            int s = (int)strlen(xsol[i]);
            if (l > maxL) maxL = l;
            if (g > maxG) maxG = g;
            if (s > maxS) maxS = s;
        }
        labW = maxL + 1;
        goalW = maxG + 1;
        solW = maxS + 1;
    }

    /* ---- esp32/exercises.h ---- */
    out = fopen(argv[2], "w");
    if (!out) { perror(argv[2]); return 1; }
    fprintf(out,
        "/* exercises.h - esercizi: posizioni iniziali e metadati.\n"
        " * GENERATO da tools/exercises2h.c: NON modificare a mano.\n"
        " * Board a8..h1 (64 byte), codifica pezzi del motore (chess.h).\n"
        " * Posizioni e soluzioni validate con legal_moves()/in_check().\n"
        " */\n"
        "#ifndef EXERCISES_H\n"
        "#define EXERCISES_H\n\n"
        "#include \"chess.h\"\n\n"
        "#define EX_COUNT %d\n\n"
        "static const u8 exBoard[EX_COUNT][64] = {\n", nex);
    for (i = 0; i < nex; i++) {
        fprintf(out, "    /* %s */\n    {", xlabel[i]);
        for (j = 0; j < 64; j++)
            fprintf(out, "%d%s", xboard[i][j], j < 63 ? "," : "");
        fprintf(out, "},\n");
    }
    fprintf(out, "};\n\n/* lato di tratto alla posizione iniziale */\n"
                 "static const u8 exSide[EX_COUNT] = { ");
    for (i = 0; i < nex; i++) fprintf(out, "%d%s", xside[i], i + 1 < nex ? ", " : "");
    fprintf(out, " };\n\n/* il lato che gioca l'umano (quello che risolve) */\n"
                 "static const u8 exWinner[EX_COUNT] = { ");
    for (i = 0; i < nex; i++) fprintf(out, "%d%s", xwinner[i], i + 1 < nex ? ", " : "");
    fprintf(out, " };\n\n#endif /* EXERCISES_H */\n");
    fclose(out);

    /* ---- c64/exercises.h (tipi indipendenti dal motore) ---- */
    out = fopen(argv[3], "w");
    if (!out) { perror(argv[3]); return 1; }
    fprintf(out,
        "/* exercises.h - esercizi: etichette, obiettivi, soluzioni e board\n"
        " * per la UI C64. GENERATO da tools/exercises2h.c: NON modificare a\n"
        " * mano. Board a8..h1 (64 byte), codifica pezzi (t | colore<<3) come\n"
        " * in chessui.c. Deve restare allineato con esp32/exercises.h.\n"
        " */\n"
        "#ifndef C64_EXERCISES_H\n"
        "#define C64_EXERCISES_H\n\n"
        "#define EX_COUNT %d\n\n"
        "static const char exLabel[EX_COUNT][%d] = {\n", nex, labW);
    for (i = 0; i < nex; i++)
        fprintf(out, "    \"%s\",\n", xlabel[i]);
    fprintf(out, "};\n\n/* obiettivo (max 13 caratteri: entra nel pannello) */\n"
                 "static const char exGoal[EX_COUNT][%d] = {\n", goalW);
    for (i = 0; i < nex; i++)
        fprintf(out, "    \"%s\",\n", xgoal[i]);
    fprintf(out, "};\n\n/* soluzione in SAN ('-' = nessuna fissata: esercizio\n"
                 " * tecnico, la linea dipende dalle risposte del difensore) */\n"
                 "static const char exSol[EX_COUNT][%d] = {\n", solW);
    for (i = 0; i < nex; i++)
        fprintf(out, "    \"%s\",\n", xsol[i]);
    fprintf(out, "};\n\nstatic const unsigned char exBoard[EX_COUNT][64] = {\n");
    for (i = 0; i < nex; i++) {
        fprintf(out, "    /* %s */\n    {", xlabel[i]);
        for (j = 0; j < 64; j++)
            fprintf(out, "%d%s", xboard[i][j], j < 63 ? "," : "");
        fprintf(out, "},\n");
    }
    fprintf(out, "};\n\n/* lato di tratto alla posizione iniziale */\n"
                 "static const unsigned char exSide[EX_COUNT] = { ");
    for (i = 0; i < nex; i++) fprintf(out, "%d%s", xside[i], i + 1 < nex ? ", " : "");
    fprintf(out, " };\n\n/* il lato che gioca l'umano (quello che risolve) */\n"
                 "static const unsigned char exWinner[EX_COUNT] = { ");
    for (i = 0; i < nex; i++) fprintf(out, "%d%s", xwinner[i], i + 1 < nex ? ", " : "");
    fprintf(out, " };\n\n#endif /* C64_EXERCISES_H */\n");
    fclose(out);

    printf("%d esercizi, %d note SAN\n", nex, warn);
    return 0;
}
