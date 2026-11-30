# ESERCIZI - 50 posizioni verificate

Sostituisce la vecchia sezione FINALI: 50 esercizi (mati in 1 e 2 piu'
tecniche sui finali), tutti con bianco al tratto e l'umano che gioca il
bianco. Le posizioni sono in `tools/exercises.txt`; gli header
`esp32/exercises.h` e `c64/exercises.h` sono generati e validati da
`tools/exercises2h.c` (FEN caricato nel motore vero, linea SAN riapplicata
mossa per mossa con `legal_moves()`, matto e numero di mosse controllati).

## Metodo di verifica

- **Mati in 1 e 2 (sezioni A e B)**: ricerca esaustiva con python-chess:
  esiste la chiave che da' matto in N *esattamente* (nessun matto piu'
  rapido dopo la chiave, ogni difesa perde in N-1).
- **Finali tecnici (sezioni C, D, E)**: Stockfish 19 (punteggio di matto
  forzato dal lato al tratto) con replay della principal variation che
  deve terminare in scacco matto (e, per la sezione E, contenere la
  promozione). Nessuna delle 10 posizioni di pedone e' patta: i mati
  forzati vanno da #10 (#43 e #50) a #17 (#46).
- Gli esercizi tecnici NON hanno una soluzione fissa nella UI (il difensore
  risponde in diversi modi): l'obiettivo e' la tecnica. I mati hanno la
  linea completa, mostrabile a schermo con `v`.

## Correzioni alle tabelle di partenza (verificate col motore)

- **#37 (sezione D)**: il re nero era in a7 nello schema, ma la donna in
  g1 dava scacco gia' alla posizione iniziale; il re nero e' in a8.
- **#41 e #49 (sezione E)**: con il re nero in e7/c7 (come nello schema)
  la posizione e' PATTA: il re bianco sta davanti al proprio pedone e non
  puo' prenderlo l'opposizione (verificato con Stockfish, punteggio 0.00).
  Il re nero e' stato arretrato in e8/c8; re bianco e pedone restano
  esattamente come nella tabella (matto forzato in 13).
- **Sezioni A e B**: le posizioni sono schemi costruiti e verificati con
  il motore (le raccolte originali in PDF non erano disponibili); le FEN
  sono qui sotto per poterle sostituire con altre equivalenti.


## Sezione A - Matto in una mossa (1-9)

Schemi classici di matto in 1: donna, torre, cavallo, alfiere, matto affogato. Verifica: ricerca esaustiva python-chess (matto in 1 esatto) + motore del progetto.

| N. | Nome | FEN | Obiettivo | Soluzione |
|---|---|---|---|---|
| 1 | MATTO DI DONNA | `k7/7Q/1K6/8/8/8/8/8 w - - 0 1` | MATTO IN 1 | Qh8# |
| 2 | MATTO DI TORRE | `6k1/5ppp/8/8/8/8/8/2R3K1 w - - 0 1` | MATTO IN 1 | Rc8# |
| 3 | MATTO DI CAVALLO | `7k/8/7K/4N3/8/8/8/6R1 w - - 0 1` | MATTO IN 1 | Nf7# |
| 4 | MATTO DI ALFIERE | `7k/7p/8/8/8/8/8/K1B3R1 w - - 0 1` | MATTO IN 1 | Bb2# |
| 5 | MATTO AFFOGATO | `6rk/6pp/8/6N1/8/8/8/K7 w - - 0 1` | MATTO IN 1 | Nf7# |
| 6 | DUE TORRI | `7k/R7/1R6/8/8/8/8/6K1 w - - 0 1` | MATTO IN 1 | Rb8# |
| 7 | TORRE E CAVALLO | `7k/R7/5N2/8/8/8/8/7K w - - 0 1` | MATTO IN 1 | Rh7# |
| 8 | DONNA IN CORDONE | `6k1/5ppp/8/8/8/8/8/K2Q4 w - - 0 1` | MATTO IN 1 | Qd8# |
| 9 | DONNA E CAVALLO | `5rk1/5ppp/8/6N1/8/8/8/K6Q w - - 0 1` | MATTO IN 1 | Qxh7# |

## Sezione B - Matto in due mosse (10-17)

