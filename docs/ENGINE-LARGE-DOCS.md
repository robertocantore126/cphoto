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

**Dopo E1 + E3.1/E3.2** (2026-11-14, stesso probe, `probe_layers 4096 4096 120 6000 … 2048`: budget
tile 2 GB, scratch su `E:`):

| Misura | Valore |
|---|---|
| Livelli | 120 (7,7 GB di pixel), nessun limite raggiunto |
| Memoria privata | 2,0–2,3 GB per tutta la corsa; scratch 2,4 GB (LZ4 ~2,4:1 su sfumature con dither) |
| Ricomposizione per livello aggiunto | 43 ms in media, piatta da 1 a 120 livelli (ogni livello è opaco: si compone solo quello in cima) |
| Undo + composito | 51 ms (era 819 ms) |
| Ricomposizione completa | 44 ms a 120 livelli (era 781 ms a 40) |
| Salvataggio `.pcc` grezzo | 67 s per 8,05 GB (120 MB/s: un tile alla volta, riletto dallo scratch) |
| Riapertura + composito | 31 s, 2,3 GB privati |

Il caso è favorevole al salto dei livelli coperti; un PSB reale ne beneficia meno.

Con il `.pcc` 06 (E2), stesso probe: salvataggio 30 s (era 67), file 3,27 GB (era 8,05),
riapertura 32 s.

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

**Stato (2026-11-14): fatto.** `src/spill.c` (celle, registro, orologio, thread `spill`, allocatore
di estensioni), `src/lz4.c` (blocco LZ4 + CRC-32), `src/plat_file_win32.c` (file delete-on-close,
pool di 16 handle `ReOpenFile` per le letture, lock SRW, thread). `Tile` non ha più `data[]` in
coda: `surface_tile_get` / `surface_tile_mut` restituiscono il `Tile`, e i byte si usano tra
`tile_pin` e `tile_unpin` (o `tile_pin_mut` / `tile_unpin_mut`). Gli header dei tile vengono da
slab, così un tile resta una sola allocazione (il bench a cricchetto lo controlla).
- Differenze dal Rust: niente coalescenza delle estensioni libere (una lista per dimensione in
  unità da 4 KB; tutto si azzera quando il file si svuota); niente thread di interrogazione della
  cartella (lo spazio libero si chiede in linea ogni 64 MB scritti). Un tile illeggibile fissa un
  segnaposto di zeri e blocca il salvataggio `.pcc` (`spill_stats.failed`).
- Avvio dell'app: `E:\cphoto-scratch` se `E:` esiste, altrimenti `%TEMP%`; budget = metà della RAM
  fisica. `--scratch <dir>` e `--tile-budget-mb <n>` (0 = spento). HUD (F12): residenti, budget,
  picco, scratch, evizioni, riletture, attese, e la pausa o l'errore in rosso.
- Gate `tests/test_spill.c` (2,4 s): 2048², 9 livelli, budget 48 MB (il documento ne usa 3×).
  Composito dopo la costruzione, dopo un tratto su un livello già sfrattato e dopo undo identico
  byte per byte a quello in RAM; picco residente 61 MB contro il tetto di 60 MB + i tile fissati
  dai worker; cartella impossibile rifiutata con il motivo. Autocontrollo: il controllo del budget
  fallisce sulla corsa in RAM, il confronto su un byte cambiato.
- Il tetto è il budget + 25%, non il budget: il thread di sfondo scende al 90% quando il budget è
  superato, e chi alloca aiuta solo oltre il 125% (come PhotoCraft).

### E2 — Tile compatti
- Un tile uniforme si salva come un solo pixel (le tinte unite e i livelli vuoti ai bordi).
- I tile freddi si comprimono in RAM prima di andare su disco.
- `.pcc` compresso (formato 06).
- Gate: conteggio dei tile uniformi su un documento costruito apposta, e round trip byte per byte.

**Stato (2026-11-14): fatto.**
- Tile uniformi come in PhotoCraft: non un tile da un pixel (ogni lettore vorrebbe di nuovo i byte
  pieni), ma un tile solo condiviso da tutte le posizioni con quel valore. `surface_fill_rect`
  condivide i tile coperti per intero; `TileInterner` + `surface_share_uniform(_in)` li accorpa
  dopo un riempimento con selezione (`op_fill`), all'apertura di un'immagine piatta e di un `.pcc`
  vecchio. Copy-on-write separa un tile quando lo si modifica. Su disco, nel `.pcc` 06, un tile
  uniforme è un pixel.
