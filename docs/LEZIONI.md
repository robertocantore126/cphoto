# Lezioni — cphoto

Le classi di errore tornate in quattro mesi di editor tipo Photoshop (lossy-layers, Fotox, PhotoCraft,
Pixelroom, r-node, cpaint, VectorCraft), compresse in regole. Ogni regola dice **quale controllo**
la applica in cphoto; dove il controllo non c'è è scritto **manca**, ed è debito.

Fonti: le lezioni nella memoria di Claude (citate per nome) e gli episodi riletti nei transcript
(citati per sessione). Revisione della meta-analisi precedente: `REVISIONE-META-ANALISI.md`.
Le regole operative sono in `RULES.md`; questo file dice perché esistono e cosa le fa rispettare.

**Principio.** Una nota non impedisce un errore: lo impedisce un controllo che fallisce da solo.
(14/11: un heredoc ha mangiato un percorso mentre la lezione `bash-heredoc-mangles-backslashes`
era caricata.)

---

## 0. Le quattro mosse che chiudono i cicli

I cicli "fix → non funziona → fix" si sono chiusi sempre con una di queste, mai con un trace in più.

1. **Conta, non cronometrare.** Tre trace di tempi non hanno trovato 187.592 chiamate per 8.001 nodi;
   una sonda di conteggio sì (`fbd40fb7`).
2. **Rompi apposta.** Se reintroducendo il bug il gate resta verde, il gate non verifica: così si è
   scoperto che i test giravano sul repo sbagliato (`9fa36432`).
3. **Svuota le cache dello strumento** (server, modulo, build, obj) prima di dichiarare una regressione
   o un fix (`fbd40fb7`, `stale-dev-server-fakes-a-regression`).
4. **Fatti dire cosa e quando**: marchio nel trace, gesto riproducibile, documento dell'utente (`d4089768`).

**Regola dei due fix:** se il sintomo resta dopo due correzioni, la terza azione è una delle quattro
mosse, non un'altra correzione.

---

## V — La verifica non verifica (la classe più frequente)

Il test o la misura passa, ma su un oggetto diverso da quello che conta.

| # | Forma | Regola | Lezioni |
|---|---|---|---|
| V1 | bersaglio sbagliato | prima di dire "verde": l'eseguibile è quello appena compilato, dal commit e dalla cartella giusti | `stale-dev-server-fakes-a-regression`, `lossy-test-runner-port`, `restore-by-copy-keeps-old-mtime`, `watch-ignore-glob-hits-source`, `lossy-wasm-engine-was-off`, `verify-repo-state-before-claiming` |
| V2 | ambiente diverso | i numeri che contano vengono dall'exe vero su documenti veri; un probe isolato non vede heap, driver e cache | `heap-contention-needs-the-real-process`, `bench-the-real-app`, `headless-bench-misses-user-gpu`, `test-the-route-the-document-takes` |
| V3 | test che non può fallire | dati che variano dove il codice decide; fixture dalla porta vera; niente finti scritti a mano; copia l'output prima della chiamata successiva; soglia fuori dal rumore | `stress-data-must-vary-where-it-counts`, `fixtures-must-use-the-real-door`, `fakes-validate-inventions`, `reused-output-buffers-fake-agreement`, `measure-the-noise-floor-first` |
| V4 | lo strumento distorce o filtra | il tracer misura il proprio costo; uno screenshot non è un timer; registra tutto, filtra dopo | `lossy-tracer-distorts-measures`, `screenshot-timing-is-readback`, `instrument-filters-are-assumptions` |
| V5 | la metrica è quella sbagliata | prima di riportare un numero: di quale thread, quale unità, chi produce il frame | `cea78d44` (frame contati sul main, li produceva il worker) |

**Controllo in cphoto:** ogni gate in `tests/` contiene un autocontrollo che inietta il bug e
pretende di vederlo (`test_work_budget.c`, `test_par.c` per costruzione). **Manca:** commit e data
dell'eseguibile scritti in ogni cattura del tracer.

