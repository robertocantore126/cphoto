# Cosa ricaviamo dall'analisi di Photoshop con Ghidra

**Rilevazione:** 15 novembre 2026. Questa nota riassume gli appunti locali in `E:\rea-shop` e li
confronta con il codice attuale di cphoto. È una lettura architetturale e una lista di verifiche
proposte, non una specifica di Photoshop né una trascrizione del suo codice.

## Sintesi

La conclusione pratica non è "riscrivere cphoto come Photoshop". Le analisi confermano scelte che
cphoto ha già fatto — tile come unità di lavoro, spill su disco, livelli di cache, separazione fra
parametri e calcolo dei filtri, trattamento distinto di PSD e PSB — e suggeriscono come renderle più
misurabili e robuste.

Le opportunità concrete, in ordine, sono:

1. completare le misure e i test end-to-end su memoria, scratch e riapertura di documenti grandi;
2. usare file PSD/PSB prodotti da Photoshop come corpus di interoperabilità, controllando sia i
   pixel sia la struttura;
3. mantenere un motore CPU di riferimento e considerare un backend GPU solo se le misure
   identificano un collo di bottiglia che ne giustifica il costo;
4. organizzare filtri e regolazioni per dati, comportamento e test dichiarati, senza dipendere da
   dettagli interni non necessari.

## Dove sono gli appunti

I report principali sono:

- `E:\rea-shop\ENGINE-ANALYSIS.md`: architettura generale, documento, tile, memoria, cronologia,
  threading, rendering e formati;
- `E:\rea-shop\SCRATCH-ANALYSIS.md`: cache di tile, livelli a risoluzione ridotta e scratch;
- `E:\rea-shop\FILTERS-ANALYSIS.md`: confine fra orchestrazione/UI dei filtri e kernel, tiling e
  percorsi CPU/GPU;
- `E:\rea-shop\PSB-ANALYSIS.md`: confronto sperimentale fra file PSD e PSB creati dalla stessa
  installazione.

Sono appunti di una singola versione e configurazione di Photoshop. Parte dell'evidenza è stata
misurata su file o durante l'esecuzione; altra parte deriva da stringhe, RTTI e analisi statica del
binario. Le deduzioni non vanno confuse con garanzie dell'API o della specifica pubblica.

## Risultati e applicabilità

### 1. Tile, cache e grandi documenti — già in larga parte applicato

L'analisi descrive un engine che suddivide il lavoro in tile, usa cache a più livelli per le viste
ridotte e trasferisce tile freddi su scratch quando la memoria è sotto pressione. Il dettaglio
importante non è una dimensione fissa del tile: la granularità dipende dal percorso e dal contesto.

cphoto ha già tile sparsi, una piramide di composizione, contabilità della memoria e spill
configurabile con compressione in memoria e su disco (`src/spill.c`, `src/compose.c`,
`src/trace/`). Questa è quindi soprattutto una **conferma**, non una feature da ripartire da zero.

**Da applicare ancora, partendo da ciò che c'è già:**

- correlare nel tracer tempo e byte delle singole letture/scritture scratch con eviction/reload,
  attese e memoria residente durante lo stesso gesto;
- misurare il comportamento con cache fredda e calda e con livelli/tile eterogenei, non solo su
  documenti uniformi;
- estendere `tests/test_spill.c` dove manca copertura per cancellazione, errori di I/O e spazio
  esaurito, oltre alla parità dei pixel prima e dopo spill/reload/undo;
- evitare di copiare soglie, percentuali o dimensioni osservate su quella macchina: usare i budget
  e i benchmark di cphoto.

`SpillStats`, l'HUD e i contatori di eviction/reload/wait esistono già; anche la scansione in
background ha una zona `spill.sweep`. Il punto incrementale è misurare separatamente latenza e
byte di read/write scratch e farli comparire nei trace e nei gate, non ricostruire la telemetria di
base.

### 2. PSD e PSB — convertire le osservazioni in casi di test

Il confronto fra PSD e PSB mostra che il contenitore resta concettualmente lo stesso, ma alcuni
campi di lunghezza e i conteggi delle righe RLE cambiano ampiezza. È esattamente il tipo di
differenza che deve essere esplicita nel parser e nello scrittore, non gestita con supposizioni sul
formato.

cphoto ha già rami specifici PSB per lunghezze e conteggi RLE, scrittura a bande e un gate opzionale
su un documento PSB reale (`src/psd_load.c`, `src/psd_save.c`, `tests/test_psb.c`). L'analisi
supporta quindi soprattutto il rafforzamento della verifica:

- costruire fixture piccole ma mirate alla larghezza dei campi, ai conteggi RLE e alle lunghezze
  estese, compresi casi al limite;
- confrontare il composito importato con una copia appiattita da Photoshop, non soltanto con il
  composito incorporato nel file sorgente;
- salvare da cphoto e riaprire in Photoshop, poi riaprire il risultato in cphoto; controllare pixel,
  livelli, maschere, effetti, canali e avvisi per le parti non supportate;
- mantenere il gate sui documenti grandi opt-in, ma avere fixture piccole riproducibili sempre nei
  test standard.

