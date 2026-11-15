# cphoto — piano GUI 1:1 con PhotoCraft (per DeepSeek)

2026-11-15 · fonte: https://claude.ai/artifact/WoB7gDe5acjSfNfgHfrXsT (questo file è una copia; la versione viva è il doc)

## Obiettivo e regole

Costruire in cphoto la GUI di PhotoCraft Pro uguale 1:1: stessi menu, sottomenu, strumenti, flyout, barre delle opzioni, pannelli e dialoghi, nello stesso ordine e con le stesse etichette e scorciatoie. Tutto ciò che non ha ancora una funzione si vede ma è **disabilitato**: grigio, non cliccabile, non trascinabile, senza effetti. Quando una funzione arriva, si accende da sola.

PhotoCraft fa già così: `crates/ui-egui/src/menu_catalog.rs` contiene l'albero completo dei menu di Photoshop (~800 voci) e una voce è abilitata solo se il suo comando esiste (`is_live` in `menus/items.rs`). Il lavoro è portare questo modello in C, non inventarne uno.

**Riferimento.** Il clone di PhotoCraft è in `Documents/XuanZhi9/photocraft` (main 2be1d6e19); la GUI è in `crates/ui-egui/src`. Le dimensioni, i colori e i token del tema sono quelli già portati in `src/ui.c` (`tokens_for`); misure nuove si leggono dai file Rust indicati, mai a occhio.