---

## S — Stato e invalidazione

Un derivato resta valido quando non dovrebbe, o un oggetto rinasce, sparisce, resta bloccato.

| # | Regola | Controllo in cphoto |
|---|---|---|
| S1 | L'invalidazione è per convenzione (26 chiamate a `session_invalidate`): ogni percorso incrementale si confronta con il ricalcolo completo | `--verify-canvas` copre solo il canvas. **Manca** il differenziale composizione-cache contro `compose_region` dopo ogni comando |
| S2 | Il fingerprint "è cambiato?" contiene ogni campo che il risultato legge (`change-check-is-its-fingerprint`). `doc_diff` (`engine.c`) confronta `id, visible, blend, opacity, fill_opacity, clipped, ox/oy, kind`, i parametri di un adjustment layer (`adjust_equal`) e `has_mask/mask_enabled` più i tile della maschera, oltre ai tile dei pixel: un campo nuovo letto dalla composizione, o crop e ridimensionamento, vanno aggiunti lì | review; il differenziale di S1 lo renderebbe meccanico |
| S3 | Leggere non crea; una scrittura su un oggetto cancellato non lo resuscita (`create-on-missing-is-a-trap`) | `RULES.md` §5.2, review |
| S4 | Un evento di completamento si azzera **prima** di pubblicare il lavoro; le flag di avvio si impostano su tutti i percorsi (`reset-before-publish`, `startup-gate-needs-a-finally`) | `tests/test_par.c` |
| S5 | Nessun fallback muto: un'integrazione rotta sembrerebbe funzionare (`empty-catch-hides-a-dead-integration`) | `RULES.md` §5.1, review |
| S6 | L'identità è un id stabile, mai la posizione né l'indirizzo di un buffer (`sab-identity-is-lost-across-postmessage`, `41a4a6e4`) | `Layer.id` |
| S7 | Il lavoro in background si scarta se sono cambiati **i suoi** input, non "il documento" (`validate-stale-work-by-inputs`, livelock in `276054ff`) | non ancora applicabile (nessun lavoro asincrono sul documento) |

---

## P — Lavoro sprecato

Poche lezioni, ma la classe su cui sono finite più ore e più trace (lossy-layers, ottobre).

| # | Regola | Controllo in cphoto |
|---|---|---|
| P1 | Invarianti di conteggio per gesto: frame fermo → 0 tile composti e 0 allocazioni; lettura della vista → 0 tile composti; un dab → tile composti ≤ tile coperti dal pennello; dopo un comando ogni tile sporco si compone una volta, e un secondo aggiornamento compone 0 | `tests/test_work_budget.c` |
| P2 | Un derivato costoso (effetti, miniature) si calcola una volta per (layer, revisione, parametri), mai dentro il ciclo per tile; ha un contatore "costruito" ≤ chiavi distinte | arriverà con gli effetti; il contatore nasce con la feature |
| P3 | Contratto di ogni cache: chiave fatta dei suoi input, hit/miss/evizioni contati, capacità ≥ ciò che usa un gesto, evizione per costo di ricostruzione, mai sfrattare ciò che il consumatore legge subito dopo, nessun budget da una grandezza che oscilla (`one-slot-stamp-cache-thrashes`, `evict-by-rebuild-cost`, `hold-what-the-consumer-reads-next`, `derived-budget-restarts-workers`) | `RULES.md` §2.4 per i contatori; il resto in review |
| P4 | Niente strutture pesanti create per una sola operazione; buffer per worker riusati (`heap-contention-needs-the-real-process`) | `tools/check.c` (allocazioni solo via `pc_alloc`) + P1 |
| P5 | I conteggi per gesto vanno in un bench con baseline che può solo scendere; i tempi come p50/p95 su 5 ripetizioni | `--bench` + `tools/bench-baseline.txt`, applicati da `tests/test_bench.c` |

Non prevengono niente: aggiungere una cache (rende economico il sintomo), spostare il lavoro su un
worker (cambia solo chi paga), una soglia di tempo scelta a intuito.