- Livello in RAM in `spill.c`: un tile freddo si comprime prima in memoria (LZ4, tenuto solo se
  scende a 3/4 o meno); se al giro successivo è ancora freddo va su disco così com'è, senza
  ricomprimerlo; fissarlo lo decomprime senza I/O. Il budget conta i byte compressi. HUD e
  `SpillStats` (`packed_bytes`, `packs`, `unpacks`).
- `.pcc` 06 (`src/io_tiles.c`): ogni tile è `x, y, tipo, n, crc, n byte`, tipo grezzo, uniforme o
  LZ4; codifica e decodifica a lotti di 64 tile sul pool di worker, file letto e scritto in ordine.
  Il CRC per record fa rifiutare un file danneggiato invece di aprirlo con pixel sbagliati. Si
  leggono ancora 01–04. La 05 resta di DeepSeek: al merge i suoi parametri entrano nella 06.
- Gate `tests/test_compact.c`: sfondo bianco 2000×1300 = 13 tile parziali + 1 condiviso,
  riempimento allineato = 1 tile; round trip 06 identico per pixel, maschere e composito; file a
  4,7 MB contro 32 MB grezzi; un byte invertito fa rifiutare il file. `test_spill` controlla anche
  che dei tile siano stati compressi in RAM e decompressi.

### E3 — Compositore che scala con ciò che cambia
1. Invalidazione per insieme di tile, non per rettangolo che li contiene tutti.
2. Per ogni tile, salto dei livelli coperti da un livello opaco in modalità Normale al 100%.
3. Durante un gesto, cache del composito sotto il livello attivo (la lezione di `d4089768`).
4. Composizione al livello di mip della vista mentre si interagisce, a piena risoluzione dopo.
5. Undo di un cambio di forma: invalidare solo i livelli diversi, non tutti.
6. Gruppi con passthrough, che servono al PSB.
- Gate: `test_work_budget` esteso (tile composti per gesto) e differenziale contro la composizione
  completa da zero.

**Stato (2026-11-14): 1, 2 e 5 fatti.**
- E3.1/E3.5 in `src/engine_inval.c`: `session_invalidate_layer` marca i tile del livello (tutto il
  documento solo per le regolazioni e i livelli con pixel di default non trasparente);
  `session_invalidate_diff` sostituisce `doc_diff` per undo, redo e salti nella cronologia: i
  livelli si accoppiano per id, quindi aggiungere, cancellare o spostare un livello marca solo i
  suoi tile e quelli dei livelli con cui ha scambiato posto. Visibilità, opacità, riempimento,
  fusione e ordine passano da qui. Gli altri comandi invalidano ancora per rettangolo (prossimo
  passo: `layer_extent` è sparito, ma `mask_invalidate` e i comandi di `ops` no).
  Corretto di passaggio: mostrare o nascondere un livello di regolazione non invalidava nulla (i
  suoi `pixels` sono vuoti).
- E3.2 in `compose.c` (`first_layer`): per ogni tile si parte dal livello più alto pixel, visibile,
  non agganciato, senza maschera attiva, Normale (o passthrough) con opacità × riempimento = 1 e
  alfa 1 su tutto il tile. Il compositore copia già quei pixel così come sono, quindi i byte non
  cambiano. Contatore `C_LAYERS_COVERED`.
- Gate `tests/test_compose_diff.c`: 98 passi (comandi, pannello livelli, undo/redo di ognuno, le
  condizioni del salto cambiate sul livello coprente) confrontati byte per byte con un composito
  ricostruito da zero senza salto; l'undo di un tocco nell'angolo ricompone 2 tile, non 48.
  Verificato che fallisce con ciascuno di 7 bug iniettati (livello cancellato non marcato, ordine
  ignorato, regolazioni limitate ai loro tile, e ogni condizione del salto tolta).

### E4 — Lettore PSD/PSB (porting di `crates/psd`, `lazy.rs` per primo)
- Struttura in memoria; i canali letti in streaming dal file, decodificati (RLE/ZIP) e scritti
  subito nei tile, che vanno in scratch come fa Photoshop.