Non dedurre che cphoto supporti ogni chiave PSB o ogni contenuto solo perché gestisce i campi
principali del formato.

### 3. Filtri: separare contratto e implementazione

Gli appunti distinguono il livello che presenta e serializza i parametri dal modulo che esegue il
kernel sui pixel. Segnalano inoltre che un filtro può lavorare per tile con un bordo di supporto
(halo) e che alcune operazioni non si prestano a una semplice esecuzione locale.

cphoto possiede già parametri distinti, funzioni per i default, il calcolo dell'halo e
l'indicazione di filtri che richiedono l'immagine completa (`src/filters.h`, `src/filters_ex.c`).
L'applicazione utile è rendere uniforme il contratto di ogni filtro:

- parametri/default, profondità e modi colore supportati;
- halo, requisiti di immagine intera e gestione dei bordi;
- determinismo/seed e comportamento con selezione e alpha;
- test di riferimento su bordi tile, valori estremi e dati non uniformi.

Un catalogo comune può alimentare UI, comandi, persistenza e test; va prima verificato che il
catalogo attuale non fornisca già questi metadati. Non serve replicare il sistema di plugin di
Photoshop per ottenere questo beneficio.

### 4. GPU — direzione futura, non priorità automatica

Gli appunti sui filtri trovano percorsi GPU soltanto per alcune famiglie; descrivono anche fallback
CPU runtime e decisioni granulari quando il costo di trasferimento supera il calcolo. Non dimostrano
che accelerare tutto con la GPU sia conveniente, né che quelle soglie si trasferiscano a cphoto.

cphoto oggi ha una composizione CPU. Se una misura reale mostra che questa limita la risposta
interattiva, un eventuale backend dovrebbe nascere con:

- CPU come oracle e fallback sempre disponibile;
- confronto differenziale pixel-per-pixel o con tolleranza misurata;
- gestione esplicita di dispositivo assente, errore di shader/allocazione e annullamento;
- misure separate di upload, kernel, readback e presentazione; fallback deciso con dati e non a
  priori.

Prima di questo lavoro, il tracer di cphoto deve mostrare che il costo è davvero nel calcolo
accelerabile, anziché nei pannelli, nelle miniature, nell'I/O o nella presentazione.

### 5. Selezione assistita e modelli AI — usare soltanto fonti autorizzate

Gli appunti menzionano pipeline di segmentazione e raffinamento della maschera. Per cphoto si può
ricavare un requisito di prodotto verificabile: una selezione automatica utile richiede anche
rifinitura, bordi/trasparenze, annullabilità e test su immagini diverse, non solo una maschera
iniziale.

Non applicare chiavi, pesi, modelli estratti o codice decompilato di Photoshop. Questi materiali
non sono necessari per progettare l'interazione. Se si decide di aggiungere selezione assistita,
usare un modello sviluppato internamente o con licenza compatibile, documentarne la provenienza e
misurarlo su un corpus autorizzato.

## Piano pratico

| Priorità | Azione in cphoto | Criterio di completamento |
|---|---|---|
| **P0** | Completare la copertura spill e misurare read/write scratch nel tracer. | Oltre ai contatori già presenti, il trace espone tempi e byte I/O; i test confrontano output in RAM e dopo spill/reload/undo e verificano i percorsi di errore pertinenti. |
| **P1** | Ampliare il corpus PSD/PSB piccolo con file reali e casi mirati alle differenze di versione. | Import, salvataggio e riapertura preservano pixel e struttura nei limiti dichiarati; il composito oracle è indipendente quando possibile. |
| **P2** | Uniformare i contratti e i test dei filtri. | Ogni filtro dichiara default, halo/bordi, requisiti, supporto e test di riferimento; nessuna regressione ai bordi dei tile. |
| **P3** | Valutare GPU solo dopo un profilo end-to-end che identifichi il calcolo come collo di bottiglia. | Prototipo opzionale, CPU oracle, fallback verificato e benchmark ripetibile mostrano un vantaggio netto sull'app reale. |
| **Separato** | Valutare selezione automatica solo con modelli e dati utilizzabili legalmente. | Provenienza/licenza controllate e test qualitativi ripetibili; nessun asset proprietario importato. |

P0 e P1 si integrano con i gate e le regole già definiti in [RULES.md](./RULES.md) e
[LEZIONI.md](./LEZIONI.md). In particolare, i confronti vanno eseguiti sull'eseguibile appena
compilato, su dati che variano nei punti decisionali e con almeno le ripetizioni richieste dalle
regole di misura.

## Fonti locali e fonti cphoto

Analisi di riferimento: `E:\rea-shop\ENGINE-ANALYSIS.md`,
`E:\rea-shop\SCRATCH-ANALYSIS.md`, `E:\rea-shop\FILTERS-ANALYSIS.md`,
`E:\rea-shop\PSB-ANALYSIS.md`.

Implementazioni e gate correlati: [spill.h](../src/spill.h), [filters.h](../src/filters.h),
[psd.h](../src/psd.h), [psd_save.c](../src/psd_save.c), [test_psb.c](../tests/test_psb.c),
[ENGINE-LARGE-DOCS.md](./ENGINE-LARGE-DOCS.md).
