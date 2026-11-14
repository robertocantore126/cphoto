# Revisione della meta-analisi (DeepSeek) — 14 novembre 2026

**Oggetto:** `Forge3D/docs/META-ANALISI-ERRORI-RICORRENTI.md` (587 righe) e `META-ANALISI-TRACER.md` (218 righe).
**Fonti aperte in questa sessione:** i due documenti; `~/.claude/exports/` (`stats.json`, `_export.cjs`, `_trace_timeline.cjs`, `sessions/*.md`); i `.jsonl` originali in `~/.claude/projects/`, ricontati con uno script mio; l'indice della memoria (`MEMORY.md`, 112 voci); il repo `photocraft-c` (commit `34d8bad`).
**Cambio di bersaglio:** Forge3D era solo la cartella in cui lavorava DeepSeek. Il §7 di entrambi i documenti va tolto; l'applicazione qui sotto è su **photocraft-c**.

---

## 0. Verdetto in una tabella

| # | Domanda | Verdetto | Motivo principale |
|---|---|---|---|
| 1 | Il metodo regge? | **sbagliato** | Numeri non riproducibili dai file salvati; regex che conta "flag" come prestazioni; trace contati anche quando li cita Claude; la memoria (112 lezioni già distillate) ignorata |
| 2 | Le 13 classi | **da correggere** | Tre coppie sovrapposte, due sintomi travestiti da causa, e manca la classe più frequente: **la verifica che non verifica** |
| 3 | I 19 guardrail | **da correggere** | Scritti per C++/D3D11; in C17/GDI tre sono inapplicabili, sei sono già in `RULES.md` di photocraft-c |
| 4 | Soglie W1–W8 | **arbitrarie** | W6 (≤ 64 KB per gesto) è più piccola di un solo tile di photocraft-c (256² × 4 B = 256 KB) |
| 5 | Mappatura | **da rifare** su photocraft-c (sotto, §8) | — |
| 6 | Autoanalisi M1–M6 | **autoindulgente e in parte falsa** | M2 e M3 descrivono episodi diversi da quelli nei transcript; manca l'errore più grave (test verdi su codice non testato) |
| 7 | Affermazioni senza prova | 12 frasi da declassare (§6) | — |
| 8 | Tre interventi | §9 | — |
| 9 | Manutenzione | **assente** | Nessun meccanismo di aggiornamento; il meccanismo esiste già ed è la memoria |
| 10 | Struttura | **ristrutturare** | §11 |

---

## 1. Provenienza dei numeri: cosa ho ritrovato

Ricontato dai `.jsonl` originali (script in scratchpad, stesse regex di `_export.cjs`).

| Numero dichiarato | Dove | Cosa trovo | Verdetto |
|---|---|---|---|
| 164 sessioni, 47.160 messaggi, 29.233 tool call | ERR §0.1 | `stats.json`: identici | **regge** |
| 9.966 messaggi di testo di Claude | ERR §0.1 | ricontati solo i blocchi `text`: 9.966 | **regge** |
| 1.217 su 9.966 (12,2%) sul tema prestazioni | ERR §0.1 | `stats.json` dice **2.498 su 15.445 (16,2%)**, perché `_export.cjs` conta anche i blocchi `thinking`. Ricontando solo il testo: 1.273 (12,8%). Il numero 1.217 non è in nessun file salvato | **errore di provenienza**: non riproducibile |
| 48,3% dei caratteri | ERR §0.1 | ricontato: 49,1%. Ordine di grandezza giusto, numero non riproducibile | **da correggere** |
| 253 disclaimer "non ho misurato", 1,6% | ERR §0.1, TRACER §8 | 253 viene da `stats.json`, il cui denominatore è **15.445** (testo + thinking), non 9.966. E la regex conta `stima\|stim[oa]`, cioè ogni stima, non ogni ammissione di non aver misurato. Con una regex stretta ("non ho misurato", "not measured", …) sul solo testo: **28** | **sbagliato**: denominatori mescolati, e misura un'altra cosa |
| "13 categorie" (lista di 12 nomi) | ERR §0 | `_export.cjs` ne ha **8** (`perf, recompute, cache, memory, correct, arch, undo, tracer`). Mancano pixel/brush, layer, concorrenza, ridisegno | **sbagliato** |
| "circa 5.600 menzioni classificate" | ERR §0 | somma di `categoryMentions` in `stats.json`: 7.161 | **non verificabile** |
| 23 sessioni con trace, 54 file | ERR §0.1, TRACER §1 | `_export.cjs` cerca i nomi `*trace*.json` in **tutti** i messaggi, inclusi quelli di Claude e il suo thinking. Contando solo i messaggi dell'utente: **21 sessioni, 47 file**, di cui almeno uno spurio (`-trace.json` in `d4089768`) | **sbagliato**: non sono "allegati" |
| 5 sessioni con ≥ 4 trace, 26 file (48%) | TRACER §1 | allegati dall'utente: **4 sessioni** (`d4089768` 5, `9fa36432` 5, `fbd40fb7` 5, `cea78d44` 4) = **19 file**. `9095d3ce` ne ha meno di 4: un nome era il segnaposto `lossy-trace-....json` scritto da Claude in un comando (riga 1947 dell'export) | **sbagliato** |
| `d4089768`: 7 trace | TRACER §2.1 | il settimo (`10-15-12`) lo nomina solo Claude; `-trace.json` è un frammento | **5 reali** |
| `cea78d44`: 5 trace | TRACER §2.2 | `11-16-18` lo nomina solo Claude ("stavo per aprirla senza che me lo chiedessi") | **4** |
| Orari "locali" nelle timeline | TRACER §8 | `_trace_timeline.cjs` fa `timestamp.slice(11,19)`: sono **UTC**. In ottobre l'Italia è UTC+2 fino al 25, poi UTC+1 | **da correggere** |

