#!/usr/bin/env python3
"""Genera gli artefatti della cartuccia di boot 8K per esp32chess.

Input (già compilati da `make cart` in c64/):
  c64/chessui.prg    la UI cc65 (load address + payload)
  c64/cartstub.bin   immagine EEPROM 8K con lo stub loader ($8000-$9FFF)

Output:
  esp32/chessui_prg.h  payload + dst/entry come array PROGMEM per il firmware
                       ESP32 (modalita' loader, servita dallo stub al reset)
  c64/chessui.crt      immagine .crt per provare lo stub in VICE (senza
                       ESP32 arriva solo la schermata CARICAMENTO)

Uso della cartuccia reale: programmare c64/cartstub.bin su una EEPROM 8K
(27C64/28C64) montata sulla cartuccia con /GAME alto e /EXROM pilotato
dall'ESP32 (GPIO2: HIGH = EPROM mappata, LOW = rilasciata).
"""

import os
import struct

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRG = os.path.join(REPO, "c64", "chessui.prg")
STUB = os.path.join(REPO, "c64", "cartstub.bin")
HDR = os.path.join(REPO, "esp32", "chessui_prg.h")
CRT = os.path.join(REPO, "c64", "chessui.crt")

STUB_SIZE = 8192


def parse_entry(payload: bytes) -> int:
    """Estrae l'indirizzo del SYS dalla riga BASIC generata da cc65."""
    for i in range(0, 16):
        if payload[i] == 0x9E:                      # token SYS
            j = i + 1
            digits = ""
            while payload[j] != 0:
                digits += chr(payload[j])
                j += 1
            return int(digits)
    raise SystemExit("errore: token SYS non trovato nella riga BASIC")


def main() -> None:
    prg = open(PRG, "rb").read()
    stub = open(STUB, "rb").read()
    if len(stub) != STUB_SIZE:
        raise SystemExit(f"errore: cartstub.bin e' {len(stub)} byte, attesi {STUB_SIZE}")

    dst = prg[0] | (prg[1] << 8)
    payload = prg[2:]
    n = len(payload)
    entry = parse_entry(payload)

    if dst + n > 0xC000:
        raise SystemExit(f"errore: il payload finisce a ${dst + n:04X}, oltre $C000 (I/O)")
    if not (dst <= entry < dst + n):
        raise SystemExit(f"errore: entry ${entry:04X} fuori dal payload")

    hdr = f"""/* GENERATO da tools/make_cart.py da c64/chessui.prg: non modificare a mano.
 * Payload della UI per la modalita' loader (stub su EEPROM 8K a $8000). */
#ifndef CHESSUI_PRG_H
#define CHESSUI_PRG_H

#include <pgmspace.h>

#define CHESSUI_DST    0x{dst:04X}u
#define CHESSUI_ENTRY  0x{entry:04X}u
#define CHESSUI_N      {n}u

const uint8_t chessuiPrg[CHESSUI_N] PROGMEM = {{
"""
    for i in range(0, n, 16):
        row = ", ".join(f"0x{b:02X}" for b in payload[i:i + 16])
        hdr += f"  {row},\n"
    hdr += "};\n\n#endif /* CHESSUI_PRG_H */\n"
    with open(HDR, "w") as f:
        f.write(hdr)

    # Il formato .crt e' BIG-ENDIAN in tutti i campi numerici (verificato su
    # un .crt accettato da VICE: lunghezza header 00 00 00 40, versione 01 00,
    # lunghezza pacchetto CHIP 00 00 20 10, load address 80 00, size 20 00).
    crt_name = b"ESP32CHESS BOOT".ljust(32, b"\0")
    crt = bytearray()
    crt += b"C64 CARTRIDGE   "
    crt += struct.pack(">I", 0x40)                  # lunghezza header
    crt += struct.pack(">H", 0x0100)                # versione
    crt += struct.pack(">H", 0x0000)                # tipo: normal cartridge
    crt += bytes([0x00, 0x01])                      # /EXROM basso, /GAME alto
    crt += bytes(6)                                 # subtype + riservato (0x1A-0x1F)
    crt += crt_name
    crt += b"CHIP"
    crt += struct.pack(">I", 0x10 + STUB_SIZE)      # lunghezza pacchetto
    crt += struct.pack(">H", 0x0000)                # ROM
    crt += struct.pack(">H", 0x0000)                # bank
    crt += struct.pack(">H", 0x8000)                # load address
    crt += struct.pack(">H", STUB_SIZE)             # size
    crt += stub
    with open(CRT, "wb") as f:
        f.write(crt)

    print(f"chessui.prg : dst=${dst:04X} entry=${entry:04X} payload={n} byte")
    print(f"generati    : {os.path.relpath(HDR, REPO)}")
    print(f"              {os.path.relpath(CRT, REPO)} (test stub in VICE: x64sc -cartcrt chessui.crt)")


if __name__ == "__main__":
    main()