**Divisione del lavoro con Gemini.** Gemini lavora in parallelo sulle funzioni (piano: https://claude.ai/artifact/KvqDbsUKmKe6Tp8PNApVSZ, copia in `docs/handoff/GEMINI-PLAN-2026-11-15.md`). DeepSeek possiede il **guscio**: layout, albero dei menu, toolbox, barre delle opzioni, pannelli, dialoghi vuoti e il meccanismo di disabilitazione. Gemini non ridisegna la GUI: per accendere una voce registra un comando o compila il gestore di un dialogo già presente. Per non toccare gli stessi file:

- DeepSeek lavora sul branch `feat/gui-shell` partendo da `main` dopo il merge di `feat/psd-layer-effects`.
- DeepSeek tocca `src/ui.*`, `src/app*.c`, i nuovi `src/gui_*.c` e `src/menu_catalog.c`. Non tocca `engine*.c`, `ops.c`, `paint.c`, `compose.c`, `psd*.c`, `io.c`, `raster.c`.
- Gemini fa prima le parti di motore e strumenti; le voci UX/IN del suo piano che disegnano interfaccia aspettano il merge di `feat/gui-shell`.

**Regole.**

- Solo codice. Niente test, benchmark o misure: le verifiche le facciamo Rob e Claude dopo.
- Deve compilare: `cmd /c "<percorso assoluto>\build.bat"`, e `build.bat test` deve continuare a compilare. Rispettare `docs/RULES.md`: 800 righe per file, 120 per funzione. `app.c` è già a 1434 righe: non cresce, anzi va svuotato nei nuovi file.
- Etichette in inglese come PhotoCraft e Photoshop; scorciatoie con `Ctrl` al posto di `Cmd` e `Alt` al posto di `Opt`.
- Nessuna funzione finta: un controllo disabilitato non deve fare nulla, nemmeno a metà.
- Alla fine un rapporto breve in `docs/handoff/DEEPSEEK-GUI-REPORT-<data>.md`: cosa è fatto, dove, cosa manca.

## Stato attuale

Il guscio di cphoto ha già l'aspetto di PhotoCraft Pro (temi, icone, slider, numeri trascinabili), ma ne mostra circa un decimo: 9 menu piatti con ~70 voci contro ~800 voci con sottomenu, 13 strumenti senza flyout contro 69 in 20 gruppi, 4 pannelli contro 7 gruppi con 18 schede.

| Parte | cphoto oggi (`src/app.c`, `src/ui.c`) | PhotoCraft (`crates/ui-egui/src`) |
| --- | --- | --- |
| Menu | Tabella `MENUS[]` piatta, nessun sottomenu; un id sconosciuto risulta **abilitato** (`menu_enabled` restituisce `true`) | `menu_catalog.rs`: File 71, Edit 94, Image 77, Layer 204, Type 84, Select 32, Filter 79, View 92, Window 71 voci, con sottomenu; abilitate solo se `is_live` |
| Toolbox | Due colonne fisse, 13 strumenti, nessun flyout | `panels/toolbar.rs`: 20 gruppi con flyout, colonna singola o doppia |
| Barra delle opzioni | Una funzione `draw_options_bar` per tutti | `panels/options_bar.rs` + un file per strumento in `tools/` |
| Pannelli | Color, Properties/Adjustments, History, Layers; striscia di icone | `panels/dock.rs`: 7 gruppi, 18 schede (`PANELS` in `panel_docking.rs`), dettagli nella sezione Pannelli |
| Dialoghi | New, filtro generico, Layer Style (non committato) | 111 file in `dialogs/` |
| Barra di stato | Zoom, modo, dimensioni, livelli, X/Y | `panels/status_bar.rs` |
| Widget disabilitati | Solo `ui_icon_button` e `ui_text_button` hanno `enabled`; slider, numeri, checkbox, dropdown e campi di testo no | Ogni widget rispetta `ui.add_enabled` |
| Icone | 184 SVG in `assets/icons` | Le stesse 184 in `assets/icons`: non serve copiarne altre |

## Meccanismo degli stub

Una sola regola decide se qualcosa è vivo: **esiste il comando con quell'id**. Niente flag a mano sparsi nel codice; quando Gemini registra un comando, la voce di menu, il pulsante e la scorciatoia si accendono insieme.

1. **Liveness.** Aggiungere `bool cmd_live(const char *id)` in `src/gui_live.c`: vero se `cmd_find(id)` trova un comando, o se l'id è in una tabella `APP_COMMANDS[]` dei comandi gestiti da `app_command` (oggi `view.*`, `window.*`, `filter.*`, `file.exit`, `help.about`, `layer.style.blending`). `menu_enabled` diventa `cmd_live(id) && <predicato enabled attuale>`. Un id sconosciuto è **spento**, non acceso come oggi.
2. **Id uguali a PhotoCraft.** Le voci usano gli id di `menu_catalog.rs`. Dove cphoto usa un id diverso (per esempio `file.export` contro `file.export.exportAs`, gli `image.adjustments.*`, i `filter.*`), aggiungere una tabella `CMD_ALIASES[] = { {vecchio, nuovo} }` in `gui_live.c` e farla usare a `cmd_find`, così gli script di `--bench` e i test con i vecchi id continuano a funzionare.
3. **Disabilitazione nei widget.** In `src/ui.c` aggiungere `void ui_disabled_push(Ui *u, bool off)` e `ui_disabled_pop(Ui *u)` (una pila di profondità 8). Finché è attiva: `ui_hover` restituisce `false`, nessun click, trascinamento, rotella, focus o tasto arriva al widget, e ogni widget disegna testo e bordi con il token `text_faint` del tema (già in `tokens_for`, uguale a quello di `crates/ui-egui/src/theme.rs`), icone comprese. Vale per **tutti**: `ui_number`, `ui_slider`, `ui_checkbox`, `ui_dropdown`, `ui_text_field`, `ui_tab`, `ui_icon_button`, `ui_text_button`, le voci dei popup. I widget non cambiano firma.
4. **Tooltip.** Un controllo spento mostra comunque il suo tooltip (nome e scorciatoia), così la GUI resta leggibile; nella barra di stato aggiungere «(not available yet)».
5. **Strumenti.** La tabella degli strumenti ha tutti i 69 di PhotoCraft; uno strumento è vivo se è uno dei `TOOL_*` del motore. Uno strumento spento si vede nel flyout in grigio, non si può scegliere, e Shift+lettera salta gli spenti quando cicla il gruppo.
6. **Modalità anteprima.** Con `CPHOTO_GUI_PREVIEW=1` ogni voce e ogni strumento spento apre comunque il suo guscio (dialogo, barra delle opzioni) in sola lettura, con OK disabilitato: serve a Rob per confrontare il layout con PhotoCraft. Senza la variabile, il comportamento è quello normale.

**Come Gemini accende una voce:** aggiunge un `Command` con l'id del catalogo in `COMMANDS[]` (o un ramo in `app_command` + una riga in `APP_COMMANDS[]`), e se la voce apre un dialogo, ne compila il gestore OK nel file `gui_dlg_*.c` già pronto. Nessun altro file della GUI cambia.

## Menu

La barra diventa File, Edit, Image, Layer, Type, Select, Filter, View, Window, Help, con l'albero di `menu_catalog.rs` copiato tale e quale: ~800 voci, 56 sottomenu, alcuni a tre livelli (40 voci, per esempio Layer › New Adjustment Layer o Filter › Blur Gallery).

1. **Generare la tabella, non ricopiarla a mano.** Scrivere `tools/gen_menu_catalog.py` che legge `photocraft/crates/ui-egui/src/menu_catalog.rs` e scrive `src/menu_catalog.c` con righe `{ "File", "Export", NULL, "Export As...", "Ctrl+Alt+Shift+W", "file.export.exportAs" }`. Convertire `Cmd` in `Ctrl`, `Opt`/`Option` in `Alt`, `…` in `...` (il font di cphoto) e mantenere i separatori `---`. Eseguirlo con `python -I`, aprendo i file con `encoding="utf-8", newline=""`. Il file generato si committa; lo script resta per rigenerarlo.
2. **Voci in più.** Le voci che PhotoCraft aggiunge fuori catalogo (`UI_COMMANDS` e `PLACE_AFTER` in `menus/items.rs`, il menu Help in `menus/bar.rs`) vanno in una seconda tabella `MENU_EXTRA[]` scritta a mano, con lo stesso formato. Le voci di cphoto che oggi non sono nel catalogo (temi Pro Dark / Medium Gray in Window, Layer Style › Blending Options) restano, nel punto in cui PhotoCraft mette le sue.
3. **Sottomenu.** Il popup di `ui.c` oggi è uno solo. Portarlo a una pila di 3 livelli: un sottomenu si apre a destra della voce all'hover o con freccia destra / Invio, e resta aperto mentre il mouse va in diagonale verso di lui (la "mira" di `menus/menu_nav.rs`, da portare); si chiude con freccia sinistra o Esc; se non c'è spazio a destra si apre a sinistra; la freccia ▸ a destra della voce. Un sottomenu le cui voci sono tutte spente, a qualsiasi profondità, è spento anche lui (`submenu_enabled` in `menus/render.rs`) ma si può aprire con `CPHOTO_GUI_PREVIEW=1`.
4. **Tastiera.** Alt apre la barra, frecce per muoversi, Invio esegue, Esc chiude; le voci spente si saltano. Le scorciatoie mostrate sono quelle del catalogo; una scorciatoia di una voce spenta non fa nulla.
5. **Spunte e radio.** Le voci con stato (Window › pannelli, View › Show › …, View › Snap, Image › Mode) usano `menu_checked`, esteso con gli id del catalogo.
6. **Ricerca nei menu** (sotto Help in PhotoCraft): come ultima cosa; porta `menus/search.rs`.

File: `src/menu_catalog.c` (generato), `src/gui_menu.c` (barra, popup a pila, tastiera; esce da `app.c`), `src/gui_live.c`, `tools/gen_menu_catalog.py`. In `app.c` resta solo la chiamata a `gui_menu_bar(a)`.

## Toolbox e barra delle opzioni

La toolbox prende i 20 gruppi di `TOOL_SECTIONS` in `panels/toolbar.rs`, ognuno uno slot con flyout che mostra l'ultimo strumento usato del gruppo; i 56 strumenti che cphoto non ha si vedono nei flyout ma sono spenti.

**Gruppi, in ordine** (da `toolbar.rs`): Move/Artboard · Marquee ×4 · Lasso/Polygonal/Magnetic · Object Selection/Quick Selection/Magic Wand · Crop/Perspective Crop/Slice/Slice Select · Frame · Eyedropper/Color Sampler/Ruler/Note/Count · Spot Healing/Remove/Healing/Patch/Content-Aware Move/Red Eye · Brush/Pencil/Color Replacement/Mixer Brush · Clone/Pattern Stamp · History/Art History Brush · Eraser/Background/Magic Eraser · Gradient/Paint Bucket · Blur/Sharpen/Smudge · Dodge/Burn/Sponge · Pen ×6 · Type ×4 · Path/Direct Selection · Shapes ×7 · Hand/Rotate View, Zoom.

1. **Tabella degli strumenti.** In `src/gui_tools.c` una tabella con tutti i 69: nome, icona (i nomi di `icons.rs`, già in `assets/icons`), lettera, gruppo, e il `Tool` del motore o `-1` se non esiste. Spento = `-1`. Il motore non cambia: l'enum `Tool` resta quello di oggi.
2. **Slot e flyout.** Click sceglie lo strumento mostrato; Alt-click passa al successivo del gruppo saltando gli spenti; tasto destro, pressione lunga o trascinamento fuori dal pulsante aprono il flyout a lato, verso la tela; il triangolino nell'angolo in basso del pulsante segnala il gruppo. Nel flyout ogni riga ha icona, nome, lettera; le righe spente sono grigie e non cliccabili. Doppio click su Hand = adatta, su Zoom = 100%.
3. **Una o due colonne**, con il pulsante a chevron in testa come in PhotoCraft; i colori primo piano/sfondo restano sotto gli strumenti, la colonna scorre se non ci sta; il pulsante "…" in fondo con il menu Edit Toolbar (spento).
4. **Lettere.** Shift+lettera cicla il gruppo nell'ordine dei flyout, saltando gli spenti; la lettera di uno strumento spento non fa nulla. Le lettere passano da `WM_CHAR` (tastiera italiana).
5. **Barra delle opzioni per strumento.** Una funzione per strumento in `src/gui_opts_*.c`, come i file di `tools/` in PhotoCraft (`options_bar.rs` fa la scelta). Ogni barra si costruisce completa con gli stessi controlli, nello stesso ordine, e le opzioni che il motore non ha vanno dentro `ui_disabled_push`. Ordine: Move (Auto-Select, Show Transform Controls, allinea/distribuisci), Marquee e Lasso (modo nuova/aggiungi/sottrai/interseca, Feather, Anti-alias, Style, Select and Mask), Brush/Pencil/Eraser (preset, size, mode, opacity, flow, smoothing, angle, pressione), Gradient e Bucket, Eyedropper (Sample Size, Sample), Hand/Zoom; poi gli strumenti spenti, la cui barra appare solo con `CPHOTO_GUI_PREVIEW=1`.
6. **Opzioni già vive in cphoto** (size, hardness, flow, opacity, blend mode, tolleranza del secchio…) restano collegate come oggi: si sposta solo il codice da `draw_options_bar` ai nuovi file.

File: `src/gui_tools.c` (tabella, toolbox, flyout), `src/gui_opts_*.c` (una per famiglia di strumenti). `draw_toolbar` e `draw_options_bar` escono da `app.c`.

## Pannelli, dock e barra di stato

Il dock prende i 7 gruppi e le 18 schede di `PANELS` in `panels/panel_docking.rs`; le schede che cphoto non sa ancora riempire mostrano il loro guscio con i controlli spenti, non un pannello vuoto.

| Gruppo | Schede (ordine di PhotoCraft) | Stato in cphoto | Cosa fare ora |
| --- | --- | --- | --- |
| Color | Color, Swatches, Gradients, Patterns | Color vivo | Swatches, Gradients, Patterns come griglie di campioni e lista preset, spente (`preset_panels.rs`, `swatches_ui.rs`) |
| Properties | Properties, Adjustments | Vivi | Allineare le sezioni di Properties per tipo di livello a `properties.rs`, `props_layout.rs`, `layer_props_ui.rs`, `mask_props_ui.rs`, `doc_props_ui.rs`; le sezioni senza funzione spente |
| Character | Character, Paragraph | Assente | Guscio completo spento (`type_panels_ui.rs`) |
| Navigator | Navigator, Histogram, Info | Assente | Guscio: anteprima e cursore di zoom, istogramma, letture RGB/XY spenti (`navigator.rs`, `histogram_panel.rs`, `info.rs`) |
| History | History, Actions, Layer Comps | History vivo | Actions e Layer Comps come liste spente (`actions.rs`, `comps_ui.rs`) |
| Layers | Layers, Channels, Paths | Layers vivo | Barra di filtro, pulsanti di blocco, menu del pannello e piede come `layers_panel_ui.rs`, `layer_filter_ui.rs`, `layer_menu_ui.rs`; Channels e Paths gusci spenti (`channels_panel.rs`) |
| Brushes | Brushes | Assente | Guscio spento (`brush_panel.rs`, `brushes_tab.rs`) |

1. **Striscia laterale (rail).** Sei pulsanti nell'ordine di `dock.rs`: Properties, Navigator, Color & Swatches, Layers, History, Brushes, con le icone `sliders-horizontal`, `navigation`, `palette`, `layers`, `clock`, `brush`. Oggi cphoto ne ha quattro in un altro ordine.
2. **Gruppi.** Intestazione a schede, il menu del pannello (≡) con le voci di PhotoCraft spente se non vive, comprimi/espandi, altezza ridimensionabile trascinando il bordo tra due gruppi. Le altezze di partenza si leggono da `dock.rs`.
3. **Spostare e far galleggiare i pannelli** (`panel_docking.rs`: Float Panel, Group with…): solo le voci di menu, spente. Non implementare il docking libero.
4. **Window menu.** Ogni scheda ha la sua voce in Window con spunta; aprire una scheda di un gruppo chiuso apre il gruppo.
5. **Barra di stato** come `panels/status_bar.rs`: nel tema Pro altezza 24 con controlli alti 18, contenuto da `chrome_ui::status_bar_pro`, e all'estremo destro l'avanzamento dei lavori in background con Cancel (`jobs_ui::status_progress`, spento finché cphoto non ha lavori in background); i messaggi di errore nel colore `warning`. Il "frame ms" di cphoto resta solo con l'HUD del tracer (F12).
6. **Barra del titolo e schede dei documenti** (`titlebar.rs`, `title_bar.rs`): la scheda del documento con nome, zoom, modo e il pulsante di chiusura; le schede multiple arrivano con il lavoro di Gemini (UX8).

File: `src/gui_dock.c` (rail, gruppi, intestazioni), un file per pannello nuovo (`gui_panel_navigator.c`, `gui_panel_channels.c`, `gui_panel_swatches.c`, `gui_panel_type.c`, `gui_panel_brushes.c`, `gui_panel_actions.c`), `src/gui_status.c`. I pannelli vivi di oggi (Color, History, Layers) si spostano da `app.c` nei loro file senza cambiare comportamento.

## Dialoghi

Non si copiano tutti i 111 file di `dialogs/`: prima un kit comune, poi i dialoghi che hanno già una funzione in cphoto, poi i gusci che Gemini riempirà per primi. Un dialogo il cui comando è spento non si apre (la voce di menu è grigia); con `CPHOTO_GUI_PREVIEW=1` si apre con OK spento.

1. **Kit** in `src/gui_dialog.c`: finestra modale centrata con titolo, colonna delle etichette allineata (la regola è in `dialogs/label_column_tests.rs`), OK / Cancel / Preview, Alt che trasforma Cancel in Reset (`dialog_alt_reset.rs`), Invio = OK, Esc = Cancel, valori ricordati tra un'apertura e l'altra come fa già il dialogo dei filtri. I dialoghi esistenti (New, filtri) passano al kit.
2. **Già funzionanti in cphoto, da rifare 1:1:** New Document (`new_doc_ui.rs`, con preset e il pannello di destra), dialogo filtro con anteprima e zoom (`filter_dialog.rs`, `filter_preview_ui.rs`), color picker al posto di `ChooseColorW` di Windows (`color_picker_ui.rs`, `color_picker_preview.rs`: campo SV, barra della tinta, HSB/RGB/Lab/hex, Only Web Colors, Add to Swatches spento), richiesta di salvataggio alla chiusura al posto del MessageBox (`discard_ui.rs`), New Layer e Duplicate Layer (`new_layer_ui.rs`, `duplicate_layer_ui.rs`).
3. **Gusci per Gemini, in quest'ordine** (coincide con le sue milestone M1–M2): Image Size e Canvas Size (`sizing.rs`), Fill (`fill_ui.rs`), Stroke (`stroke_ui.rs`), Feather / Expand / Contract / Border / Smooth (dialoghi a un campo: prima cercare in PhotoCraft dove nascono partendo dagli id `select.modify.*` di `menu_catalog.rs`; se non c'è un file dedicato, un dialogo a un campo fatto col kit), Color Range (`color_range_ui.rs`), Export As (`export_dialog.rs`), Preferences (`prefs/prefs_ui/`), New Group (`new_group_ui.rs`), Solid Color / Pattern Fill (`solid_fill_ui.rs`, `pattern_fill_ui.rs`). Ogni guscio ha tutti i controlli di PhotoCraft e una funzione `gui_dlg_<nome>_ok(App *a, const <Nome>Params *p)` vuota con un commento che dice quale comando del motore deve chiamare; i parametri sono una struct in `gui_dlg_<nome>.h`, così Gemini scrive solo il corpo.
4. **Layer Style.** Il dialogo esiste già nel lavoro non committato (`app_fx.c`). DeepSeek non lo tocca finché non è committato su `main`; dopo lo allinea a `dialogs/layer_style.rs` (colonna degli effetti con le caselle e i "+", pagine con gli stessi controlli) usando il kit.
5. **Tutto il resto** (Camera Raw, Liquify, Select and Mask, Vanishing Point, Gallery, Content-Aware Fill…) non si fa ora: le voci restano spente nel menu.

