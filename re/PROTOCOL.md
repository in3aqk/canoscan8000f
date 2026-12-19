# CanoScan 8000F: protocollo USB (ricavato dal driver Canon Mac OS X 8.1.2)

Fonte: `CanoScan_8000F.sit` (macintoshrepository.org, SHA1 4faafd9f…c672), cartella `MacOS X/ScanGear CS/English`.

- `CNQL2403_Driver.bundle`: Mach-O PPC, solo trasporto IOKit (`SendCommand` = DeviceRequest, `SendRead`/`SendWrite` = ReadPipe/WritePipe).
- `CNQL2403_Library.shlb`: PEF PPC con **nomi C++ intatti**, tutta la logica (registri, motore, lampada, calibrazione, gamma, shading).
- Decompilati in `re/out/` con `re/ghidra_scripts/DecompileAll.java` (Ghidra 12.2, JAVA_HOME = openjdk@25).

## Trasporto: ponte GL640

Vendor request, `bRequest=0`, `wValue`=codice, `wIndex=0` (vedi `src/gl640.h`).

| Codice | Dir | Uso |
|---|---|---|
| 0x82 | OUT 8 B | bulk setup `[dir,0,0x82,0,len_lo,len_hi,0,0]`, poi bulk IN 0x81 / OUT 0x02, blocchi ≤ 0xff00 |
| 0x83 | OUT 1 B | seleziona registro |
| 0x84 | IN 1 B | legge registro selezionato |
| 0x85 | OUT 1 B | scrive registro selezionato |
| 0x8a | IN 1 B | GPIO |
| 0x8e | IN 1 B | tipo connessione (bit3) |

Il driver tiene una copia shadow dei registri; `set_flag`/`set_value` modificano bit nella copia e riscrivono il byte intero.

## Registri di stato (sola lettura, verificati sul dispositivo il 2026-12-19)

| Reg | Bit | Significato | Letto |
|---|---|---|---|
| 0x02 | 1 | scansione in corso | 0x8c |
| 0x03 | 3 | carrello a casa | 0x9c |
| 0x04 | – | watchdog timer | 0x86 |
| 0x29 | 4 | lampada piano accesa | 0x03 |
| 0x2a | 4 | lampada pellicole (XPA) accesa | 0x03 |
| 0x2e | 1 | 0 = adattatore pellicole presente; valore intero = pulsanti | 0x05 |
| 0x64 | 6 | 0 = carrello bloccato (ALOCK) | 0x00 |

Elenco completo dei setter `set_*_pXX` (il suffisso è il numero di registro): vedi `re/out/CNQL2403_Library.shlb.c`.

## Sequenza di InitializeScanner (da decodificare in dettaglio)

1. `set_MTST_p02(0)`, attesa 100 ms
2. `WaitCarriageAtHome`
3. polling `ALOCK` (reg 0x64 bit 6) fino a 1000 × 30 ms: se il carrello è bloccato, errore 0xb0
4. `si_InitializeAllRegister`, `si_check_afterPowerOn`, `detect_carriage_unlock`