- Mappatura su cphoto: livelli, maschere, modalità di fusione, opacità e riempimento, clipping,
  gruppi, e i livelli di regolazione che cphoto sa calcolare (`levl brit hue2 blnc expA vibA blwh
  post thrs`). Il resto (effetti, testo, oggetti avanzati) resta come dati grezzi da riscrivere al
  salvataggio, e si mostra con i pixel che il file già contiene.
- Gate: l'immagine composta salvata nel PSB fa da oracolo. Il composito di cphoto le si confronta
  sui documenti che usano solo funzioni supportate, con una tolleranza misurata.

**Stato (2026-11-14): prima parte fatta.** `src/psd.c` legge la struttura (header, record,
maschere, blocchi `luni lsct iOpa lyid`, chiavi di regolazione, effetti, oggetti avanzati, testo,
offset di ogni canale) senza toccare i pixel; `src/psd_load.c` legge i canali di ogni livello una
volta, in ordine di file, e decodifica bande di 256 righe (RLE o grezze) direttamente nei tile sui
worker. Tile di un solo valore condivisi (E2), quelli trasparenti scartati. Si apre da File > Apri
e dalla riga di comando.
- Supportato: 8 bit RGB, RLE e grezzo, maschere di livello, modalità di fusione, opacità e
  riempimento, clipping, visibilità, gruppi passthrough (appiattiti: esatti al 100%), regolazioni
  Inverti, Soglia, Posterizza, Livelli dal record binario. Tutto il resto finisce nel
  `PsdReport` (gruppi approssimati, regolazioni tolte, livelli con effetti, oggetti avanzati e
  testo mostrati con i pixel salvati). ZIP, 16/32 bit e modi diversi da RGB si rifiutano con il
  motivo.
- Misure (`probes/probe_psd.c`, budget tile 4 GB): `finallynewopera.psb` (534 record, 2,7 GB di
  canali) si apre in 8,6 s, struttura 9 ms, 5,2 GB privati (Photoshop: 16–22 s, picco 11,7 GB).
  Composito da 638 ms. Ma il composito è lontano da quello di Photoshop: 51 regolazioni non
  calcolate (`curv hue2 grdm blnc expA vibA selc mixr brit`), 98 livelli con effetti.
- Gate `tests/test_psd.c`: `python.psd` e `Untitled-122.psd` (in `Downloads`, o in
  `%CPHOTO_PSD_FIXTURES%`; se mancano il gate fallisce) aperti dalla porta vera danno il composito
  di Photoshop con scarto massimo 1 livello (misurato: 0 e 1) e ≥ 99,9% di campioni esatti; un file
  troncato si rifiuta; PackBits malformato si rifiuta; nascondere un livello fa fallire il
  confronto.
**Regolazioni (2026-11-14, dopo il merge di `feat/adjustments-next`).** `src/psd_adjust.c` (porting
di `crates/io/src/adjust_map.rs`) mappa Livelli, Curve, Tonalità/Saturazione (con Colora e i sei
intervalli, estensione di default), Bilanciamento colore, Luminosità/contrasto moderno (dal `CgEd`),
Esposizione, Vividezza, Bianco e nero, Filtro fotografico (RGB, Lab, grigio, XYZ v3), Miscelatore
canali, Colore selettivo, Inverti, Posterizza, Soglia, e la Mappa sfumatura quando ha due stop RGB
agli estremi, Classica, Smoothness 0. `src/psd_desc.c` legge i descrittori di Photoshop quanto
basta (numeri, booleani, oggetti per chiave). Ciò che cphoto non sa riprodurre si toglie con il
motivo nel report.
- Oracolo per regolazione: `tools/ps-adjust/make.ps1` + `adj.jsx` fanno creare a Photoshop (COM)
  un PSD per tipo, una foto più una regolazione non di default, in `E:\ps-adjust\out`. Scarti
  misurati e fissati come cricchetto in `test_psd`: 0 livelli per Inverti, Posterizza, Soglia,
  Miscelatore; 1 per Esposizione, Mappa sfumatura, Curve, Bianco e nero, Luminosità/contrasto,
  Bilanciamento; 3 per Livelli e Tonalità/saturazione; 4 Colora; 5 Selettivo, Vividezza, Filtro
  fotografico.
- PSB di riferimento: 73 regolazioni, 57 calcolate; restano fuori 14 Mappe sfumatura non
  Classiche (Percettiva/Smooth) e 2 con più di due stop.
