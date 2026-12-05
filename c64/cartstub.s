; ============================================================================
; cartstub.s - ESP32CHESS: stub di boot per EEPROM 8K su /ROML ($8000-$9FFF)
;
; Configurazione hardware: /GAME alto (mai ponticellato), /EXROM controllato
; dall'ESP32 (GPIO2 "CLED": HIGH = /EXROM basso = EPROM mappata a $8000).
;
; Al reset il KERNAL trova la firma "CBM80" a $8004 e salta al vettore cold
; start a $8000 SENZA passare da $FCE2->RAMTAS/IOINIT/CINT: lo stub deve
; rifare l'init del KERNAL (IOINIT/RAMTAS/RESTOR/CINT) prima di tutto.
; Lo stub fa scaricare chessui.prg dall'ESP32:
;
;   1. scrive LOADER_REQ su $DE00 (con retry finche' l'ESP32 non risponde);
;   2. riceve su $DF00 header (dst, entry, n) + payload: ogni byte viaggia
;      come due nibble, ciascuno con bit 7 = 1 che fa anche da flag
;      "pronto" per il polling D7 (il bit 7 non puo' portare dati: il
;      canale C64->ESP32 lo usa come flow control), e ogni nibble viene
;      ackato con una scrittura su $DE00; lockstep, nessuna perdita possibile;
;   3. copia la coda (DONE, attesa GO, ack, jump) in RAM a $C000 e manda
;      LOADER_DONE: l'ESP32 rilascia /EXROM (EPROM fuori mappa, la RAM a
;      $8000-$9FFF torna visibile) e manda LOADER_GO. La coda DEVE girare in
;      RAM: dall'ESPROM esce dalla mappa nessun byte di codice può più
;      essere letto da $8000-$9FFF (stesso motivo per cui il bootstrap di
;      riferimento copia il loader a $C000 prima del comando 112);
;   4. salta all'entry point del gioco (cc65) in RAM.
;
; Durante la fase stub: $01 = $37 (LORAM=HIRAM=1: cart ROM a $8000, KERNAL
; a $E000, BASIC a $A000: la fase stub non tocca $A000-$BFFF, non serve
; RAM lì). Al via il crt0 di chessui ricomputa $01 = ($37 & $F8) | $06 = $36
; da solo, mettendo fuori BASIC e riportando la RAM a $A000-$BFFF.
;
; Niente checksum: il canale e' lockstep (un ack per byte), come il resto
; del protocollo.
; ============================================================================

        .setcpu "6502"

LOADER_REQ   = $AA             ; C64 -> ESP32: "mandami la UI"
LOADER_ACK   = $A5             ; ESP32 -> C64: risposta alla richiesta
LOADER_DONE  = $AB             ; C64 -> ESP32: payload ricevuto
LOADER_GOACK = $AC             ; C64 -> ESP32: GO ricevuto, salto
LOADER_GO    = $DA             ; ESP32 -> C64: /EXROM rilasciato, salta

        .segment "CART"

        .word   ColdStart               ; $8000: vettore cold start
        .word   ColdStart               ; $8002: vettore warm start
        .byte   $C3,$C2,$CD,$38,$30     ; $8004: firma "CBM80": "8"=$38 e
                                        ; "0"=$30 SENZA bit 7, identici alla
                                        ; tabella che il KERNAL confronta a $FD10