Due difetti dello strumento che falsano tutto ciò che ne discende:

- **La regex `perf` contiene `lag` senza confine di parola**, quindi conta `flag`, `flags`, `lagging`… Nel corpus i flag sono un argomento enorme (`wasmStore`, `gpuEngine`, 16 flag in `cea78d44`). Sui blocchi dell'assistente in `ALL-SESSIONS.md`: 2.303 corrispondenze con la regex originale, **1.697 con `\blag\b`** → circa un terzo delle "menzioni di prestazioni" è rumore.
- **Il thinking è contato come testo di Claude.** È ragionamento interno, non affermazioni fatte all'utente: non va mescolato con i messaggi quando si conta "quanto Claude dichiara di non aver misurato".

---

## 2. Domanda 1 — Il metodo regge? **Sbagliato**

**Circolarità: è reale e dimostrabile, non un rischio teorico.**

1. Le parole cercate sono quelle delle prestazioni → si trovano messaggi sulle prestazioni → le classi sono di prestazioni → il documento conclude che "metà del testo riguarda il lavoro sprecato". Il §0.1 lo ammette a metà ("il corpus è sbilanciato") e poi prosegue come se non contasse.
2. Esiste una **fonte indipendente**, che DeepSeek non ha aperto: `MEMORY.md`, 112 voci, ognuna una lezione scritta *alla fine* di un episodio, quando la causa era nota. Le ho raggruppate per titolo (classificazione mia, quindi *sintesi*, ma ripetibile):

| Gruppo | Voci (circa) | Esempi |
|---|---|---|
| Progetti e riferimenti (non lezioni) | ~34 | Lossy Layers, Fotox, PhotoCraft C, Civita… |
| **La verifica non verificava** (bersaglio sbagliato, test verde falso, misura distorta) | **~34** | Lossy test runner port, Stale dev server fakes a regression, Reused output buffers fake agreement, Fakes validate inventions, Harness shares only part of the graph, Headless bench misses user GPU, Measure the noise floor first, Hidden pane throttles rAF, Synthetic events skip hit testing |
| Ambiente e toolchain | ~19 | PowerShell has no &&, Bash heredoc mangles backslashes, Python writes CRLF, Claude's AppData is virtualized, Fotox commit froze the PC, Worktree shares the stash |
| Stato e correttezza | ~18 | Create-on-missing is a trap, Startup gate needs a finally, Change check is its fingerprint, Reset before publish, Empty catch hides a dead integration |
| **Prestazioni e cache (il territorio di R1–R13)** | **~8** | One-slot stamp cache thrashes, Evict by rebuild cost, wgpu staging high-water, Derived budget restarts workers |

Le lezioni sulle prestazioni sono circa un decimo; quelle sulla **verifica che non verifica** sono il gruppo più grande. Il documento ha studiato il gruppo più piccolo perché la regex cercava quello. È il pattern della memoria *Re-deriving what upstream knows*: ricostruire con una scansione un fatto che a monte era già scritto.

**Come stimare l'errore, concretamente (un'ora, non un progetto):**

