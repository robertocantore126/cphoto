# Regole del repository cphoto

Queste regole valgono per chiunque scriva codice qui, persone o agenti. Le regole marcate
**[check]** sono verificate da `tools/check.c` a ogni build: una violazione nuova fa fallire la
build. Le altre si verificano in review.

Decise il 2026-11-14: tracer nostro in C, limite di 800 righe per file, misure sempre compilate
e attivate a runtime, repository locale.

---

## 1. Obiettivo

Un editor di immagini veloce da modificare (build completa in meno di un minuto) e misurabile in ogni
sua parte. PhotoCraft (Rust) resta il riferimento per le formule e le scelte dell'engine;
Photoshop resta il riferimento per il comportamento.

**PSD non è una priorità.** Il formato di cphoto è `.pcc`. Apertura e salvataggio di PSD/PSB restano
come sono, possono perdere contenuto e per ora non ricevono lavoro nuovo. Il codice `psd*.c` si
tocca solo se una modifica altrove non compila senza.

## 2. Misure: il tracer integrato

Ogni parte dell'app deve poter rispondere a "quanto costa e quante volte succede" senza
strumenti esterni. Il tracer è codice nostro in C, sempre compilato, acceso a runtime.

### 2.1 API (in `src/trace/`)

```c
PC_ZONE_BEGIN("compose.tile", CAT_CPU);   /* zona con timestamp QPC */
...
PC_ZONE_END();
PC_COUNT(C_TILES_COMPOSED, 1);            /* contatore per frame e totale */
PC_GAUGE(G_MEM_PROCESS_PRIVATE, bytes);   /* valore istantaneo */
void *p = pc_alloc(n, MEM_TILE);          /* allocazione con categoria */
pc_free(p);
```

- Le zone vanno in un ring buffer **per thread**: nessun lock, nessuna allocazione, nessuna
  stringa costruita nel percorso caldo (il nome è un letterale).
- Tracer spento: ogni zona costa un solo controllo di un flag. Acceso: il costo del tracer si
  misura (zona `trace.overhead`) e deve restare sotto il 5% del tempo di frame.
- Le categorie delle zone sono `CAT_CPU`, `CAT_GPU`, `CAT_IO`, `CAT_UI`, `CAT_WORKER`.

### 2.2 Cosa deve essere misurato

