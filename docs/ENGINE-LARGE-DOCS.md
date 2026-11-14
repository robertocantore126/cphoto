# Engine per documenti grandi — piano (branch `feat/engine-large-docs`)

**Obiettivo.** Aprire e modificare in modo interattivo PSB pesanti e documenti con centinaia di
livelli su questo PC (15,8 GB di RAM, scratch su `E:`). Documento di riferimento:
`Downloads\finallynewopera.psb` (2,5 GB, 479 livelli, 97 con effetti).

**Riferimento Photoshop** (misurato il 2026-10-07, memoria *photoshop-is-the-reference*): apre quel
PSB in 16–22 s, leggendolo una volta in sequenza a blocchi da 1 MB (300 MB/s); scrive circa 5 GB
nel suo file di scratch durante l'apertura (write-through); picco di 11,7 GB privati; per quel
documento compone sulla CPU.

**Fonte del codice:** PhotoCraft, `../photocraft/crates`: `raster/src/spill.rs`, `scratch_file.rs` e
`memory.rs` (scratch disk), `psd/src` (`lazy.rs`, `layer.rs`, `compression.rs`), `gpu/src`
(`compose.wgsl`, `paging.rs`). Si porta, non si inventa.

**Divisione con DeepSeek** (`docs/handoff/DEEPSEEK-NEXT-2026-11-14.md`): qui si toccano raster,
compose, doc, io (non il record delle regolazioni), plat, trace, bench; DeepSeek lavora su
regolazioni, Proprietà, filtri e UI nel checkout `cphoto`. Formato `.pcc`: DeepSeek userà la 05 per
i suoi parametri; i cambi di formato dell'engine partono dalla 06, applicata al merge.

---

## Baseline (misurata il 2026-11-14, `probes/probe_layers.c`)

Documento 4096×4096 RGB 8 bit, livelli riempiti con lo strumento Sfumatura con dither (contenuto
che cambia in ogni tile), fermata a 3 GB privati perché la RAM libera era di 4,7 GB.

| Misura | Valore | Cosa dice |
|---|---|---|
| Memoria per livello | 64 MB, lineare (2,9 GB di tile a 44 livelli) | tutto in RAM, nessuna compressione, nessun budget: il muro è a circa 150–200 livelli 4096² su questo PC |
| Ricomposizione completa | 56 ms a 1 livello, 781 ms a 40 livelli (~19 ms per livello) | ogni tile si ricompone da tutti i livelli: nessuna cache del "sotto", nessun salto dei livelli coperti da uno opaco |
| Aggiungere un livello + sfumatura | ~420 ms | la sfumatura in float su 16,7 MP; con la composizione, 0,9 s per azione |
| Undo di "aggiungi livello" | 819 ms = ricomposizione totale | `doc_diff` su un cambio di forma invalida l'unione di tutti i livelli |
| Salvataggio `.pcc` | 8,6 s per 2,8 GB (330 MB/s), file grezzo | nessuna compressione dei tile |
| Riapertura `.pcc` | 4,5 s, 3 GB privati | carica tutto in RAM |

Già noto: i comandi invalidano il rettangolo che contiene tutti i tile del livello, non i tile
stessi (`test_work_budget`: 48 tile ricomposti dove ne cambiano 11).

---

## Fasi

Ogni fase ha un controllo meccanico (`docs/LEZIONI.md`): un gate in `tests/`, e il bench a cricchetto
per i conteggi.

### E1 — Scratch disk e budget di memoria (porting di `raster/src/spill.rs`)
- Ogni tile tiene i suoi byte in una cella: residente, oppure su disco con la sua posizione nel file
  di scratch su `E:` (LZ4 + CRC).
- Chi legge "fissa" la cella, e un tile fissato non si sfratta.
- Evizione a orologio (seconda possibilità): un thread scende al 90% del budget, e chi lo supera
  del 25% aiuta.
- Un tile pulito (scritto una volta e mai cambiato) si scarta senza riscriverlo.
- Gli stati vecchi della cronologia sono i primi a uscire.
- I fallimenti di scrittura tengono il tile in RAM e mettono in pausa lo spill: mai un crash, mai un
  fallimento muto (RULES 5.1).
- Letture parallele con un pool di handle (memoria *windows-one-handle-serializes-reads*).
- Contatori: tile sfrattati, letti, scritti, byte, attese.
- Gate: un documento 3 volte più grande del budget si costruisce, si compone e fa undo senza
  superare il budget; il composito è identico, byte per byte, a quello dello stesso documento tutto
  in RAM.
- È la modifica più invasiva: oggi `surface_tile` restituisce un puntatore valido per sempre. Si
  passa a fissa/rilascia dentro `raster.c`, e chi è fuori legge e scrive per regioni, come già fa
  la maggior parte del codice.

### E2 — Tile compatti
- Un tile uniforme si salva come un solo pixel (le tinte unite e i livelli vuoti ai bordi).
- I tile freddi si comprimono in RAM prima di andare su disco.
- `.pcc` compresso (formato 06).
- Gate: conteggio dei tile uniformi su un documento costruito apposta, e round trip byte per byte.

### E3 — Compositore che scala con ciò che cambia
1. Invalidazione per insieme di tile, non per rettangolo che li contiene tutti.
2. Per ogni tile, salto dei livelli coperti da un livello opaco in modalità Normale al 100%.
3. Durante un gesto, cache del composito sotto il livello attivo (la lezione di `d4089768`).
4. Composizione al livello di mip della vista mentre si interagisce, a piena risoluzione dopo.
5. Undo di un cambio di forma: invalidare solo i livelli diversi, non tutti.
6. Gruppi con passthrough, che servono al PSB.
- Gate: `test_work_budget` esteso (tile composti per gesto) e differenziale contro la composizione
  completa da zero.

### E4 — Lettore PSD/PSB (porting di `crates/psd`, `lazy.rs` per primo)
- Struttura in memoria; i canali letti in streaming dal file, decodificati (RLE/ZIP) e scritti
  subito nei tile, che vanno in scratch come fa Photoshop.
- Mappatura su cphoto: livelli, maschere, modalità di fusione, opacità e riempimento, clipping,
  gruppi, e i livelli di regolazione che cphoto sa calcolare (`levl brit hue2 blnc expA vibA blwh
  post thrs`). Il resto (effetti, testo, oggetti avanzati) resta come dati grezzi da riscrivere al
  salvataggio, e si mostra con i pixel che il file già contiene.
- Gate: l'immagine composta salvata nel PSB fa da oracolo. Il composito di cphoto le si confronta
  sui documenti che usano solo funzioni supportate, con una tolleranza misurata.

### E5 — Compositore GPU (D3D11, porting di `crates/gpu/src/compose.wgsl` in HLSL)
- Solo per il percorso di visualizzazione. La CPU resta il riferimento.
- Il motore si sceglie per documento, come in Photoshop: si scende alla CPU per ciò che la GPU
  non sa fare.
- Gate: differenziale GPU contro CPU con tolleranza misurata sul rumore.

### E6 — Scrittore PSB/PSD, e `.pcc` 06 in streaming dallo scratch

**Ordine:** E1 → E3.1/E3.2 (economici, sbloccano subito i documenti con molti livelli) → E2 → E4 →
E3.3–6 → E5 → E6. Il PSB non si apre prima di E1: 479 livelli in RAM non ci stanno.
</content>