ColdStart:
        cld
        sei
        ldx     #$FF
        txs
        jsr     $fda3           ; IOINIT: CIA, IRQ, pagina $01 di default
        jsr     $fd50           ; RAMTAS: test RAM, schermo a $0400
        jsr     $fd15           ; RESTOR: vettori IRQ/NMI/BRK di default
        jsr     $ff5b           ; CINT: editor, schermo pulito e VIC gia'
                                ; init (tabella $ECB9 copiata su $D000-$D02E:
                                ; $D016=$08, $D018=$14, bordo/sfondo $0E/$06,
                                ; IOINIT ha gia' messo $DD00=$07 = banca 0):
                                ; nessun registro VIC da sistemare a mano
        lda     #$37            ; cart a $8000 visibile + KERNAL: come la
        sta     $01             ; config del bootstrap di riferimento; il
                                ; crt0 di chessui passa poi a $36 da solo
        lda     #<NmiRti        ; NMI utente = RTI: il download non deve
        sta     $0318           ; essere disturbato (nemmeno da RESTORE)
        lda     #>NmiRti
        sta     $0319

        ldx     #0              ; avviso: scritto DIRETTAMENTE in screen RAM
PrintMsg:                       ; (riga 1). Non via CHROUT: il rendering non
        lda     Msg,x           ; deve dipendere dai vettori KERNAL ne' dal
        beq     ReqStart        ; flag di maiuscole/minuscole $0291 (il ramo
        and     #$3F            ; "shifted" di CHROUT scrive $41-$5A se $0291
        sta     $0428,x         ; e' a 1, che col charset maiuscolo sono glifi
        inx                     ; grafici). and #$3F converte in screen code
        bne     PrintMsg        ; sia ASCII ($41-$5A) che PETSCII ($C1-$DA):
                                ; A-Z -> $01-$1A, cifre e spazio invariati

ReqStart:
        lda     #LOADER_REQ
        sta     $DE00           ; l'ISR ESP32 abbassa D7 (non pronto)
        ldy     #4              ; ~4 passate da ~1 s prima di ritentare
        ldx     #0
        stx     $FD
        stx     $FE
PollReq:
        lda     $DF00
        bmi     GotAck          ; bit 7 alto = byte di risposta (bmi, non bpl:
                                ; bpl saltava sul byte "non pronto")
        inc     $FD
        bne     PollReq
        inc     $FE
        bne     PollReq
        dey
        bne     PollReq
        jmp     ReqStart        ; l'ESP32 non era pronto: ritenta
GotAck:
        cmp     #LOADER_ACK
        bne     ReqStart        ; byte inatteso: ritenta
        lda     #0
        sta     $DE00           ; ack della risposta

        ; ---- header: dst lo, dst hi, entry lo, entry hi, n lo, n hi ----
        jsr     RxByte
        sta     $FB
        jsr     RxByte
        sta     $FC
        jsr     RxByte
        pha                     ; entry lo in cima... entry hi sopra
        jsr     RxByte
        pha
        jsr     RxByte
        sta     $FD             ; n lo
        jsr     RxByte
        sta     $FE             ; n hi

        ldy     #0              ; y fisso a 0 per (zp),y
CopyLoop:
        jsr     RxByte
        sta     ($FB),y
        inc     $FB
        bne     NoInc
        inc     $FC
NoInc:
        lda     $FD
        bne     DecHi
        dec     $FE
DecHi:
        dec     $FD
        lda     $FD
        ora     $FE
        bne     CopyLoop

        pla                     ; entry hi (pushato per ultimo)
        sta     $FC
        pla                     ; entry lo
        sta     $FB

        ; ---- La coda (DONE, attesa GO, ack, jump) gira in RAM a $C000:
        ; dopo LOADER_DONE l'ESP32 toglie l'EPROM dalla mappa e $8000-$9FFF
        ; torna RAM, quindi da lì in poi non si può più eseguire da EPROM
        ; (il bootstrap di riferimento copia il loader a $C000 prima del
        ; comando 112 per lo stesso motivo). $C000-$CFFF è sempre RAM,
        ; con qualunque $01 ----
        ; X contatore e NON bne sul dato: sta non tocca i flag, un bne
        ; uscirebbe al primo byte $00 della coda (il $00 di jmp ($FB))
        ldx     #TailEnd-TailCode-1
CopyTail:
        lda     TailCode,x
        sta     $C000,x
        dex
        bpl     CopyTail        ; ok, la coda è < 128 byte
        jmp     $C000           ; ultimi fetch da EPROM: il DONE non è
                                ; ancora stato mandato, EXROM è ancora basso

TailCode:                       ; eseguito da $C000 (RAM)
        lda     #<TailNmiRam    ; NMI -> RTI in RAM: col DONE l'EPROM esce
        sta     $0318           ; dalla mappa e il vecchio NmiRti sparirebbe
        lda     #>TailNmiRam
        sta     $0319
        lda     #LOADER_DONE
        sta     $DE00           ; l'ESP32 rilascia /EXROM e manda LOADER_GO
WaitGo:
        lda     $DF00
        bpl     WaitGo
        cmp     #LOADER_GO
        bne     WaitGo
        lda     #LOADER_GOACK
        sta     $DE00
        cli                     ; il crt0 cc65 non fa cli: senza IRQ muoiono
        jmp     ($FB)           ; il timer (clock()) e la tastiera (cgetc)
TailNmi:
        rti
TailEnd:

; Indirizzo di TailNmi una volta copiato a $C000: le etichette dentro la
; coda assemblano agli indirizzi EPROM, qui servono rilocati in RAM.
TailNmiRam = $C000 + TailNmi - TailCode

; Il byte viaggia come DUE nibble, ciascuno con bit 7 = 1 (il bit 7 e'
; solo il flag "pronto" del polling D7: non puo' anche portare dati,
; verrebbe perso con l'and #$0F). Ogni nibble viene ackato su $DE00.
RxNib:
        lda     $DF00
        bpl     RxNib
        sta     $DE00           ; ack: l'ESP32 puo' preparare il prossimo nibble
        and     #$0F
        rts

RxByte:
        jsr     RxNib
        asl
        asl
        asl
        asl
        sta     $FA             ; nibble alto
        jsr     RxNib
        ora     $FA             ; + nibble basso
        rts

NmiRti:
        rti

Msg:    .byte   "CARICAMENTO DA ESP32", 0