## Ordine di lavoro

Un commit per passo sul branch `feat/gui-shell`, ognuno che compila; i primi due passi non cambiano nulla di visibile e sbloccano tutto il resto.

1. **G1 — Liveness e disabilitazione:** `gui_live.c` (`cmd_live`, `APP_COMMANDS[]`, `CMD_ALIASES[]`), pila `ui_disabled_push/pop` in `ui.c` rispettata da tutti i widget, `menu_enabled` che spegne gli id sconosciuti.
2. **G2 — Svuotare `app.c`:** spostare menu, toolbar, barra delle opzioni, dock, pannelli, barra di stato e dialoghi nei file `gui_*.c` indicati, senza cambiare comportamento. `app.c` scende sotto le 800 righe e esce dalla baseline di `check`.
3. **G3 — Menu:** `tools/gen_menu_catalog.py` → `menu_catalog.c`, `MENU_EXTRA[]`, popup a pila con sottomenu e "mira", tastiera, spunte.
4. **G4 — Toolbox:** tabella dei 69 strumenti, slot con flyout, una/due colonne, Alt-click e Shift+lettera che saltano gli spenti, colori sotto.
5. **G5 — Barre delle opzioni:** una per famiglia, complete, con le opzioni senza motore spente.
6. **G6 — Dock e pannelli:** rail a 6 pulsanti, 7 gruppi e 18 schede, gusci spenti per i pannelli nuovi, menu ≡ dei pannelli, Window menu collegato.
7. **G7 — Barra di stato e scheda del documento** come PhotoCraft Pro.
8. **G8 — Kit dei dialoghi** e dialoghi già funzionanti rifatti 1:1 (New, filtro, color picker, salvataggio, New/Duplicate Layer).
9. **G9 — Gusci per Gemini** nell'ordine della sezione Dialoghi, ciascuno con la sua struct di parametri e la funzione OK vuota.
10. **G10 — Layer Style allineato** (solo dopo che il lavoro su `app_fx.c` è su `main`) e ricerca nei menu.

**Rapporto finale** in `docs/handoff/DEEPSEEK-GUI-REPORT-<data>.md`: per ogni passo G1–G10 fatto / parziale / non iniziato, i file toccati, l'elenco delle funzioni `gui_dlg_*_ok` vuote con il comando che ciascuna deve chiamare (è la lista di lavoro per Gemini), e le differenze da PhotoCraft lasciate di proposito.