---

## N — Precisione e geometria dei pixel

| # | Regola | Lezioni |
|---|---|---|
| N1 | Premoltiplicato e dritto non si mescolano: clamp prima di dividere per alfa, alfa 0 → colore 0 | `bitmaprenderer-keeps-canvas-size` (NaN → anelli neri) |
| N2 | A valle di una soglia una differenza minima diventa visibile: conta i pixel che passano dall'altra parte | `thresholds-amplify-precision` (4e-4 → 130/255) |
| N3 | Distanze sub-pixel e campionamento: il pixel più vicino non è il bordo più vicino; i campioni per segmento crescono con la lunghezza | `nearest-pixel-is-not-nearest-edge`, `fixed-samples-miss-long-segments` |
| N4 | Ogni coordinata dichiara il suo spazio (documento, schermo, tile, testo del motore) e la sua origine | `relative-coordinate-needs-its-origin`, `engine-text-is-not-your-text`, `abe6508e` |

**Controllo:** confronto meccanico con PhotoCraft Rust (formule) e Photoshop (comportamento), con
tolleranza misurata sul rumore (`RULES.md` §6). **Manca.**

---

## E — Piattaforma e toolchain

Si ripete anche quando la lezione è scritta: va reso meccanico.

- File di testo solo con Edit/Write o strumenti che rispettano `.gitattributes`: niente `Set-Content`,
  niente `open(p, "w")` di Python, niente heredoc bash con backslash; dopo `sed -i` su un `.bat`,
  controlla il CRLF (14/11: `sed` lo aveva tolto).
- I comandi dati all'utente sono PowerShell 5.1 (niente `&&`) o un `.bat`.
- Dati grandi e scratch su `E:`; C: è pieno.
- L'exe si avvia con `Start-Process`; prima di una build pesante l'app va chiusa se occupa molta memoria.
- git: identità noreply configurata; niente stash nei worktree.

**Controllo:** `.gitattributes`, `tools/check.c`. Il resto è memoria, quindi debole.

---

## X — Regressione introdotta dal fix

| # | Regola | Episodio |
|---|---|---|
| X1 | Un fix, una misura: stesso input, stessa build di base, stesse opzioni prima e dopo; un confronto fra misure non omogenee si rifiuta | `cea78d44` ("peggio di prima") |
| X2 | Accendere un percorso dormiente è una feature nuova da verificare, non un'ottimizzazione | `9fa36432` (motore GPU acceso → bug preesistenti) |
| X3 | Restringere un'invalidazione fa emergere i bug che il ricalcolo completo riparava per caso → S1 | `full-invalidation-is-an-accidental-repair` |
| X4 | Non si committano funzioni rotte perché l'app "sembra più veloce" | `cea78d44` |

---

## Comportamento

Photoshop è il riferimento per comportamento e tempi: si misura prima Photoshop, poi cphoto
(`photoshop-is-the-reference`). Le regole di comportamento decise valgono per tutti gli editor
(`locked-layer-is-invisible-to-tools`).

---

## Soglie

Le soglie non si scelgono a intuito:
1. **rumore:** stessa misura 5 volte; la soglia sta fuori da max − min;
2. **riferimento:** lo stesso gesto in Photoshop; obiettivo "non peggio di Photoshop + rumore";
3. **cricchetto:** il valore attuale diventa il tetto e può solo scendere (come `check-baseline.txt`);
4. **i conteggi strutturali non si tarano:** "un tile sporco, una composizione" vale o non vale.

---

## Come si aggiorna questo file

- Una lezione nuova in memoria che non cade in nessuna classe apre una classe nuova qui.
- Ogni regola punta al suo controllo. Una regola senza controllo resta segnata **manca**; scriverne il
  controllo vale più che aggiungere regole.
- Nessun numero senza file, sessione o lezione da cui viene.
- Lunghezza massima: 200 righe. Se cresce, si comprime; non si apre un secondo documento.