- Composito di `finallynewopera.psb` (3992×4990, `probes/probe_psd.c`), misurato il 2026-11-14:
  98 livelli portano un blocco di effetti; 89 effetti (su 77 di quei livelli) si disegnano come 119
  livelli, nessuno resta fuori con un motivo, e i 21 livelli che restano hanno tutti gli effetti
  spenti nel file (Photoshop non ne disegna nessuno). Scarto medio 54,9, massimo 255, esatti
  4,49%, 78,0% oltre 15 livelli; senza import degli effetti (misurato con l'import spento) medio
  57,8, esatti 4,22%, 78,8% oltre 15. Gli effetti avvicinano di 2,9 livelli di media, poco perché
  il composito è dominato da ciò che ancora manca: 16 regolazioni tolte, 1 gruppo appiattito, 16
  mappe sfumatura, 37 livelli con oggetti avanzati/testo. Composito: 1,5 s (1,2 s senza effetti);
  apertura 21,5 s e 5,0 GB privati.
**Effetti di livello (2026-11-14, branch `feat/psd-layer-effects`).** Il blocco `lfx2`/`lmfx` di
ogni livello (max 1 MiB) si legge con `src/psd_desc.c` (`psd_fx_parse.c` lo mappa sugli effetti:
ombre, ombre interne, bagliori esterni/interni, satinazione, sovrapposizione colore e sfumatura,
contorno, smusso/rilievo). Gli effetti non restano un campo del documento: all'import ognuno
diventa un livello pixel a sé, sotto o sopra il livello, con la fusione e l'opacità dell'effetto,
composto dall'ordine di Photoshop (ombre, bagliori esterni, contorno, smusso esterno, livello,
sovrapposizioni, satinazione, bagliore interno, ombra interna, contorno interno, smusso interno).
Le mappe (`src/psd_fx_map.c`: EDT esatta di Felzenszwalb, due passate box per la sfumatura,
contorni lineari a tratti, campionamento della sfumatura) e i colori (`src/psd_fx_paint.c`) sono il
porting di `crates/compose/src/effects/{paint,bevel,blur,distance}.rs`.
- Ciò che il file dichiara ma non si può disegnare (motivo nel `PsdReport`): pattern di
  sovrapposizione/smusso, effetti con disturbo, smusso Chisel, fusione Dissolvi, contorno
  sfumato.
- Il blocco `lrFX` (i sei effetti di Photoshop 5, formato binario fisso) si legge con
  `psd_fx_parse_legacy`: ombre, bagliori esterni/interni e riempimento colore; lo smusso legacy
  resta segnalato. Si usa solo per i livelli che non hanno `lfx2` (Photoshop scrive entrambi), e
  nel PSB di riferimento nessun livello ne ha bisogno: i 98 che portano effetti hanno tutti il
  descrittore moderno.
- Il cammino del descrittore (`src/psd_desc.c`) ora salta anche i riferimenti `obj ` (prima si
  fermava lí e perdeva le chiavi successive), che gli stili portano per texture e pattern.
- Gate `tests/test_psd_fx.c`: undici fixture fatte da Photoshop (`tools/ps-adjust/make-fx.ps1` +
  `fx.jsx`, in `E:\ps-fx\out` o `%CPHOTO_FX_FIXTURES%`), una foto più un rettangolo con un solo
  stile; l'oracolo è la copia appiattita `<nome>-flat.psd` (l'immagine composta dentro il PSD a
  livelli non sempre si ricompone dopo `setd`). Oltre ai nove stili di base ci sono le varianti
  ruotate di 20 gradi (`-rot`) e gli smussi cesellati (`bvlT` `PrBL` e `Slmt`), che sono quelli che
  leggono la distanza dal bordo. Scarti misurati, fissati come cricchetto: 0 per Sovrapposizione
  colore; 1 Ombra (99,0% esatti), Satina (99,1%) e Contorno (99,8%, **era 42**: l'angolo dello
  stroke prima seguiva la distanza euclidea); 3 Ombra interna (97,9%); 8 Bagliore esterno (96,1%);
  7 Bagliore interno (95,4%); 10 Smusso (96,8%) e 19 Rilievo (94,9%); 34 / 28 / 38 per gli smussi
  cesellati (98,4% duro, 97,3% morbido, 95,6% ruotato).