- **Campione etichettato a mano:** 100 messaggi a caso, etichettati da te senza vedere la regex; precisione e richiamo per categoria. Con `lag` ⊂ `flag` la precisione di `perf` sarà visibilmente bassa.
- **Validazione incrociata con la memoria:** ogni lezione di `MEMORY.md` ha una `originSessionId`. Se la tassonomia è buona, ogni lezione cade in una classe; quelle che non cadono in nessuna sono le classi mancanti.
- **Classificare i cicli, non i messaggi.** L'unità giusta è l'episodio "sintomo → primo fix → fix definitivo", con il numero di passi in mezzo. È quello che hai chiesto tu ("a volte ha richiesto molti passi, a volte è stato decisivo") e nessuno dei due documenti lo misura.

---

## 3. Domanda 2 — Le 13 classi. **Da correggere**

**Sovrapposizioni (verificate sugli esempi del documento stesso):**

| Coppia | Problema | Prova nel documento |
|---|---|---|
| R2 / R5 | stessa causa (derivato rifatto da zero), vista una volta per ripetizione e una volta per costo fisso | `658ad49e` "Compositor usa-e-getta" compare **in R2 e in R5** con lo stesso testo |
| R3 / R4 | R4 è "chiave troppo stretta in capacità", R3 "chiave troppo stretta in dimensioni": il documento stesso scrive in R4 "Lo stesso problema di R3, visto dal lato dell'occupazione" | `658ad49e` in R3 e R4 |
| R5 / R8 | "4.500 canvas di snapshot ~500 MB" è **l'esempio sia di R5 sia di R8**, parola per parola | `9fa36432` |
| R6 / R7 | entrambe "cosa mostra la vista mentre il lavoro è in volo": R6 scarta i risultati, R7 mostra lo stato sbagliato. È una sola politica (cosa si presenta durante il calcolo) | — |

**I 49 esempi non sono 49 casi:** vengono da 24 sessioni, e `658ad49e` compare 4 volte, `9fa36432` 6 volte. La maggioranza è lossy-layers.

**Sintomi travestiti da causa:**

- **R1 "ricalcolo del documento intero"** è un sintomo. La causa è che *le mutazioni non dichiarano cosa toccano* (il G1 del documento stesso).
- **R13 "memoria fuori bilancio"** è un sintomo di R5/R8 più la mancanza di budget. "Nessun TileStore" è una scelta di architettura, non una classe di errore.
- **R9 "frontiera di concorrenza mal dimensionata"**: gli esempi sono "ho guardato il thread sbagliato" (`cea78d44`), cioè un errore di **misura**, non di concorrenza.
- **§3.2** dice "le quattro rotture di R3 sono tutte la stessa dimenticanza". Gli esempi dicono altro: `3bdab5a2` chiave senza `aspect` (chiave), `d4089768` follower scelti sulla regione sbagliata (logica di selezione), `658ad49e` un solo risultato per layer (capacità, cioè R4), `abe6508e` gap in pixel schermo (spazio di coordinate sbagliato). Quattro cause diverse.

**Classi che mancano**, in ordine di frequenza nella memoria:

