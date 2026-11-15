# cphoto: panoramica e differenze rispetto a PhotoCraft

**Rilevazione:** 15 novembre 2026. Il confronto usa il codice presente in questo repository e il
checkout PhotoCraft disponibile localmente (workspace Rust versione 0.20.1). Descrive capacità
visibili nel codice e nella documentazione; non è una misura di parità con Photoshop né una
valutazione della qualità di ogni funzione.

## In breve

cphoto è un editor desktop di immagini nativo, scritto in C17 per Windows. Ha un modello a livelli,
un motore di composizione CPU, strumenti di pittura e selezione, regolazioni, filtri, testo, forme,
trasformazioni e lettura di documenti PSD/PSB. Non è più soltanto il port iniziale suggerito dalla
vecchia sezione “Not ported yet” del README: diverse funzioni elencate lì sono state implementate.

PhotoCraft è un progetto più ampio: oltre all’app desktop, offre strumenti CLI e di automazione,
build web, compositor GPU, gestione colore ICC, sviluppo RAW e un insieme più esteso di formati e
funzioni. Anche PhotoCraft è in alpha e documenta lacune proprie; il confronto non implica che ogni
sua funzione abbia già parità con Photoshop.

## Panoramica di cphoto

| Area | Stato in cphoto |
|---|---|
| **Applicazione** | Editor grafico Win32 con interfaccia e pannelli propri, canvas, menu, cronologia e gestione dei documenti. L’integrazione con Windows e GDI/GDI+ è specifica della piattaforma. |
| **Modello e motore** | Documenti a livelli raster, gruppi e livelli di regolazione; tile raster sparsi e copy-on-write; composizione CPU, undo/redo e comandi con identificatori stabili. |
| **Immagine e colore** | I tipi del modello includono RGB, grigio, CMYK, Lab e altri modi, campioni U8/U16/F32 e modalità di fusione. Questo descrive il modello interno, non garantisce che ogni formato o comando supporti ogni combinazione. |
| **Strumenti** | Spostamento, selezioni rettangolari/ellittiche e lasso, ritaglio, pennello, matita, gomma, gradiente, secchiello, contagocce, mano e zoom; include anche strumenti di ritocco, liquify, testo, forme e tracciati. |
| **Modifica** | Maschere, livelli di regolazione e riempimento, stili livello, trasformazioni, filtri e cronologia. Il catalogo delle regolazioni include, tra le altre, Curve, Channel Mixer, Selective Color, Gradient Map, Color Lookup ed Equalize. |
| **File** | Apre immagini PNG, JPEG, BMP, GIF e TIFF; salva immagini appiattite PNG/JPEG. `.pcc` è il formato nativo a livelli. Legge PSD/PSB; la scrittura PSD/PSB è condizionata alla variabile `CPHOTO_PSD_SAVE`. |
| **Misurazione** | Tracer integrato, HUD, catture Perfetto, verifica ridisegno del canvas e benchmark headless `--bench`, con test e baseline del repository. |

### Funzioni implementate ma non attive per impostazione predefinita

La presenza di codice non significa che la funzione sia esposta nel normale avvio. In particolare,
il codice condiziona l’accesso ad alcune aree a variabili d’ambiente:

| Funzione | Flag rilevato |
|---|---|
| Filtri estesi e relativi dialoghi | `CPHOTO_FILTERS_EX` |
| Smart Object e Smart Filter | `CPHOTO_SMART_OBJECTS` |
| Strumenti/comandi di testo | `CPHOTO_TYPE_TOOL` |
| Strumenti/comandi forma | `CPHOTO_SHAPES_TOOL` |
| Salvataggio PSD/PSB | `CPHOTO_PSD_SAVE` |

Questi flag sono una distinzione operativa rilevante: le funzioni non vanno conteggiate come
disponibili nella configurazione standard senza verificare come l’eseguibile venga avviato.

## Cosa manca rispetto a PhotoCraft