| Domanda | Come si misura |
|---|---|
| Tempo di ogni operazione | `cmd_run` apre una zona con l'id del comando; anche `tool_down/move/up`, apertura e salvataggio file |
| Allocazioni e deallocazioni | `pc_alloc/pc_free` contano numero e byte per categoria (`MEM_TILE`, `MEM_SCRATCH`, `MEM_CACHE`, `MEM_UI`, `MEM_DOC`, `MEM_IO`), per frame e in totale |
| Memoria corrente e picco | byte vivi e picco per categoria (dall'allocatore) + memoria privata e picco del processo (dal sistema) |
| Tile renderizzati | contatori: tile composti, tile mip ricostruiti, tile copiati (copy-on-write), tile creati e liberati |
| Cache hit/miss | **ogni** cache dichiara hit, miss ed evizioni (icone, cache di composizione, miniature, future cache) |
| Tempo di compositing | zona per tile (`compose.tile`) + zona totale (`compose.update`) |
| Tempo di aggiornamento del canvas | zone `canvas.render`, `canvas.overlays`, `ui.frame`, `present`; latenza input→schermo |
| Operazioni GPU/CPU | categoria su ogni zona. Ogni operazione GPU (quando ci sarà) ha una zona CPU di invio e una zona GPU da timestamp query |

### 2.3 Come si leggono

- **HUD (F12):** sovrapposto al canvas: frame, compositing, tile, memoria e picco, allocazioni
  per frame, hit rate delle cache. Valori dell'ultimo frame e media mobile.
- **Cattura (Ctrl+Alt+P):** scrive `traces/<data>.json` in formato Chrome Trace Event, da aprire
  in [ui.perfetto.dev](https://ui.perfetto.dev). Contiene zone, contatori e memoria nel tempo.
- **Avvio con il tracer acceso:** `cphoto.exe --trace [file]` apre con l'HUD visibile.
- **Bench da riga di comando:** `cphoto.exe --bench <script> [--repeat N] [--json file]
  [--baseline file]` riproduce una sequenza di comandi e tratti (gli id dei comandi sono stabili)
  senza finestra e senza interazione, stampa per passo tile composti, allocazioni e tempi p50/p95
  del lavoro di composizione che il passo causa, scrive un riepilogo JSON e esce con codice 1 se
  un passo costa più della sua riga in `tools/bench-baseline.txt` (una riga per passo, nell'ordine
  dello script; la lista può solo scendere). `tests/test_bench.c` lo applica a ogni `build.bat test`.

### 2.4 Definizione di "fatto"

Un sottosistema nuovo non è finito finché non ha le sue zone e i suoi contatori. Una cache nuova
non è finita finché non conta hit, miss ed evizioni.

## 3. Regole di misura (lezioni già pagate)

1. **Conta, non solo il tempo.** Una media bassa può nascondere un numero enorme di chiamate.
   Riporta sempre conteggio e tempo, e dividi i totali in parti.
2. **Le cache nascondono i bug.** Rimisura a cache fredda e con un input più grande prima di
   dire che qualcosa è veloce.
3. **I dati di stress devono variare dove conta.** Tile tutti uguali, layer vuoti o colori
   uniformi misurano niente e passano lo stesso.
4. **Prima il rumore di fondo.** Ripeti la stessa misura almeno 5 volte prima di fissare una
   soglia; una soglia dentro il rumore misura il rumore.
5. **Misura l'app vera.** Un probe isolato in un processo pulito non vede contesa sull'heap,
   driver GPU, cache calde o fredde. I numeri che contano vengono dall'eseguibile reale.
6. **Prima il frame dell'interfaccia.** Prima di ottimizzare il canvas, guarda quanto costa il
   resto del frame (pannelli, menu, miniature).
7. **Leggi il codice prima di misurare** quando riprendi lavoro di altri.
8. **I filtri dello strumento sono assunzioni.** Registra tutto, filtra dopo.
9. **Lo strumento non deve distorcere.** Niente lavoro pesante dentro il tracer; il suo costo si
   misura come quello di tutto il resto.
10. **Riferimenti:** Photoshop per il comportamento e i tempi, PhotoCraft Rust per le formule.
11. **Verifica il bersaglio.** Prima di dire "verde" o "corretto": l'eseguibile è quello appena
    compilato, dal commit e dalla cartella giusti.
12. **Un fix, una misura:** stesso input, stesse opzioni e stessa build di base prima e dopo.
13. **Regola dei due fix.** Se il sintomo resta dopo due correzioni, non provarne una terza: conta le
    chiamate, reintroduci il bug per vedere se il gate lo prende, svuota le cache, oppure chiedi un
    gesto riproducibile.
14. **Accendere un percorso dormiente è una funzione nuova** da verificare, non un'ottimizzazione.

## 4. Struttura e dimensioni

### 4.1 Livelli (come PhotoCraft) [check]

```
L0  base  color  raster  trace            (nessuna dipendenza dalla piattaforma)
L1  doc
L2  paint  ops
L3  compose
L4  io
L5  engine                                (headless: niente UI)
L6  plat_*  gfx  svg  ui  app  main       (Win32, GDI, GDI+)
```

Ogni file sta nella cartella del suo modulo [check]. Il modulo si riconosce dall'inizio del nome (tabella `MODULES` in
`tools/check.c`):

| Cartella | Contiene |
|---|---|
| `src/base` | tipi, job, colore, json, lz4, `plat.h` (l'interfaccia verso Windows) |
| `src/trace` | tracer, log, allocatori |
| `src/raster` | superfici, tile, tile differiti, spill |
| `src/doc` | documento e livelli |
| `src/paint` | pennelli e ritocco |
| `src/ops` | operazioni, filtri, regolazioni (`adjust*` è L0: solo formule) |
| `src/compose` | composizione, su CPU e su scheda video |
| `src/io` | `.pcc`, immagini, PSD |
| `src/engine` | sessione, comandi, storia, LLM, bench |
| `src/plat` | implementazione Win32 e D3D11 |
| `src/ui` | finestra, pannelli, dialoghi, `main.c` |

- Un file nuovo entra nella build da solo (`tools/sources.bat` prende ogni `.c` delle cartelle). Solo i file di `src/ui` che
  servono ai gate si elencano lì a mano.
- Gli header si includono con il solo nome (`#include "doc.h"`), quindi due file non possono avere lo stesso nome [check].
- Un file include solo header del suo livello o di livelli inferiori.
- `windows.h` e le API Win32 compaiono solo nei file `plat_*.c` e in L6. L'engine (L0–L5) usa
  `plat.h` (thread, atomici, tempo, file, memoria di processo), così resta compilabile e
  testabile senza finestra.

### 4.2 Dimensioni [check]

- **Massimo 800 righe per file** `.c` o `.h`.
- **Massimo 120 righe per funzione.**
- Quando si toglie un interruttore si toglie anche il ramo che non serve più: un `true` o un `false` scritto dentro una
  condizione fa fallire la build [check].
- Un file che si avvicina al limite si divide per responsabilità (per esempio `app.c` in
  `app_canvas.c`, `app_panels.c`, `app_options.c`, `app_input.c`), non per numero di righe.

### 4.3 Memoria [check]

- Niente `malloc`, `calloc`, `realloc`, `free` fuori da `src/trace/alloc.c`: si usano
  `pc_alloc/pc_calloc/pc_realloc/pc_free` con una categoria.
- Nessuna allocazione per elemento dentro un ciclo parallelo: ogni worker ha il suo buffer di
  lavoro riusato. (Una `malloc` per tile in 12 thread ha dimezzato il throughput di un salvataggio
  in Fotox, e un probe isolato non lo mostrava.)
- **Memoria di lavoro di un'operazione:** due o più buffer si prendono da un'`Arena` (`trace/arena.h`) e si
  restituiscono tutti con una sola `arena_free`, anche nelle uscite anticipate. I tile non ci stanno: hanno
  un conteggio dei riferimenti (`tile_retain`/`tile_release`).
- Quanto dipende dalla dimensione del documento si chiede con `xmalloc_try` o `arena_try`, e senza memoria il
  documento resta com'era e l'utente lo sa. `xmalloc` è per il resto.
- `strcpy`, `strcat`, `sprintf`, `gets` e simili sono vietati [check]: si usano `snprintf` e copie con la dimensione.
- **Chi scrive oltre un blocco o lo libera due volte viene preso:** ogni blocco ha byte di guardia che
  `pc_free` controlla, in ogni build. L'app avvisa di salvare con un altro nome; un gate si ferma lì.
- **Dopo aver toccato puntatori, dimensioni o durata di un oggetto:** `build.bat asan` (AddressSanitizer, si ferma alla
  riga dell'errore; anche con i nomi dei gate da eseguire) e `build.bat analyze` (analisi statica; la lista
  `tools/analyze-baseline.txt` può solo scendere). Il contratto LLM di ogni build controlla anche che nessun
  comando perda memoria. UBSan non c'è in MSVC.

### 4.4 Un comando non aspetta i suoi pixel

Un comando ritorna entro un frame; prima si calcola ciò che è sullo schermo, il resto in background o quando serve.
`tests/test_fast_path.c` prova ogni filtro, regolazione, operazione e comando delle tabelle su un layer grande: uno
nuovo ci finisce da solo, e se calcola tutto prima di tornare il gate fallisce. La sua lista di eccezioni può solo scendere.

| Il pixel del risultato dipende da | Si usa |
|---|---|
| se stesso, o i vicini entro un raggio | `surface_defer_op` (`raster_defer.h`), un tile alla volta |
| tutta l'immagine (statistiche, riempimenti, contorni) | `surface_defer_whole`: una volta sola, in background |
| il layer intero, per un effetto | `session_fx_later_one` (`engine_fx_later.h`) |
| ciò che un altro programma chiederà, forse | `plat_clipboard_offer_image`: si produce alla richiesta |

- Su un risultato differito non si chiamano `surface_prune` né `surface_content_bounds`: li calcolano. I confini si
  prendono da `surface_bounds_outer`.
- I tile che nessuno legge e che sono usati in parte restano in memoria solo come le loro celle da 32 px
  (`spill_cells.c`); `tile_pin` li rimette interi. Nessuno deve tenere il puntatore a un tile dopo `tile_unpin`.
- Un thread che un frame aspetta non usa `plat_sleep(1)`: Windows lo arrotonda fino a 15,6 ms, un frame intero.
  Si usa `plat_sleep_fine`.

## 5. Regole di codice (bug già incontrati)

1. **Nessun fallimento silenzioso.** Un valore di ritorno di errore non si ignora e non si
   sostituisce con un fallback muto: un'integrazione rotta sembrerebbe funzionare. Il cast `(void)`
   è ammesso solo con un commento che dice perché.
2. **Leggere non crea.** Le funzioni che leggono un tile o un oggetto non lo creano. Le funzioni
   che creano hanno un nome che lo dice (`surface_tile_mut`). Una scrittura in sospeso su un
   oggetto cancellato non deve resuscitarlo.
3. **L'invalidazione stretta va provata.** Restringere un'invalidazione (da "tutto" a "solo i
   tile cambiati") richiede un test che confronti il risultato con l'invalidazione completa: la
   versione completa ripara per caso i bug di staleness.
4. **Le cache si chiavano sui loro input**, non su un numero di versione globale. Si evince per
   costo di ricostruzione, non solo per dimensione. Non si sfratta ciò che il consumatore leggerà
   subito dopo. Una cache a uno slot sotto input variabile va in thrashing.
5. **Il fingerprint di "è cambiato?" include ogni campo** che il risultato usa, e nient'altro: i byte di riempimento di
   una `struct` non hanno un valore, quindi si azzera prima la `struct` o si calcola l'hash campo per campo.
6. **I buffer di output riusati falsano i confronti:** copia il risultato prima di chiamare di
   nuovo la funzione che lo produce.
7. **Le flag di avvio si impostano su tutti i percorsi**, anche in caso di errore.
8. **File:** un solo handle serializza le letture parallele su Windows; per I/O parallelo si usa
   un pool di handle.
9. **Lavoro asincrono.** Un evento di completamento si azzera prima di pubblicare il lavoro. Un
   risultato in background si scarta se sono cambiati i suoi input, non "il documento".
10. **L'identità è un id stabile**, mai la posizione o l'indirizzo di un buffer.
11. **Pixel.** Premoltiplicato e dritto non si mescolano: alfa 0 → colore 0. Ogni coordinata dichiara
    il suo spazio (documento, schermo, tile) e la sua origine.
12. **Lo stato dell'interfaccia ha una sola risposta per domanda**, in `app_state.c`: overlay in
    `OVERLAYS[]`, gesto in `App.gesture`, modalità in `app_edit_mode`, frame richiesti in
    `app_wants_ticks`. Un overlay, un gesto o una modalità nuovi si aggiungono lì. La maschera attiva
    si chiede a `session_paints_mask`.

## 6. Test e gate

- `build.bat test` compila ed esegue `tests/` senza finestra. I gate passano prima di ogni commit.
- **Gate differenziale:** dove due implementazioni devono coincidere (CPU e futura GPU, scalare e
  SIMD, il C e PhotoCraft Rust su blend e pennello) si confrontano meccanicamente su dati reali,
  con una tolleranza misurata sul rumore.
- **Fixture dalla porta vera:** i documenti di test si costruiscono con i comandi e con `io`, non
  scrivendo direttamente nelle strutture (si salterebbe la normalizzazione).
- **Niente finti che inventano:** un doppio scritto a mano concorda con il codice perché ne
  condivide l'equivoco. Per i formati si usano file reali.
- **Un gate deve poter fallire.** Ogni gate contiene un autocontrollo che inietta il bug e pretende
  di vederlo.
- **Lavoro per gesto.** Frame fermo: 0 tile composti e 0 allocazioni. Dopo un comando ogni tile sporco
  si compone una volta sola (`tests/test_work_budget.c`).
- **Ogni fotogramma, non solo l'ultimo.** Ciò che il canvas mostra durante un gesto si prova con
  `tests/canvas_frames.h`: ogni frame deve essere uno stato intero del documento, e al rilascio l'immagine non cambia.
- **Probe e gate sono diversi:** i probe (misure usa e getta) vivono in `probes/` e non bloccano
  nulla; i gate stanno in `tests/` e asseriscono un'invariante.

## 7. Repository

- Ramo `main`. Commit solo con build, check e test verdi.
- Identità git: l'indirizzo noreply di GitHub già configurato; mai l'email personale.
- Testo UTF-8 senza BOM, fine riga LF (`.bat` in CRLF), imposto da `.gitattributes`. Non riscrivere
  file con `Set-Content` di PowerShell o con `open(p, "w")` di Python: cambiano codifica e fine riga.
- Fuori dal repository: `obj/`, eseguibili, `*.pdb`, `traces/`. Dati di test grandi su `E:\`.
- Lo stato si dichiara da `git status` e `git log`, mai a memoria.
- **Documenti:** `README.md`, `CLAUDE.md`, `docs/RULES.md`, `docs/PLAN.md` e `docs/LLM.md`. Il piano è uno solo e contiene solo
  lavoro aperto: una voce finita si cancella. Niente report, audit o piani con la data: restano nei messaggi di commit.