- `src/psd_fx_dist.c` è il porting di `effects/distance.rs`: la distanza chamfer 5x5 (i suoi insiemi
  di livello sono ottagoni come quelli di Photoshop: l'angolo di uno stroke misura 3,236 = √5 + 1,
  non 3,162), il coverage locale, i pixel di bordo netti — con l'edge messo dal loro coverage e la
  normale raddrizzata dalla retta dei punti di bordo vicini — e i campi dello smusso cesellato
  misurati su quell'edge. Con il chamfer l'angolo dello stroke passa da 42 a 1 livello e l'ombra da
  2 a 1; lo spread di ombre e bagliori usa lo stesso metro (`dilate`). Anche la distanza esatta ora
  parte dal coverage del pixel di bordo più vicino (`fxmap_dist_exact`), come `dist_outside`: sui
  bordi binari delle fixture non cambia nulla, su un bordo sfumato sposta il campo di quel che dice
  l'alpha. Che lo faccia è verificato in `tests/test_psd_fx.c` (`distance_seed`), perché le fixture
  non possono dimostrarlo: bordo pieno 7,5, bordo coperto a metà 8,0 alla stessa distanza.
- Nello smusso mancava la **Contour** sull'altezza (era letta solo come gloss per l'illuminazione):
  ora il profilo passa nella sua LUT prima della sfocatura di `soften`, come `bevel.rs`, e gli
  stili Emboss e i cesellati esterni ombreggiano anche il pixel oltre la portata della sfocatura
  che Photoshop continua a inclinare.
- Risolto: la banda a ombra piena sulle ruotate era la mappa dell'effetto **tagliata su
  `doc_bounds`**. Il rettangolo ruotato esce dalla tela (y fino a 378 su 360) e il taglio metteva un
  bordo di forma finto dove finisce la tela, che lo smusso leggeva come quello vero: la sua banda
  cadeva `size` px *dentro* la tela invece che fuori. Senza taglio (`psd_fx_build`) le tre ruotate
  passano da 160 livelli a 10 (bevel), 22 (emboss), 38 (chisel), in linea con le loro gemelle dritte.
  La mappa può ora uscire dalla tela: sono i livelli d'effetto a portare pixel fuori, e a tagliare è
  il composito. Aperto: nessuna fixture esercita il raffinamento dei bordi netti, perché il
  riempimento di una selezione in Photoshop scrive un alpha binario (0 o 255) anche con
  l'antialiasing chiesto: per provarlo serve una forma con bordi sfumati (testo o forma vettoriale).
- Smusso cesellato, il `soften` (Sftn): deve passare sul **campo di distanza con segno**, che
  continua oltre il bordo della forma, non sull'altezza — che fuori dalla forma è 0, e sfocarla
  taglia la pendenza proprio sull'ultimo pixel: alla curva d'angolo l'ombra scendeva a 0,55 dove
  Photoshop tiene 0,66 (`probes/probe_fx_params.c`, che rifà il conto sull'angolo di un rettangolo
  uguale a quello della fixture). 55 → 34 livelli. Chisel Soft tiene la sfocatura sull'altezza
  (sul campo con segno peggiora a 78) e resta a 28: la sua formula parte un pixel più fuori.