Schemi di matto in 2: chiave che minaccia il matto e ogni difesa perde in una mossa. Verifica: ricerca esaustiva python-chess (matto in 2 esatto, nessun matto piu' rapido).

| N. | Nome | FEN | Obiettivo | Soluzione |
|---|---|---|---|---|
| 10 | SCALATA DI TORRI | `7k/8/8/8/8/8/R7/1R4K1 w - - 0 1` | MATTO IN 2 | Ra7 Kg8 Rb8# |
| 11 | SACCO DI DONNA | `1k6/p7/1B6/2P5/4Q3/8/8/R5K1 w - - 0 1` | MATTO IN 2 | Qe8+ Kb7 Rxa7# |
| 12 | SACCO DI TORRE | `r5k1/5ppp/8/8/8/8/1R6/1R4K1 w - - 0 1` | MATTO IN 2 | Rb8+ Rxb8 Rxb8# |
| 13 | BATTERIA Q+R | `r5k1/5ppp/8/8/8/8/1R6/1Q4K1 w - - 0 1` | MATTO IN 2 | Rb8+ Rxb8 Qxb8# |
| 14 | SCOPERTA DI ALFIERE | `1k6/p7/1B6/2P5/Q7/8/8/1R4K1 w - - 0 1` | MATTO IN 2 | Ba5+ Ka8 Qe8# |
| 15 | SACCO DI TORRE IN A7 | `1k6/p7/1B6/2P5/2Q5/8/8/R5K1 w - - 0 1` | MATTO IN 2 | Rxa7 Kc8 Qg8# |
| 16 | DUE TORRI AL CENTRO | `3k4/8/8/8/8/8/8/R5KR w - - 0 1` | MATTO IN 2 | Rh7 Kc8 Ra8# |
| 17 | DONNA E TORRE | `3k4/8/8/8/8/8/8/QR4K1 w - - 0 1` | MATTO IN 2 | Rb7 Kc8 Qa8# |

## Sezione C - Re e Torre contro Re (18-32)

Esercizi tecnici: confinare il re e dare matto con la scala di torre. Verifica: Stockfish 19, punteggio di matto forzato (profondita' 40) e replay del PV che termina in matto.

| N. | Nome | FEN | Obiettivo | Soluzione |
|---|---|---|---|---|
| 18 | RE E TORRE 18 | `7k/8/5K2/8/8/8/8/R7 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 19 | RE E TORRE 19 | `8/7k/8/5K2/8/8/1R6/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 20 | RE E TORRE 20 | `7k/8/4K3/8/R7/8/8/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 21 | RE E TORRE 21 | `k7/8/8/8/5K2/8/8/2R5 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #8) |
| 22 | RE E TORRE 22 | `8/k7/8/4K3/8/8/8/7R w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #7) |
| 23 | RE E TORRE 23 | `7k/8/2K5/8/8/8/8/R7 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #6) |
| 24 | RE E TORRE 24 | `k7/8/5K2/8/8/8/7R/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #9) |
| 25 | RE E TORRE 25 | `8/7k/8/4K3/8/8/8/1R6 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 26 | RE E TORRE 26 | `k7/8/8/2K5/8/8/8/7R w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 27 | RE E TORRE 27 | `7k/8/8/5K2/8/8/R7/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 28 | RE E TORRE 28 | `k7/8/3K4/8/8/8/8/6R1 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 29 | RE E TORRE 29 | `7k/8/8/4K3/8/8/1R6/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 30 | RE E TORRE 30 | `8/7k/8/5K2/8/R7/8/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 31 | RE E TORRE 31 | `k7/8/2K5/8/8/8/8/7R w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 32 | RE E TORRE 32 | `7k/8/4K3/8/8/8/8/R7 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |

## Sezione D - Re e Donna contro Re (33-40)

Esercizi tecnici: confinare il re con la donna (attenzione allo stallo!). Verifica: Stockfish 19, punteggio di matto forzato (profondita' 40) e replay del PV che termina in matto.

| N. | Nome | FEN | Obiettivo | Soluzione |
|---|---|---|---|---|
| 33 | RE E DONNA 33 | `7k/8/5K2/8/8/8/8/Q7 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 34 | RE E DONNA 34 | `8/7k/8/4K3/8/8/1Q6/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 35 | RE E DONNA 35 | `k7/8/2K5/8/8/8/8/7Q w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 36 | RE E DONNA 36 | `7k/8/8/5K2/8/Q7/8/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #2) |
| 37 | RE E DONNA 37 | `k7/8/3K4/8/8/8/8/6Q1 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 38 | RE E DONNA 38 | `7k/8/4K3/8/8/8/8/1Q6 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 39 | RE E DONNA 39 | `k7/8/8/2K5/8/8/7Q/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |
| 40 | RE E DONNA 40 | `8/7k/8/5K2/8/8/Q7/8 w - - 0 1` | MATTO TECNICO | tecnica (matto forzato #3) |

## Sezione E - Finali di pedone (41-50)

Esercizi tecnici: opposizione, case chiave e promozione forzata. Verifica: Stockfish 19, punteggio di matto forzato (profondita' 60) e replay del PV che contiene la promozione.

| N. | Nome | FEN | Obiettivo | Soluzione |
|---|---|---|---|---|
| 41 | PEDONE IN E4 | `4k3/8/8/4K3/4P3/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #13) |
| 42 | PEDONE IN E5 | `4k3/8/4K3/4P3/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #11) |
| 43 | PEDONE IN C5 | `2k5/8/2K5/2P5/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #10) |
| 44 | PEDONE IN F4 | `5k2/8/8/5K2/5P2/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #13) |
| 45 | PEDONE IN D5 | `3k4/8/3K4/3P4/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #11) |
| 46 | PEDONE IN E3 | `8/4k3/8/8/4K3/4P3/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #17) |
| 47 | PEDONE IN B5 | `1k6/8/1K6/1P6/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #14) |
| 48 | PEDONE IN G5 | `6k1/8/6K1/6P1/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #14) |
| 49 | PEDONE IN C4 | `2k5/8/8/2K5/2P5/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #13) |
| 50 | PEDONE IN F5 | `5k2/8/5K2/5P2/8/8/8/8 w - - 0 1` | PROMOZIONE | tecnica (matto forzato #10) |
