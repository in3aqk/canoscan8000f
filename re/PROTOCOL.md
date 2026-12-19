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

## API pubblica della libreria (theShlbDispatchTable, verificata con scansioni reali il 2026-12-19)

Sequenza che produce una scansione (vedi `re/emu/run_scan.py`):

| # | Funzione | Note |
|---|---|---|
| init | inizializzazione CFM (0x1001b430) | una volta |
| 0 | apri driver | arg: percorso bundle (ignorato nell'emulatore) |
| 3 | `InitializeScanner` | registri, lampada piano, gamma, motore, controllo blocco carrello (~2,5 s) |
| 5 | `GetScannerAbilityEx(buf)` | "CANON" "IX-24035H" "Toshiba2400", 2400×4800 dpi, area 0x4fc0×0x6da0 |
| 7 | lampada/sorgente `(struct[13])` | byte3: 0 piano, 1 pellicola; byte5: LED IR; byte8: 4 colore. Ritorna 0 con errore 0xa4 finché scalda: richiamare (~40–80 s) |
| 9 | `SetParameter(SCANPARAMETER[0x24])` | u16 BE: xres, yres, x, y, w, h (1/2400"), ..., byte 0x10 modo (0 b/n, 2 grigi, 4 colore), byte 0x12 bit (1/8/16/24/48) |
| 20 | `SetAGData(struct[0x2c])` | 22 u16 BE, 0x1000 = ×1. Usata SOLO se SCANPARAMETER byte 0x20 = 1. idx 2 esposizione generale (≤0xffff), idx 18/19/20 esposizione R/G/B (≤0xee48). Da chiamare prima di 9 |
| 21 | `GetAGData(struct[0x2c])` | valori iniziali: `1000 ffff 1000 … 76db … ee48 1000 1000 1000 0000` |
| 11 | calibrazione shading `(sorgente)` | 1 pellicola, 0 piano; scrive `CNQ2403*.shd` nelle preferenze |
| 12 | avvio scansione | calibrazione, buffer, `start_scanning` |
| 13 | leggi dati `(0, buf, nbyte)` | RGB 8 bit interleaved |
| 14 | fine scansione | |
| 2 | chiudi | |

Codice errore corrente: `*(*(TOC-0x7f6c))`; errore interno `*(*(TOC-0x7f80))`.

### Esposizione per i negativi (misurata il 2026-12-19)

Con SCANPARAMETER byte 0x20 = 1 e `SetAGData` i canali G e B sono lineari con il valore
(G ≈ 3900 livelli per ×1 su una zona di negativo) e indipendenti tra loro. Il rosso invece
cambia da una sessione all'altra a parità di valori (×5: 47k, 12k, 16k), probabilmente per il
guadagno analogico scelto durante la calibrazione: l'app misura a ×1, poi verifica l'esposizione
scelta (`app/main.py`, `_negative_exposure`) e mira al 60% del fondo scala.
Il byte 8 della struttura della lampada (tipo pellicola) non cambia l'esposizione.