| Area | PhotoCraft | Differenza / lacuna di cphoto |
|---|---|---|
| **Piattaforme** | App desktop per Windows, macOS, Linux e FreeBSD; build web tramite WebAssembly. | cphoto è un’app Windows basata su Win32/GDI+. Non risultano port desktop per gli altri sistemi né una build browser. |
| **Composizione GPU** | Compositor wgpu per Metal, Vulkan, DirectX 12 e WebGPU, affiancato da un compositor CPU di riferimento. | Il compositor di cphoto è CPU; non c’è un percorso GPU equivalente. |
| **Formati e scambio** | Oltre a PSD/PSB e immagini comuni, PhotoCraft documenta TIFF a livelli, PDN3, OpenRaster, XCF, KRA, SVG, numerosi formati raster e RAW, HEIC in lettura e `.pcraft`. | cphoto gestisce un insieme più ristretto. Mancano almeno i formati di progetto OpenRaster, XCF, KRA, PDN e `.pcraft`, TIFF a livelli, SVG come contenuto vettoriale interoperabile, RAW/DNG e altri formati elencati da PhotoCraft. `.pcc` è un formato distinto e non sostituisce la compatibilità con questi formati. |
| **PSD/PSB** | Supporto PSD/PSB più ampio, con test di rendering su corpus documentati da PhotoCraft. | cphoto importa PSD/PSB ma segnala quando effetti o livelli di regolazione non sono calcolati. L’esportazione è disattivata salvo `CPHOTO_PSD_SAVE`; non emerge qui una verifica differenziale di compatibilità/rendering paragonabile a quella dichiarata da PhotoCraft. |
| **Gestione del colore** | Gestione ICC: profili incorporati, assegnazione e conversione, intenti di rendering, soft proof e avviso fuori gamma. | cphoto ha tipi colore e profondità nel modello, ma non un flusso ICC equivalente né le funzioni di soft proofing e gamut warning documentate da PhotoCraft. |
| **RAW** | PhotoCraft include sviluppo RAW con supporto documentato per DNG e diversi formati di fotocamera. | cphoto non include un decoder/sviluppatore RAW né il relativo flusso di sviluppo. |
| **Selezione e ritocco** | Oltre agli strumenti base, PhotoCraft documenta Quick/Object Selection, Select and Mask e un insieme più ampio di strumenti di selezione e ritocco. | In cphoto il catalogo degli strumenti comprende bacchetta magica e lasso magnetico, ma non emerge un flusso equivalente di selezione assistita e rifinitura; anche il set di strumenti di ritocco è più limitato. |
| **Pittura e tipografia** | Motore pennello con dinamiche, scattering, texture, mixer brush, tilt/rotation e preset; controlli tipografici Character/Paragraph estesi. | cphoto supporta pressione e strumenti di pittura, ma il modello testo e i controlli presenti sono più semplici; non è documentata una parità con l’insieme di dinamiche del pennello o con la tipografia di PhotoCraft. |
| **Automazione** | CLI headless, batch, azioni, canale di controllo JSON e server MCP condividono il registro di comandi dell’app. | cphoto ha comandi identificati stabilmente e modalità `--bench`, ma non un’interfaccia generale per pilotare l’editor, CLI di editing, batch, azioni registrabili o server MCP. Il benchmark non equivale a un’API di automazione. |
| **Plugin ed ecosistema** | PhotoCraft include crate e interfacce dedicate a plugin e automazione. | Non risultano in cphoto API o sistema di plugin equivalenti. |
| **Profondità e ampiezza delle funzioni** | PhotoCraft documenta più strumenti, varianti di filtri, workflow di esportazione e controlli dell’interfaccia. | cphoto ha già un nucleo consistente, ma non copre l’intero catalogo: per esempio, la selezione avanzata, alcune famiglie di filtri/strumenti e i workflow di esportazione restano da ampliare o verificare. Alcune funzioni già implementate sono inoltre opzionali tramite flag. |

### Cosa non va contato come lacuna assoluta

- cphoto possiede già livelli di testo e forma, tracciati, trasformazioni, stili livello, regolazioni e
  Smart Filter; testo, forme, filtri estesi e Smart Object hanno però flag di attivazione.
- Il modello colore enumera più modi e profondità. La lacuna evidenziata sopra riguarda il flusso
  completo di profili ICC e proofing, non l’assenza di qualunque supporto a colore o profondità.
- La lettura PSD/PSB è presente: il divario è nella copertura dei contenuti, nella gestione dei
  componenti non calcolati, nell’esportazione opt-in e nelle prove di compatibilità documentate.
- Tracer, benchmark e gate di misurazione di cphoto sono funzionalità reali del progetto; non
  sostituiscono però piattaforme, formati o API mancanti.

## Priorità suggerite per ridurre il divario

1. **Rendere esplicito il profilo di prodotto:** documentare quali flag abilitare e quali funzioni
   sono supportate nell’eseguibile standard.
2. **Interoperabilità:** stabilizzare l’export PSD/PSB e aggiungere test differenziali/corpus per
   contenuti preservati, livelli non supportati e rendering; poi valutare i formati di scambio più
   utili.
3. **Fotografia e colore:** definire una strategia ICC coerente e decidere se integrare sviluppo
   RAW, con test end-to-end su file reali.
4. **Automazione e distribuzione:** esporre comandi sicuri e riproducibili oltre il benchmark;
   valutare in seguito portabilità e accelerazione GPU.
5. **Ampiezza degli strumenti:** colmare le lacune di selezione, ritocco, pennello, tipografia e
   filtri in base ai workflow prioritari.

L’ordine è una proposta, non una roadmap approvata. Ogni estensione dovrebbe mantenere i livelli,
i limiti dimensionali e i gate di verifica descritti in [RULES.md](./RULES.md), e tenere conto delle
classi di errore in [LEZIONI.md](./LEZIONI.md).

Un approfondimento separato riassume anche cosa si può ricavare dall’analisi locale di Photoshop
con Ghidra e cosa è già stato applicato in cphoto: [PHOTOSHOP-GHIDRA.md](./PHOTOSHOP-GHIDRA.md).

## Fonti nel codice

- Architettura e requisiti di cphoto: [README.md](../README.md), [RULES.md](./RULES.md).
- Modello e strumenti: [engine.h](../src/engine.h), [doc.h](../src/doc.h), [adjust.h](../src/adjust.h),
  [filters.h](../src/filters.h).
- Formati e import PSD: [io.h](../src/io.h), [psd.h](../src/psd.h), [main.c](../src/main.c).
- Funzioni condizionate: [engine_cmds.c](../src/engine_cmds.c), [app_smart.c](../src/app_smart.c),
  [engine_smart.c](../src/engine_smart.c).
- Capacità dichiarate e crate del progetto di confronto: [PhotoCraft README](https://github.com/storytold/photocraft/blob/main/README.md),
  [PhotoCraft Cargo.toml](https://github.com/storytold/photocraft/blob/main/Cargo.toml).