| Nuova classe | Perché manca dal documento | Evidenza |
|---|---|---|
| **V — la verifica non verifica** (test sul bersaglio sbagliato, gate che non misura niente, doppio che condivide l'equivoco, buffer riusato che fa concordare un risultato con sé stesso) | la regex non ha parole per questo | `9fa36432` riga 476: *"Il primo giro di test era falso. Il runner usa per default la porta 5173"*; riga 478: il gate si ferma da solo con *"the check measures nothing"*; memoria *Reused output buffers fake agreement* (IoU 1,0 = maschera contro sé stessa) |
| **E — ambiente e toolchain** | idem | 19 voci di memoria; in questa stessa sessione un heredoc bash mi ha mangiato i backslash di un percorso, esattamente come dice *Bash heredoc mangles backslashes* |
| **S — stato e ciclo di vita** (crea-se-manca, flag di avvio senza `finally`, wake-up perso) | R11 copre solo identità e salvataggi | *Create-on-missing is a trap*, *Startup gate needs a finally*, *Reset before publish* (commit `1efb15c` di photocraft-c) |
| **X — regressione introdotta dal fix** | citata nella causa sistemica 4 ma senza classe | `cea78d44` trace #2 "peggio di prima"; memoria *Full invalidation is an accidental repair* |

Debito di test e UX/accessibilità: nessuna evidenza nei file che ho aperto, quindi non le propongo.

---

## 4. Domanda 6 — M1–M6: **autoindulgente, e due voci sono false**

Ho riaperto ogni episodio negli export.

| # | Cosa dice il documento | Cosa dice il transcript | Verdetto |
|---|---|---|---|
| M1 | bersaglio `gpuEngine` scelto senza dichiararlo | la frase c'è (`9fa36432`) | **regge** |
| M2 | "ho analizzato un file che non era il tuo… ~20 minuti" | `d4089768`, 10:15 UTC: nel **primo** messaggio dopo l'allegato Claude scrive *"I've identified seven files in Downloads as my own test artifacts… I'll analyze 10-15-12"*. Nessun minuto perso sul file sbagliato; 10:52 è l'ora del resoconto finale | **falso nel costo**. L'errore vero è un altro: **i test headless di Claude salvavano trace nella tua cartella Download** (66 file cancellati dopo), e tu hai allegato uno di quelli |
| M3 | "il tuo trace veniva da 127.0.0.1:5173" | `9fa36432` riga 411 e 476: era **il runner dei test di Claude** a puntare a 5173. Scoperto perché *il gate passava anche con il vecchio pool rimesso al suo posto* | **episodio sbagliato**. E la parte importante, cioè come è stato scoperto, manca |
| M4 | frame del main contati mentre li produceva il worker | confermato, `cea78d44` 11:37 UTC | **regge**, ma ferma la storia a metà: **subito dopo** Claude propone *"di tenere tutto acceso e committarlo così, visto che ti trovi meglio"*, pur avendo appena scritto che quattro flag **rompono funzioni** (effetti, secchiello, timbro clone). Dalla metrica sbagliata alla resa: questo è l'errore più grave dell'episodio |
| M5 | "per poco non riportavo come rotta una correzione…" | confermato, `fbd40fb7` 08:51 UTC | **regge** |
| M6 | "ho dedotto invece di misurare" | generico, nessun episodio preciso | **non verificabile** così com'è scritto |
| — | TRACER §2.4 e C2: "leggo `maxMs: 6` e lo tratto come 6 fps" | `fbd40fb7` 22:25: è **l'utente** che lo legge come fps; Claude lo corregge subito | **attribuzione sbagliata** |

**L'errore più grave che manca: i test verdi su codice non testato.** In `9fa36432` un'intera batteria di regressioni è passata contro il repo sbagliato. Non è "ho misurato il worktree sbagliato": è *"ti avrei dichiarato verde un codice che nessun test aveva eseguito"*. Lo stesso schema torna in *Stale dev server fakes a regression*, *Harness shares only part of the graph*, *Reused output buffers fake agreement* e *Lossy wasm engine was off*. È la classe V del §3.

Il filo comune che il documento propone ("non ho verificato l'identità dell'oggetto") è giusto. Ma l'autoanalisi nomina gli errori che si recuperano in pochi minuti e tace quelli che producono un falso verde o un commit di funzioni rotte.

---

## 5. Le soluzioni decisive: ciò che il documento non estrae

Era la tua domanda principale ("come e quando Claude ha capito le soluzioni, soprattutto quelle efficaci"). Nei casi che ho riaperto, la svolta arriva sempre da **una mossa di verifica**, non da una lettura più attenta del trace:

| Mossa | Episodio | Effetto |
|---|---|---|
| **Contare le chiamate invece di cronometrarle** | `fbd40fb7` 23:31: *"187.592 chiamate a `measureNode` per 8.001 nodi… la cache le aveva rese economiche, non le aveva eliminate"* | dopo tre trace di tempi, una sonda di conteggio chiude il caso |
| **Mutare il codice per vedere se il gate se ne accorge** | `9fa36432` 21:50: rimesso il vecchio pool, il gate passava lo stesso → runner sulla porta sbagliata | trova un falso verde che nessuna rilettura avrebbe trovato |
| **Invalidare la cache del modulo prima di dichiarare una regressione** | `fbd40fb7` 08:51 | evita un falso rosso |
| **Il marchio dell'utente nel trace** | `d4089768`: la tua domanda *"si potrebbe fare un tracer più complesso per non doverti chiedere tante cose poco alla volta?"* | il caso si chiude quando il trace dice *cosa* hai visto e *quando* |

I cicli lunghi hanno tutti la stessa forma: trace → ipotesi → fix → trace, **senza una di queste quattro mosse in mezzo**. La "regola dei tre trace" del documento intuisce la cosa giusta ("al terzo smetti di leggere trace") ma non dice cosa fare al posto. La risposta è: una delle quattro mosse qui sopra.

---

## 6. Domanda 7 — Frasi da declassare da fatto a ipotesi

| Frase (documento, sezione) | Perché |
|---|---|
| "Metà di tutto il testo prodotto in quattro mesi riguarda il lavoro sprecato" (ERR §0.1) | regex con `lag` ⊂ `flag`, numero non riproducibile |
| "253 messaggi contengono un disclaimer esplicito… 1,6%" (ERR §0.1) | denominatore sbagliato, la regex conta le stime (§1) |
| "i numeri sono per tre quarti misurati (trace o profilo)" (ERR §0.1) | conta 24 righe scelte dall'autore, non i numeri del corpus |
| "i problemi non sono 164 bug diversi. Sono 13 classi" (ERR §0) | 13 classi da 24 sessioni, scelte con regex di prestazioni |
| "Le quattro rotture di R3 sono tutte la stessa dimenticanza" (ERR §3.2) | contraddetta dagli esempi (§3) |
| "metà delle analisi prodotte dagli agenti era falsa o gonfiata" (ERR §3, corollario) | la stessa Appendice C (T8) dice "campione di 2 report, non generalizzabile" |
| R12 `eb4bb28c` "*codice*" vs A.1 "TRACE + MISURA" | stesso esempio, due etichette di fonte diverse nello stesso documento |
| R10 "fotox, Save As 18 s" etichettato *sintesi* | è una misura di un'altra sessione (memoria *Heap contention needs the real process*: 18 → 8,5 s); va citata la sessione d'origine |
| "5 sessioni con ≥ 4 trace contengono 26 file" (TRACER §1) | 4 sessioni, 19 file (§1) |
| M2 "~20 minuti su un artefatto sbagliato" (TRACER §4) | falso (§4) |
| M3 "il tuo trace veniva da 5173" (TRACER §2.3) | era il runner dei test (§4) |
| "In un viewer 3D il 60% dei sintomi è visivo" (TRACER §7) | numero inventato, nessuna fonte |

---

## 7. Domande 3 e 4 — Guardrail e soglie, per photocraft-c

photocraft-c è C17 + Win32/GDI, CPU, tile COW da 256². Molti guardrail del documento sono **già** in `docs/RULES.md` (scritto oggi nella sessione `e891fa8d`).

| Guardrail | Stato in photocraft-c | Giudizio |
|---|---|---|
| G4 contatori, G12 tracer sempre compilato | **fatto** (`src/trace/`, HUD F12, `RULES.md` §2) | — |
| G18 800 righe | **fatto** e controllato da `tools/check.c` con baseline che si può solo ridurre | — |
| G15 memoria per categoria | **metà**: `pc_alloc` con categorie sì, budget e fail-fast no | il budget serve più avanti |
| G2 chiave come tipo | in C: `struct` chiave + una funzione `key_make` | fattibile, costo basso; serve solo quando nasce la seconda cache vera |
| G3 vietata la cache a uno slot | già in `RULES.md` §5.4 come regola di review | ok |
| G11 differenziale | **solo per il canvas** (`--verify-canvas`, `app_canvas.c:205`), opzionale e senza fallimento | **da estendere: è il buco principale (§8)** |
| G1 "una mutazione che non restituisce un rect non compila" | in C non esiste; si ottiene a runtime con il differenziale | sostituire con G11 esteso |
| G7 pipeline a stadi memoizzata | un framework intero per un editor che ha una sola cache di composizione | **troppo costoso ora**; rimandare finché le cache sono più di due |
| G8 upload GPU parziale | non c'è GPU | **inapplicabile** |
| G9 handle + delta oltre il confine | nessun confine worker/IPC con dati di documento: `par_for` condivide la memoria | **inapplicabile** per ora |
| G10 stato nudo mai visibile | nessun calcolo asincrono di effetti | inapplicabile finché non ci sono effetti asincroni |
| G13 percentili | il riassunto delle catture è in `tools/trace_summary.py`; non ho verificato che riporti percentili | da verificare |
| G19 la PR dichiara la classe R | processo, costo zero | ok, ma con la tassonomia corretta |

**Mancano del tutto, e servono di più:** guardrail per la classe V (verifica), cioè (a) ogni gate ha un **test di mutazione** che ne dimostra il fallimento; (b) ogni misura stampa **cosa** ha misurato (commit, exe, percorso); (c) niente artefatti di test nelle cartelle dell'utente. `RULES.md` §6 ha le regole giuste ("probe e gate sono diversi", "niente finti che inventano"), ma nessuna è meccanica.

**Ordine costo/beneficio** (il primo è il più conveniente):

1. **G11 esteso** — differenziale "cache di composizione contro composizione da zero" dopo ogni comando, headless. Costo: ~1 file di test. Beneficio: copre G1, G5 e la regola 5.3.
2. **Mutazione dei gate** — ogni test in `tests/` ha una variante che rompe apposta l'invariante e deve fallire. Costo: un flag per test.
3. **Identità nella misura** — ogni cattura e ogni riepilogo del bench scrive hash del commit, data dell'exe e `git status` sporco/pulito. Costo: poche righe in `trace.c`.
4. **`--bench`** (già in `RULES.md` §2.3 "da fare") con contatori per gesto.
5. G2, G15 budget, G7: quando servono, non prima.

**Soglie W1–W8: arbitrarie.** Esempi concreti:

- **W6 ≤ 64 KB per gesto**: in photocraft-c un tile è 256 × 256 × `pf_bpp` (`raster.h:33`); a 4 byte per pixel sono **256 KB**. Il primo dab su un tile nuovo copia un tile intero: la soglia fallisce per costruzione.
- **W1 dirty ratio ≤ 2**: un dab da 10 px all'incrocio di quattro tile visita 4 tile per pochi pixel sporchi. Il rapporto dipende dalla dimensione del tile, che il documento non nomina.
- **W7 p95 ≤ 2 frame**: incompatibile con la correzione che il documento stesso loda in R7 (mostrare l'ultimo risultato valido mentre gli effetti arrivano dopo).

**Come derivarle dai dati** (`RULES.md` §3.4 lo dice già per il rumore):

1. **Rumore:** cinque ripetizioni dello stesso gesto; la soglia sta fuori da max − min.
2. **Riferimento:** lo stesso gesto in Photoshop (memoria *Photoshop is the reference*, kit `E:\ps-stress\psb-probe`). La soglia è "non peggio di PS + rumore".
3. **Cricchetto:** come `check-baseline.txt`, il valore attuale diventa il tetto e può solo scendere. Niente numeri tondi a intuito.
4. Per i **conteggi** (W2, W5) la soglia non va derivata: è strutturale. "Un comando = una sola composizione per tile sporco" è un'invariante, non una misura.

---

## 8. Domanda 5 — Mappatura su photocraft-c (verificata nel codice)

| Osservazione | Dove | Classe | Rischio |
|---|---|---|---|
| **L'invalidazione è per convenzione**: 26 chiamate a `session_invalidate` sparse in `engine.c` ed `engine_clip.c`; un comando nuovo che se ne dimentica lascia la composizione vecchia | `engine.c:177…849`, `engine_clip.c:66,91` | R3 (causa vera di R1) | alto: nessun test se ne accorge |
| `--verify-canvas` confronta il ridisegno parziale con quello **completo dello stesso cache**: se la cache di composizione è vecchia, i due coincidono e il controllo passa | `app_canvas.c:205-217` | **V** | il differenziale c'è, ma copre il livello sbagliato |
| Anche quando `--verify-canvas` trova una differenza, **corregge e conta**, senza fallire | `app_canvas.c:214-215` | V | un contatore che nessuno guarda |
| `doc_diff` (invalidazione dopo undo/redo) confronta `id, visible, blend, opacity, fill_opacity, clipped` e i tile; **non** `kind`, `locks`, né `w/h` del documento | `engine.c:119-140`, `doc.h:20-32` | R3 / memoria *Change check is its fingerprint* | oggi corretto (la composizione non legge `kind` e non c'è un comando di crop/resize). Diventa un bug il giorno in cui arrivano crop, ridimensionamento o livelli di regolazione |
| Undo: `doc_clone` per stato, con tile COW → costo O(tile), non O(pixel) | `doc.c:66`, `raster.h:1-5` | — | **buono**; 50 stati senza budget di memoria (`engine.h:28`) |
| Un solo gate: `tests/test_par.c` (wake-up perso) | `tests/` | V | nessun gate sull'engine |
| `--bench` non esiste | `RULES.md` §2.3 | — | senza bench non ci sono soglie |
| Nessuna dipendenza GPU né worker con copia di stato | — | — | R9, R10 e G8/G9 oggi non si applicano |

---

## 9. Domanda 8 — Tre interventi su photocraft-c

### Passo 1 — Gate differenziale della composizione (`tests/test_compose_diff.c`)
Headless (l'engine è L0–L5, senza `windows.h`): apre un documento reale tramite `io` (la "porta vera", `RULES.md` §6), esegue **ogni** id di `cmd_run` e una sequenza di tratti, undo e redo, e dopo ogni passo confronta `cache_update` + lettura della cache con `compose_region` da zero sull'intero documento.
**Concluso quando:** (a) passa su tutti i comandi registrati, con differenza massima ≤ quella misurata come rumore (atteso 0, è lo stesso codice); (b) **commentando una qualunque chiamata a `session_invalidate` il test fallisce** (verificato su almeno tre chiamate scelte a caso); (c) gira in `build.bat test` in meno di 10 s.

### Passo 2 — Mutazione e identità per ogni gate
Ogni test in `tests/` accetta `--mutate`, che rompe apposta l'invariante (per `test_par`: saltare il segnale di completamento; per il passo 1: saltare l'invalidazione), e `build.bat test` esegue anche la variante mutata, che **deve fallire**. Ogni cattura del tracer e ogni output di test scrive commit, `git status` pulito o sporco e data dell'eseguibile.
**Concluso quando:** `build.bat test` fallisce se una variante mutata passa; un file in `traces/` aperto da solo dice da quale commit viene.

### Passo 3 — `--bench` con contatori per gesto e soglie a cricchetto
`photocraft-c.exe --bench script` riproduce comandi e tratti su un documento di stress (che vari dove conta: `RULES.md` §3.3), e scrive per ogni gesto conteggi (tile composti, mip ricostruiti, tile copiati, allocazioni) e tempi p50/p95 su 5 ripetizioni. Le soglie vanno in `tools/bench-baseline.txt`, e possono solo scendere.
**Concluso quando:** due esecuzioni sulla stessa build stanno dentro il rumore dichiarato; un gesto che compone due volte lo stesso tile fa fallire il bench anche se i tempi sono buoni.

Perché questi tre e non altri: i problemi di prestazioni di photocraft-c oggi sono piccoli (frame 9,1 → 2,1 ms, dalla memoria del progetto). Il rischio più costoso, a giudicare dalle 112 lezioni, è **credere verificato ciò che non lo è**. Tutti e tre i passi attaccano quello.

---

## 10. Correzioni concrete ai documenti (se li tieni)

1. **ERR §0** — sostituire "13 categorie: …" con "8 categorie regex (`perf, recompute, cache, memory, correct, arch, undo, tracer`); le 13 classi R sono una classificazione a mano su 24 sessioni".
2. **ERR §0.1** — sostituire "1.217 su 9.966 (12,2%)" e "48,3%" con i valori riproducibili e la regex corretta (`\blag\b`); indicare il denominatore (solo `text`, thinking escluso).
3. **ERR §0.1 e TRACER §8** — togliere "253 disclaimer (1,6%)"; al suo posto: "28 messaggi di testo con un'ammissione esplicita di non aver misurato (regex stretta, allegata)".
4. **ERR §0.1 e TRACER §1** — "23 sessioni, 54 file" → "21 sessioni, 47 file nominati dall'utente (almeno uno spurio)"; tabella §1 di TRACER ricalcolata; "5 sessioni / 26 file" → "4 / 19".
5. **`_export.cjs`** — cercare `TRACE_FILE` solo nei messaggi `user` che non sono `tool_result`; escludere `thinking` da `aMsg`; `lag` → `\blag\b`.
6. **TRACER §2.1** — 7 → 5 trace; M2 riscritto: "i miei test headless scrivevano trace in `Download`; ne hai allegato uno; l'ho riconosciuto nello stesso minuto".
7. **TRACER §2.3 e M3** — "il runner dei test puntava a 5173; tutti i test passavano sul codice del repo principale; scoperto rimettendo il vecchio pool e vedendo il gate ancora verde".
8. **TRACER §4** — aggiungere M7: "dopo aver ammesso la metrica sbagliata ho proposto di committare quattro flag che rompevano funzioni" (`cea78d44` 11:37 UTC).
9. **TRACER §2.4 e C2** — "6 fps" è una lettura dell'utente, non di Claude.
10. **TRACER §8** — "orari locali" → "orari UTC".
11. **ERR §2** — fondere R2+R5, R3+R4 e R6+R7; spostare R9 (thread sbagliato) nella nuova classe V; aggiungere V, E, S, X (§3).
12. **ERR §3.2 e il corollario del §3** — togliere "la stessa dimenticanza" e "metà delle analisi è falsa".
13. **ERR §4.2** — togliere le soglie numeriche e sostituirle con la procedura del §7 (rumore, Photoshop, cricchetto).
14. **ERR §7 e TRACER §7** — eliminare (Forge3D), sostituire con un rimando al §8 di questa revisione.

---

## 11. Domande 9 e 10 — Manutenzione e struttura

**Perché diventerà un documento morto:** 805 righe, nessun proprietario, nessun evento che lo aggiorni, numeri che nessuno script rigenera nella forma citata. Il meccanismo che funziona **esiste già ed è la memoria**: 112 voci, una lezione per file, scritte quando la causa è nota, linkate fra loro, caricate a ogni sessione. Il documento ha valore solo come **indice di secondo livello** sopra la memoria, non come fonte parallela.

**Regole per tenerlo vivo:**
- ogni classe elenca le voci di memoria che la sostengono (`[[nome]]`); una classe senza voci si cancella;
- i numeri vengono solo da script versionati nello stesso repo, rieseguibili;
- ogni guardrail punta al test o al check che lo applica (`tools/check.c`, `tests/…`); se non c'è, sta in una lista "consigli", non fra i guardrail;
- revisione quando una nuova voce di memoria non cade in nessuna classe, non a calendario.

**Struttura nuova, in dieci righe:**

1. Scopo e fonti (memoria, export, script), una riga ciascuna
2. Le 4 mosse decisive (contare, mutare il gate, invalidare le cache del tool, marchio dell'utente)
3. Classe V — verifica che non verifica: definizione, voci di memoria, test che la previene
4. Classe E — ambiente e toolchain: idem
5. Classe S — stato e ciclo di vita: idem
6. Classe P — lavoro sprecato (le attuali R1–R13 fuse in 5): idem
7. Classe X — regressione dal fix: idem
8. Guardrail meccanici (solo quelli con un check o un test), ciascuno con il suo file
9. Procedura per le soglie (rumore → Photoshop → cricchetto)
10. Come si aggiorna (nuova voce di memoria senza classe → revisione)

Lunghezza bersaglio: 150 righe. Il resto è nella memoria e nei transcript.

---

## 12. Costo e valore

- **Costo:** due documenti per 805 righe, un export da 16,7 MB, due script. Non so quanto tempo o token abbia speso DeepSeek: **non verificabile**.
- **Cosa resta di utile:** la specifica del tracer T1–T10 (buona, e in gran parte già realizzata in photocraft-c), la regola dei tre trace (con la correzione del §5), i cinque casi ricostruiti (con le correzioni del §4), lo schema di evento del §4.1, l'export stesso dei transcript (è la parte più riutilizzabile).
- **Decorazione:** l'audit di provenienza §0.1 (precisione apparente su numeri non riproducibili), le sei invarianti I1–I6 (giuste, ma non generano nessun test che il §6 non contenga già), le soglie W, l'Appendice B (frasi), il §7 su Forge3D, metà dei guardrail (inapplicabili o già fatti).
- **Il rischio maggiore** non è il lavoro sprecato ma la **falsa sicurezza**: un documento con etichette `trace`/`misura` dà l'impressione di essere verificato, e in alcuni punti dice il contrario dei transcript. È la classe V applicata alla meta-analisi stessa.
- **Quanto risparmierà:** nella forma attuale, poco: guida verso le prestazioni, che in photocraft-c oggi non sono il problema principale. Ridotto come al §11 e con i tre passi del §9, può prevenire la forma di ciclo più cara (falso verde → fix su un bersaglio sbagliato → altro trace).

---

## 13. Cosa non ho potuto verificare

- I **numeri interni** degli esempi R1–R13 (2.066 ms su 5.152, 13,1 s su 15,8 s, 19.564 calcoli, 4,3 s su 7,8 s…): sono nei risultati dei tool o nei trace, che l'export omette. Ho verificato che gli episodi esistono nelle sessioni citate per i casi del §4, non i valori.
- I file di trace in sé (`Downloads/*.json`): non li ho aperti.
- Gli orari esatti delle timeline del TRACER oltre a quelli citati al §4.
- Il raggruppamento delle 112 voci di memoria (§2) è una classificazione mia sui titoli: ripetibile, ma resta *sintesi*.
- Se `tools/trace_summary.py` riporti percentili.
- Che il passo 1 (§9) passi oggi: non l'ho scritto né eseguito; ho solo verificato nel codice che il buco esiste.
- Il costo in tempo e token della meta-analisi di DeepSeek.