- Bagliore esterno, cosa resta dei suoi 8 livelli (sono quattro pixel d'angolo): il percorso è
  identico a `paint.rs` — `spread_split` (dilata `round(size × spread)`, poi `tent(size × (1 −
  spread))`), LUT `min(v / range, 1)`, chamfer 5x5 con gli stessi pesi — e il `tent` conserva le
  costanti (verificato). Misurata la copertura implicita (`probe_fx_win --cov`, che spegne i livelli
  d'effetto per leggere il fondo sotto il bagliore) la nostra è sotto dell'1–6% lungo la discesa,
  come un profilo spostato di ~0,4 px; il choke frazionario (2,7 invece di 3) peggiora (8 → 13),
  quindi non è quello. Aperto.
- GUI: gli effetti restano livelli propri (`<livello> <effetto>`), quindi si vedono, si spengono e si
  riordinano dal pannello Livelli come qualunque livello; quello che l'import non ha disegnato lo
  dice la barra di stato (`io_last_import_notes()`: «Opened x.psb: 1 adjustment layer(s) not
  computed, 2 group(s) approximated»). Non c'è un pannello stili, e non è una svista: cphoto non ha
  un modello di stile di livello, gli effetti sono pixel (psd_fx.h).
- Le fixture scrivono gli stili con `useGlobalLight` falso: con la luce globale attiva Photoshop
  salva in `lagl` l'angolo del documento e non quello con cui ha disegnato, quindi il file mente
  sull'ombra e sulla luce dello smusso. Con la luce globale accesa lo smusso e il rilievo venivano
  illuminati dal lato sbagliato (scarto 109 e 160); la formula della luce, che è quella di
  `bevel.rs` (`lagl` 120 = luce da sinistra in alto, `(cos, -sin)`), era già giusta, e il secondo
  errore era il passaggio interno dello smusso che non veniva calcolato per gli stili Emboss.
- `probes/probe_psd_attrib.c` attribuisce lo scarto di un composito reale: griglia 40x50, e per
  ogni cella scende la pila dei record fermandosi sulla prima cosa che dà forma all'immagine
  (contenuto, contenuto con effetti, regolazione calcolata, regolazione tolta, oggetto avanzato,
  gruppo approssimato). Aggiunge le medie a blocchi 8x8, il dump della pila in un pixel (`--at X,Y`),
  il confronto con un altro file (`--ref`, cioè una copia appiattita) e quattro ablazioni della base
  (`CPHOTO_ATTRIB_NOMASK`, `_NOBLEND`, `_NOOPAC`, `_NOCLIP`).
- Il primo giro del probe dichiarava zero celle in cima a una regolazione, e non era vero: nel PSB
  **tutte e 73 le regolazioni hanno il rettangolo vuoto** (non hanno pixel) e cosí i 13 capigruppo, e
  il test sul rettangolo le saltava tutte. Il censimento ora lo stampa (`census:`), il classificatore
  è corretto — un rettangolo vuoto su un record senza pixel vale tutto il documento, un gruppo
  arriva dove arrivano i suoi record, una regolazione ritagliata non ferma la discesa perché tocca
  solo il livello a cui si aggancia.
- Misura sul PSB di riferimento (3992x4990, 534 record, 315 con il bit nascosto, 272 dei 611
  livelli del documento visibili, 49 regolazioni nascoste e 15 ritagliate): lo scarto **non** sta
  nelle cose che mancano. Con il classificatore corretto l'84,6% delle celle ha in cima una
  regolazione che calcoliamo (errore 56,88, l'87,6% della massa d'errore) e il 15,4% contenuto con
  effetti (44,10); zero celle per mappe sfumatura tolte, regolazioni tolte, oggetti avanzati o
  gruppi approssimati. Le medie a blocchi 8x8 sbagliano 44,2 contro 54,9 al pixel: è una differenza
  grossolana di tono e struttura, non di registro.
- Quella regolazione in cima è la stessa per quasi tutto il documento: una regolazione non
  ritagliata copre tutto ciò che sta sotto, quindi l'attribuzione per cella non separa più la causa,
  dice solo che il colore finale passa quasi ovunque attraverso le nostre regolazioni. Da lí in poi
  servono un termine di paragone vero e la bisettrice dei livelli.
- Il bit di visibilità è letto giusto (invertendolo lo scarto sale da 54,9 a 113,2), e le ablazioni
  dicono che ogni meccanismo della base tira dalla parte giusta, con il ritaglio che fa il lavoro
  più grosso: senza ritaglio 150,6; senza maschere 54,9; tutto Normal 56,2; opacità piena 56,2.
- `tests/test_psb.c`: il PSB non può stare nel repository (3 GB), quindi il gate si accende con
  `CPHOTO_PSB` (scratch `CPHOTO_PSB_SCRATCH`, budget `CPHOTO_PSB_BUDGET_MB`) e spento lo dice; quando
  gira tiene il cricchetto a media 55 e 4,4% esatti (misurato 54,874 e 4,49%, effetti 0 lasciati
  fuori).
- `tools/ps-adjust/flatten.ps1` + `flatten.jsx` fanno l'**oracolo vero**: aprono un documento in
  Photoshop, ne appiattiscono una copia e la salvano (`-Source … -Out …`), perché il composito
  salvato dentro un file a livelli può essere vecchio.
- Photoshop **non apre** il PSB di riferimento perché è un file riscritto da PhotoCraft (che dentro
  ci lascia la stringa «Adobe Photoshop 26.5»): sia `finallynewopera.psb` (3,1 GB) sia la sua metà
  `finallynewopera-half.psb` escono con `Error 8000: Cannot open the file because the open options
  are incorrect`, mentre lo stesso script appiattisce senza problemi `weird-1.psb` (460 MB). Il
  composito dentro quei due file è quindi di PhotoCraft, non di Photoshop: il 54,9 (e il nostro
  composito 14 livelli più scuro del loro) è un **confronto fra due implementazioni**, non una
  misura di parità — un segnale da indagare, non un oracolo. Il numero resta come cricchetto.
- Misura su un PSB vero (`weird-1.psb`: 104 livelli, 2 gruppi, 45 effetti) contro la copia
  appiattita da Photoshop: media **11,81**, 66,1% esatti. Attribuzione: contenuto che disegniamo
  43,6% delle celle con errore 3,33; contenuto con effetti 34,0% con 16,48 (47,5% della massa, ed è
  un tetto perché la cella contiene anche il centro del livello); oggetti avanzati o testo 12,6% con
  20,52; il gruppo approssimato 9,8% con 22,28. Lo scarto sta dove manca o è approssimato qualcosa,
  e il contenuto semplice è quasi esatto.
- `tests/test_psb.c` prende l'oracolo con `CPHOTO_PSB_REF` (la copia appiattita) e allora tiene il
  cricchetto a media 11,9 e 66% esatti; senza, confronta con il composito del file e tiene 55 e
  4,4%.
- **Aggiornamento FX1 (2026-11-15):** gli effetti di livello vivono ora su `Layer.fx` e `Layer.fx_stack` (puntatori nulli quando il livello non ha stili, cosí i livelli senza stili non pagano memoria né copie negli snapshot), composti come piani `ext`/`over` in `compose_region`, modificabili dal vivo nel dialogo *Layer Style* (`src/app_fx.c`, `src/engine_fx.c`) e salvati campo-per-campo in `.pcc` versione `PCCDOC07`.
- Prossimo in E4, in quest'ordine: gruppi veri (`EN1`) con E3.6, Cache piani FX (`EN3`), Blend If & Blending Options (`FX2`), Pattern / Multi-FX / Global Light (`FX3`–`FX6`), Mappa sfumatura a N stop (`EN8`) e ZIP (`EN6`) / PSD writer (`EN10`).
- (Prima:) le regolazioni restanti (dai descrittori, porting da `psd_import.rs` e
  `crates/compose/src/adjust*`), poi gli effetti di livello; gruppi veri con E3.6; ZIP (inflate).

### E5 — Compositore GPU (D3D11, porting di `crates/gpu/src/compose.wgsl` in HLSL)
- Solo per il percorso di visualizzazione. La CPU resta il riferimento.
- Il motore si sceglie per documento, come in Photoshop: si scende alla CPU per ciò che la GPU
  non sa fare.
- Gate: differenziale GPU contro CPU con tolleranza misurata sul rumore.

### E6 — Scrittore PSB/PSD, e `.pcc` 06 in streaming dallo scratch

**Aggiornamento M4 (2026-11-15):**
- **ZIP PSD/PSB (`EN6`, `CPHOTO_PSD_ZIP`):** `src/psd_zip.c` e `src/psd_load.c` decodificano ora i canali compressi con `compression = 2` (ZIP grezzo) e `compression = 3` (ZIP con predittore orizzontale per riga).
- **Scrittore PSD/PSB (`EN7`, `CPHOTO_PSD_SAVE`):** `src/psd_save.c` (`psd_save`) scrive file `.psd` e `.psb` con canali e composito finale compressi con PackBits RLE e codificati per bande di `TILE_SIZE` righe senza allocare buffer dell'intero documento.
- **Formato `.pcc` v11 (`PCCDOC11`):** `src/io.c` legge le versioni `v1..v11` e salva in `PCCDOC11` i tile in streaming tramite `io_tiles.c` (`CODEC_BATCH = 64`), includendo `SmartData` (con `source` e `filter_mask` salvati come tile), `TextData`, `ShapeData` e i `PathData` del documento.

**Ordine:** E1 → E3.1/E3.2 (economici, sbloccano subito i documenti con molti livelli) → E2 → E4 →
E3.3–6 → E5 → E6. Il PSB non si apre prima di E1: 479 livelli in RAM non ci stanno.
</content>
