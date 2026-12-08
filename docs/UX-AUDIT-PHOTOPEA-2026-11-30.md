# CPhoto vs Photopea — GUI and UX audit

**Date:** 2026-11-30 · **Subject:** `cphoto.exe` (this workspace) · **Reference:** https://www.photopea.com/ (free tier, signed out, 1440–1600 x 900–1000 browser)
**Scope:** user-facing interface, interaction design, discoverability, visual consistency, perceived maturity.
**Explicitly out of scope:** source code, architecture, rendering, memory, CPU/GPU behaviour, and the technical correctness of any editing operation.

---

## 1. Method, and what was actually inspected

CPhoto is a native Win32 application, so it cannot be driven from a browser. Both applications were inspected as running programs:

- **CPhoto** was launched as a real window (`cphoto.exe --replay <script>`), and driven through **its own input replay path** (`--replay`, the same message player its tests use: mouse moves, clicks, right-clicks, wheel, keys, characters, timed holds). No synthetic OS-level mouse or keyboard input was used; the desktop, its windows and its focus were not touched.
- Every state was captured with `PrintWindow` from the real window, composited with its own popups, cropped to the client area, so replay coordinates and image pixels are 1:1 (`tools/ux_capture.py`).
- **Photopea** was driven in the browser panel with real clicks and keyboard, and captured with real screenshots at a 1440x900 and 1600x1000 viewport.
- Side-by-side plates were composed and annotated with `tools/ux_compose.py`; colours, contrasts and heights below were measured from those 1:1 captures, not estimated by eye.
- Total: 13 CPhoto capture sessions (menu sweep, toolbox sweep, dock sweep, dialogs, micro-interactions, hover/tooltip, per-tool option bars, empty state) and 8 Photopea captures.

### States actually exercised in CPhoto

Menus File, Edit, Image, Layer, Type, Select, Filter, View, Window, Help, with the Image > Adjustments and Filter > Blur submenus; New Document, Image Size, Liquify and the colour picker dialogs; Layer context menu and panel menu; tool switching (Move, Marquee, Lasso, Brush, Eraser, Gradient, Bucket, Type, Shape, Zoom) and their option bars; a brush stroke on canvas; dock group switching, Channels/Navigator/History/Swatches/Gradients/Patterns and Layers filtering chips; hover over tools, menus and dock rows; wheel zoom; Tab presses; status-bar messages.

### States **not** reached (stated so they are never implied)

Text typing on canvas, marquee/lasso drags, layer drag-reorder, panel group resizing by dragging, guide/grid/ruler setup, multi-document windows, panning with Hand, save/open-image flows beyond the empty state, Preferences, undo/redo feedback on canvas, keyboard-only menu navigation, and any focus-ring behaviour. Where a claim depends on one of these, the report says so instead of generalising.

### One honest caveat about CPhoto's greyed controls

The project already documents that **429 of 665 catalogue menu entries and 24 of 69 tools have no command** (`docs/handoff/GEMINI-NEXT-PROGRAMME-2026-11-27.md` §2.3). That is a *product* gap, not a UX defect, and it is not scored as one here. What *is* scored is how that gap is presented: a menu where two thirds of the rows are grey with no explanation, a toolbox that hides the 24 missing tools entirely, and no way to tell "not implemented" from "not applicable right now".

---

## 2. Measured facts

All values sampled from the 1:1 captures; CPhoto at 1600x1000 window / 1584x961 client, 100 % display scale.

| Token | CPhoto | Photopea |
|---|---|---|
| Panel / chrome background | `#535353` (415 976 px, dominant) | `#252525` |
| Canvas surround | `#282828` | `#474747` |
| Field / dropdown background | `#454545` | `#3A3A3A` |
| Border / edge | `#3E3E3E` | `#3A3A3A` |
| Primary text | `#ECECEC` → **6.5:1** on chrome | `#E8E8E8` → **13:1** on dock |
| Secondary / disabled text | `#A0A0A0` → **2.9:1** | `#9D9D9D` → **5.7:1** |
| Status-bar secondary text | `#9A9A9A` → **2.6:1** | — (not sampled) |
| Selection accent | `#378EF0` (filter chip) | `#735CFF` (active menu) |
| Active layer row text | `#EAEAEA` on `#535353` | `#CFD1C1` on `#474747` (6.0:1) |

Bar heights and geometry (CPhoto): menu bar **28 px**, options bar **30 px**, document tab **24 px**, status bar **25 px**, toolbox column **44 px** wide with 24 px icons, dock **304 px** wide.

Two structural facts follow from the table and are visible in every plate:

1. CPhoto's "dark" chrome is a **mid grey (#535353) that is lighter than the area around the canvas (#282828)**. Photopea does the opposite (panels `#252525`, canvas `#474747`). In CPhoto the panels advance and the artwork recedes; with a white document open the chrome competes with the picture.
2. CPhoto's disabled and secondary text sits at **2.6–2.9:1**, below the 4.5:1 needed for body text and below even the 3:1 used for large text. Photopea's equivalent text measures 5.7:1. This is the single most repeated visual complaint in the captures, because greyed rows dominate the menus.

---

## A. Executive UX assessment

### What Photopea does particularly well

**It never makes the user ask "is this broken?".** Photopea's menus are short (File = 15 rows; CPhoto's = 24) and grey out only what the current context forbids. Nested "More" groups keep the top level scannable. Its panels use tabs in a stack, so Layers, Channels and Paths are one click apart rather than an accordion that reshuffles the dock. Its **New Project** dialog teaches by example: presets are visual tiles with pixel sizes and aspect thumbnails, grouped by Social/Print/Photo/Screen — a beginner can create a correct document without knowing what 1080x1080 means.

**Its control density is honest.** A 24 px options bar carries checkboxes with live labels ("Auto-Select", "Transform controls", "Distances"), a Layer/Folder dropdown, align and distribute icons, an overflow "..." for secondary options, and separators between groups. Nothing is a mystery shape: each control is labelled or a standard icon.

**It is legible under long use.** Panels are darker than the canvas, secondary text is 5.7:1, and the status strip always states zoom, document memory and the current tool hint in one line.

**Where Photopea is weaker, for fairness:** its free tier spends roughly 350 px of the right side on advertising, which visibly squeezes the dock — at 1440 px the Layers panel is partly obscured — and its dock text is small (≈11 px). CPhoto should not copy that trade-off.

### Where CPhoto currently stands

CPhoto's *design system* is not the problem. It already has the pieces a professional editor needs: Inter, a single Lucide icon family at stroke 1.75, a consistent dark token set, 28–30 px bars, a Photoshop-shaped menu tree with real shortcut labels, per-tool option bars with the right controls, a proper custom colour picker, a dock with group headers and tabs, and honest disabled states. In several places it is *ahead* of Photopea: hover of a menu item writes an explanation into the status bar ("Open As… — not available yet"), the document tab names the active layer and colour mode inline, and the empty state is plain-spoken rather than marketing.

What it lacks is **composition, state hierarchy and feedback** — the difference between "the same components" and "a product". Concretely: the chrome is lighter than the canvas, the accent colour is spent on filter chips instead of the active tool, the active tool is indicated by an almost invisible rounded rectangle, tools have **no tooltips and no names anywhere** (confirmed: `src/` contains no tooltip code at all), sliders use a 12 px knob on a 3 px grey track whose filled portion is grey rather than accent, dialogs drop a 43 % black scrim (`rgba(0,0,0,110)`) on a `#282828` canvas, which reads as near-black, and shipping chrome permanently displays developer telemetry (`Trace JSON`, `RAM 7.1M Cache 0.0K Disk 0.0K`).

### Why CPhoto feels less polished — in one sentence

Photopea answers three questions in every square centimetre — *what is this, is it available, what will it do* — while CPhoto answers them only in menus, and in menus two thirds of the answers are "grey".

### Biggest UX disadvantages (ranked by perceived-quality impact)

1. **No tool identity outside the menus.** No tooltips, no tool names, no shortcut display anywhere in the toolbox; the status bar shows only `X 433 Y 168`.
2. **State hierarchy is inverted or absent.** Panels lighter than the canvas; active tool nearly invisible; selected filter chip louder than both; disabled text at 2.9:1.
3. **Menus read as a graveyard.** Up to 34 rows, 842 px tall, two thirds grey, no icons, no reason for the greyness, checkmarks parked in the far-right shortcut column.
4. **Dialogs destroy context.** New Document, Image Size, Liquify and the colour picker all drop a 43 % black scrim (`rgba(0,0,0,110)`) over the whole workspace; on a `#282828` canvas the document darkens to about `#171717`, so it reads as black rather than as a dimmed document.
5. **Developer surface shipped as product.** Trace pill, RAM/cache/disk counters, `1L` layer abbreviation, `File: 100%` with no label.

### Strongest existing UX decisions in CPhoto (keep and build on these)

- Status-bar explanations for menu items, including dead ones — extend this to tools and panel controls.
- One icon family and one font, at one stroke weight — the raw material for a coherent system already exists.
- Per-tool option bars that contain the *right* controls (Brush: size/hardness/mode/opacity/flow/smooth; Type: font/style/size/alignment/colour/warp; Shape: fill/stroke/W/H).
- Document tab that states layer and colour mode (`replay @ 94.3% (Background, RGB/8)`).
- A real SV colour field + hue strip + hex + RGB readout in the dock, and a custom HSB/RGB picker dialog instead of the Windows one.
- Honest, non-deceptive disabled controls: nothing pretends to work.

### The five changes with the largest effect on perceived quality

| # | Change | Why |
|---|---|---|
| 1 | **Tooltips + tool identity**: name, shortcut and one-line description on hover of every tool, icon button and dock control; the same string in the status bar. | Removes the largest single block to learnability, at the lowest cost. |
| 2 | **Fix the token hierarchy**: panels `#252526`–`#2B2B2E`, canvas surround `#3A3A3C`, accent reserved for the active tool + selection, disabled text raised to ≥3:1 and hover/active states given real steps. | Turns the existing components into a legible, calm surface in one pass. |
| 3 | **Accent + state system for tools**: 2 px accent edge or filled accent tile for the active tool, visible hover, correct flyout marker only on grouped tools. | The toolbox is the first thing a user looks at; today it reads as a grey grid. |
| 4 | **Dialog anatomy**: a light scrim (≈25 % black) so the document stays readable, 24 px padding, one label column, one field width, footer buttons aligned to a grid. | Four dialogs already exist; the same pass fixes all of them. |
| 5 | **Status bar rebuild**: zoom control with +/- and fit, size, mode, layers, *file* size, profile, and a message area with a timeout; all telemetry behind F12. | The status bar is the app's only running narration; today it mixes product and debug output. |

---

## B. UX comparison matrix

Legend: **★** = observed in the captures · **◐** = partially observed / inferred from what is visible · **–** = not reached in this audit.
Priority: **P0** blocking, **P1** high value, **P2** polish, **P3** nice to have.

### Composition and layout

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Workspace composition | Menu + 24 px options bar + tab + canvas + tabbed dock | Menu + 30 px options bar + tab + canvas + dock with 4 accordion rows | CPhoto's dock has no stable structure: groups expand into each other, so position of Layers changes | Fixed dock with tab stacks; accordion only inside Navigator/Info | P1 |
| Canvas vs panel balance | Canvas gets the lightest neutral, dock the darkest | Panels `#535353` are lighter than the canvas surround `#282828` ★ | Artwork recedes, chrome advances — the opposite of an editor | Panels `#252526`, canvas surround `#3A3A3C`, document shadow | P0 |
| Toolbar proportions | 2 columns, 44 px, group separators | 2 columns, 44 px, no separators ★ | No visual grouping; 12 rows read as one undifferentiated grid | 1 px separators every family; flyout marker only on grouped slots | P1 |
| Panel positioning | Single right dock, tabbed pages | Right dock + 6-icon rail with unlabelled glyphs ★ | Rail icons are not self-describing and have no tooltip | Label rail on hover; mirror Window menu state in rail | P1 |
| Information density | High but ordered (labels + separators) | Medium but unordered (long unseparated strips) ★ | Same information, harder to parse | Group options bar with separators and 8 px spacing | P1 |
| Alignment and gutters | Consistent 4/8 grid | Dialog fields of 340/240/296 px in one column ★ | Ragged edges read as unfinished | One label column, one field width per form | P2 |
| Chrome height | ~24 px bars, tight | 28/30/24/25 px ★ | Slightly heavy but defensible; the issue is what fills them | Keep 28 px; recover space by removing dead space, not shrinking text | P2 |

### Typography

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Font family | System UI stack | Inter (bundled) ★ | None — CPhoto is the stronger choice | Keep Inter | P3 |
| Size scale | ~11 px labels, 12 px body | ~12–13 px body, 9–10 px micro labels in the colour picker ★ | Micro labels (H/S/B, px, %) fall below comfortable reading size | Define 11/12/13/15/20 scale; never below 11 px for text carrying meaning | P1 |
| Weight and hierarchy | Medium titles, regular values | Dialog title bold 16 px, everything else one weight ★ | Only dialog titles establish hierarchy; panel headers look like list rows | 500 for section titles, 600 for dialog titles, 400 for values | P2 |
| Numeric typography | Tabular, right-aligned | Right-aligned but proportional ★ | Digits shift while scrubbing | Tabular numbers in all numeric fields | P2 |
| Label readability | Labels adjacent to control | Labels above/inline vary by panel; "File: 100%" is unexplained ★ | `File` here means fill — an unexplained second opacity | Rename to `Fill`, add tooltip, and align with the opacity field | P1 |
| Menu typography | 12–13 px, shortcuts in a dim right column | 13 px, shortcuts in a dim right column ★ | Same pattern; CPhoto's rows are 27 px vs Photopea's ~22 px | Tighten rows to 24 px; increase separation between groups instead | P2 |

### Colour and visual language

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Panel background | `#252525` | `#535353` ★ | Mid-grey "dark" theme; low contrast headroom, high glare | `#252526` panel, `#2D2D30` header, `#3A3A3C` field | P0 |
| Canvas surround | `#474747` | `#282828` ★ | Inverted relationship to panels | `#3A3A3C`, plus 1 px border and 12 px shadow on the document | P0 |
| Borders and separators | 1 px, used sparingly | 1 px `#3E3E3E`, but many groups have none ★ | Where separators exist they are invisible; where needed they are missing | Border `#3A3A3C` at 1 px; 8 px gap instead of a line where possible | P1 |
| Accent colour | `#735CFF` for active menu; blue for checks | `#378EF0` used on filter chips only ★ | Accent spent on a peripheral control, not on the active tool/selection | Reserve accent for: active tool, focus ring, selection, primary button | P0 |
| Selection colour | Blue row tint + text | `All` chip solid blue; active layer row has no selection tint ★ | The loudest thing on screen is a filter, the selected layer is invisible | Layer row tint `#2B4A6B` + accent left edge; chips become quiet toggles | P0 |
| Hover state | Clearly lighter row | `#4A4A4A` vs `#535353` ★ | ~3 % step: hover is nearly invisible | Hover = `+8 %` lightness or 1 px accent edge | P1 |
| Active/pressed state | Darker + inset feel | No distinct pressed state observed ★ | Buttons feel non-responsive | Pressed = darker 6 %, inset 1 px border | P2 |
| Disabled state | Dim text at 5.7:1 | `#A0A0A0` at 2.9:1 ★ | Disabled text is hard to read *and* hard to skip | Disabled `#8A8A8E` (≥3:1) + 60 % icon opacity + no hover | P1 |
| Light theme | Not offered | Not offered (Window menu lists only Pro Dark / Medium Gray) | Parity; not a gap | Defer; ship one excellent dark theme | P3 |

### Components

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Buttons | Flat 24 px, border on hover | Dialog pills (outlined Cancel / filled OK) vs flat square toolbar buttons ★ | Two button languages in one product | One system: 28 px, radius 8, primary filled, secondary ghost | P2 |
| Icons | Own set, one weight | Lucide 1.75, but every icon carries a corner bracket ★ | The flyout marker is on *every* tool, so it distinguishes nothing | Marker only on grouped slots; 4 px triangle at 45° in the corner | P1 |
| Sliders | Track 4 px, 12 px handle | 3 px track, 12 px knob ★ (measured) | Geometry is close; the track and its filled portion are both grey, so it still reads as a line | Keep the 12 px handle, fill the left portion with accent, track `#3A3A3C` | P1 |
| Numeric inputs | 24 px, unit as separate muted suffix | 24 px, unit inside field at 9 px, fixed 62 px width ★ | Units compete with values; widths ignore content | Value right-aligned, unit outside at 11 px, width from content | P1 |
| Dropdowns | Chevron inside, consistent width | Chevron inside, widths 118–340 px inconsistent ★ | No rule for width | Width by longest option, max 240 px | P2 |
| Checkboxes | 12 px, label clickable | 12 px, but "Only Web Colors" label is 11 px and low contrast ★ | Label readability | 14 px box, 12 px label, whole row clickable | P2 |
| Tabs | 22 px, clear active underline/tint | 24 px dock tabs with inconsistent active cue (chip vs tab vs group) ★ | Three different "selected" treatments coexist | Single tab style: active = lighter surface + 2 px accent underline | P1 |
| Tooltips | Tool name + shortcut (exposed in the accessibility tree, e.g. "Move Tool (V)") | None found after 8 s dwell on multiple tools ★ | No way to learn an icon | 500 ms delay tooltip: name, shortcut, one line; same string in status bar | P0 |
| Dialogs | Dense, aligned, scrim behind | Form column ragged, canvas dimmed to ≈`#171717` by a 43 % scrim ★ | Loses context, looks unfinished | Scrim ≈25 %, unified label column, footer grid | P0 |
| Colour picker | Rich, with swatch history | Custom HSB/RGB + hex; "Add to Swatches" **overlaps the Cancel button**, hex clipped at the edge ★ | Visible layout collision in a primary dialog | Fix overflow: two-column footer, hex field on its own row | P0 |
| Scrollbars | Present in panels | None visible in Layers/canvas ★ | Long layer lists and big canvases give no position feedback | 8 px overlay scrollbars in panels and canvas | P1 |
| Expand/collapse | Chevron in header, content expands in place | `›` chevron that looks like navigation ★ | Users cannot tell if it navigates or expands | Use `▸/▾`; rotate on expand; keep row height constant | P2 |
| Checkmarks in menus | Left gutter | Far right, after the shortcut column ★ | Checked state is hard to scan, collides with shortcuts | Checkmark in a left gutter, shortcut right | P2 |

### Toolbar and tools

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Toolbar organisation | Grouped by family with separators, flyout slots | 12 rows, no separators, all slots marked as groups ★ | No family grouping; every slot looks like a flyout | Separators every family; marker only where real | P1 |
| Hidden tools / flyouts | Flyout on click-hold or right-click, names + shortcuts | Flyout does open on right-click (observed) but rows carry no shortcut hint ★ | Discoverable only by accident | Show names + letters in flyout; Alt-click cycles; marker on grouped slots | P1 |
| Icon recognisability | Standard Photoshop metaphors | Standard metaphors, but the corner bracket confuses the silhouette ★ | Silhouette noise | Remove bracket except grouped slots; 20 px glyph box | P1 |
| Active tool indication | Filled tile + accent | Rounded rect ~3 % lighter ★ | Nearly invisible at a glance | Filled accent tile (accent 18 % tint + 2 px accent edge + white icon) | P0 |
| Tool switching feedback | Options bar swaps with tool name | Options bar swaps, but never names the tool ★ | Users cannot confirm which tool is active by reading | Put tool name + icon at the left of the options bar | P1 |
| Options bar organisation | 3–5 groups separated by 1 px lines, content-sized | One continuous strip, ~400 px of dead space at the right ★ | Parsing cost; wasted width | Group + separators; right-align secondary toggles; overflow `…` | P1 |
| Context-sensitive options | Full per-tool set | Full per-tool set (Brush/Type/Shape/Move) ★ | Content is right; presentation is not | Keep the content, restyle | P2 |
| Shortcut discoverability | Shortcut in tooltip and accessibility name | Shortcut shown only inside menus ★ | Tools' letters are invisible | Tooltip + options bar + flyout rows | P0 |
| Too many controls in one row | Overflow "..." | All controls always visible, some unlabelled (gauge circles) ★ | Unlabelled controls raise doubt | Label or tooltip every icon button; move rare toggles to overflow | P1 |

### Panels and workspace

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Layer panel organisation | Tabs, blend/opacity, lock row, footer | Tabs, blend/opacity, lock row, fill row, chips, footer ★ | Extra filter-chip row competes; `File:` unexplained | Remove chips from the default view (move to panel menu); label Fill | P1 |
| Panel headers | Tab strip + menu glyph | Group headers with icon tabs and `...` ★ | Two header styles in one dock (tabs vs accordion rows) | One header component for both | P1 |
| Tabs | Always tabs | Layers/Channels/Paths are tabs; Properties/Character/… are accordion rows ★ | Inconsistent mental model | Make all groups tab stacks | P1 |
| Panel resizing | Drag divider between groups | Not reached in this audit | Unknown | Add 4 px draggable dividers with hover cursor | P1 |
| Collapse/expand | Per group | Chevron collapse works ★ | Indicator ambiguous (`›`) | `▾` when open, `▸` when closed | P2 |
| Docking / floating | Limited | Listed in panel menus (dead) | Not applicable yet | Keep dead, explain in tooltip | P3 |
| Panel visibility | Window menu with checkmarks | Same, checked items match open panels ★ | Parity, but roughly half of CPhoto's visible entries are dead | Keep; group the dead ones under "More panels" | P2 |
| Scrolling in panels | Native scroll | No scrollbar visible; long lists unreadable ★ | Unknown position in a long layer stack | Overlay scrollbar + wheel scroll inside panel | P1 |
| Nested sections | Properties/Character have sections | Properties section content not reached | Unknown | Section headers with 500 weight + 8 px padding | P2 |
| Panel context menus | Per-panel menu | `...` opens panel menu; Layer right-click works ★ | Works, but items are mostly dead | Same menu, dead items grouped at the bottom under a separator | P2 |
| Workspace presets | Window > Workspace | Arrange/Workspace entries present but dead ★ | No way to save a layout | P3 feature; meanwhile ship one great default | P3 |
| Layer thumbnails | Content thumbnail with checkerboard | Empty white square with 1 px border ★ | No content preview, no transparency cue | Render 32 px thumbnail on a 4 px checkerboard; 1 px border | P0 |
| Layer filter chips | Not in default view | `All/Px/Adj/Grp`, `All` filled accent ★ | Accent noise; unexplained abbreviations | Remove from default; or hide behind the panel menu | P1 |

### Canvas and document

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Zoom controls | Zoom field + slider + shortcuts, fit | Zoom value field in the status bar only ★ | No +/- buttons, no fit button, no slider | Add `-` / `+` / `Fit` cluster next to the zoom field | P1 |
| Zoom indicator | Always visible | `94.3 %` in a bordered field ★ | Good, but isolated | Keep, integrate with the cluster above | P2 |
| Fit to screen | Double-click Hand / Ctrl+0 | Not reached | Unknown | Bind and surface in the View menu | P2 |
| Pan navigation | Space-drag, scrollbars | Hand tool exists; no scrollbars seen ★ | No position feedback on large documents | Overlay scrollbars + space-drag | P1 |
| Rulers | Yes | None seen ★ | No measurements while working | 20 px rulers with drag-out guides | P2 |
| Guides / grid | Yes | Menu entries exist; state unknown | Unknown | Surface toggles in View with shortcuts | P2 |
| Transparency checkerboard | Used in canvas and thumbnails | Not seen (opaque white document) | Unknown | Define one checkerboard token and reuse | P2 |
| Canvas background / border | Mid neutral + shadow | Flat `#282828`, 1 px edge, no shadow ★ | Document has no physical presence | 1 px `#000` border + 12 px soft shadow + margin | P1 |
| Document tabs | Tab per doc, close on right, + button | Close `×` **left of the name**, no `+`, no dirty dot ★ | Unusual and fiddly; mode/layer text at 12 px inside a 24 px tab | Close on the right, `+` at the end, dirty dot, tab menu on right-click | P2 |
| Document switching | Tabs + Ctrl+Tab | Single tab in this build | Not comparable | Ship tab bar with overflow when many docs | P3 |
| Status information | Zoom, Doc size, tool hint | Zoom, size, mode, depth, `1L`, X/Y, message, debug ★ | Cryptic `1L`; debug always visible | `1 layer`, file size, profile; telemetry behind F12 | P0 |
| Scrollbars | Present | Not present ★ | Feels like a canvas without edges | Overlay scrollbars | P1 |
| Navigator | Panel with preview + zoom | Panel exists with thumbnail ★ | Parity; CPhoto's is behind an accordion row | Promote into the dock's tab stack | P2 |

### Micro-interactions and feedback

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Hover animation | Instant tint, no animation | Instant `#4A4A4A` tint ★ | Too subtle to notice | 120 ms ease-out tint, 8 % step | P1 |
| Press feedback | Darker + inset | None observed ★ | Clicks feel unregistered | Pressed state on every control | P2 |
| Active tool indicator | Filled tile | 3 % tint ★ | Invisible | Accent tile + 2 px edge | P0 |
| Selected layer highlight | Row tint + accent | None visible ★ | Users lose track of the active layer | Row tint + accent left bar + name in 600 | P0 |
| Focus states | Browser default outline | No focus ring found in Tab cycling ★ | Keyboard use is blind | 2 px `#6FB3FF` focus ring, inset, on every focusable | P1 |
| Tooltips | Name + shortcut | None ★ | Nothing explains icons | 500 ms delay, 12 px text, 4 px radius, one line | P0 |
| Drag-and-drop feedback | Insertion line | Not reached | Unknown | Insertion line + 50 % ghost | P1 |
| Cursor changes | Per tool | Brush ring visible on canvas ★ | Good; but no resize/rotate cursors seen | Per-tool cursors, resize cursors on dividers | P2 |
| Sliders and numeric inputs | Drag + scrub + type | Drag works; scrub/type not reached | Unknown | Support drag-scrub on labels, double-click to type | P2 |
| Inline editing | Double-click rename | Not reached | Unknown | Rename inline with select-all and Esc/Enter | P2 |
| Expandable sections | Chevron rotates | `›` static ★ | Unclear affordance | Rotate the chevron | P2 |
| Dialog transitions | Instant | Instant | Parity | Keep instant; fix the scrim | P2 |
| Notifications | Status strip / toast | Status-bar message only ★ | No toasts for completed background work | Toasts bottom-centre for completion/errors | P2 |
| Error messages | Inline in dialog | Status-bar text, no colour coding | Errors easy to miss | Warning colour `#E0A030` + persistent until acknowledged | P2 |
| Empty states | Rich start screen with previews | Two pills + plain recent list, no thumbnails ★ | Feels sparse; recent files unusable | Thumbnails, path, date; "or drop a file" affordance | P1 |
| Loading indicators | Progress overlay | Not reached | Unknown | Spinner + determinate bar for open/save | P3 |
| Undo/redo feedback | History panel + status | History panel exists; no status feedback | Users cannot tell if undo happened | Show `Undo Brush` in the status bar for 2 s | P2 |
| Transform handles | Visible handles | Not reached | Unknown | 8 px handles, accent, 45° rotation zones | P3 |

### Discoverability, maturity, comfort

| Area | Photopea | CPhoto | UX gap | Recommendation | Priority |
|---|---|---|---|---|---|
| Self-explanatory icons | Yes, plus tooltips | Icons are standard but unexplained ★ | Learnability depends on prior Photoshop knowledge | Tooltips close the gap entirely | P0 |
| Labels | Every control labelled | Unlabelled: two gauge icons, `1L`, `File:`, chips `Px/Adj/Grp` ★ | Guessing required | Label or tooltip every control; no orphan abbreviations | P1 |
| Feature discovery | Menus + search + templates | ~800 menu entries, 429 dead, no search UI reached ★ | Discovery is blocked by greyness | Group dead entries, add a command search (Ctrl+F) that explains dead items | P2 |
| Hidden interactions | Few | Flyout by right-click only; scrub unknown ★ | Silent interactions | Document and mirror in tooltips | P2 |
| First-run comprehension | Start screen with presets | Empty state with two buttons ★ | Usable but thin | Same start screen + preset tiles (learn from Photopea's tiles) | P1 |
| Cohesion | One design language | Two button languages, two header styles, three "selected" cues ★ | Feels assembled | Apply the component rules in section F | P1 |
| Icon weight consistency | Even | Even (Lucide 1.75) but corner marks break silhouettes ★ | Noise | Remove marks except grouped slots | P1 |
| Dialog polish | Dense but aligned | Ragged widths, black scrim, overflowing picker ★ | Clearly unfinished | Dialog anatomy pass | P0 |
| Spacing consistency | 4/8 grid | 4/8-ish but uneven gaps in options bar and dock ★ | Slight untidiness | Adopt the 4/8 scale explicitly | P2 |
| Modernity | Dated but consistent | Modern font and icons, dated composition ★ | Components are modern, layout is not | Restructure dock + options bar grouping | P2 |
| Unfinished areas | Ads, small text | Debug chrome, empty thumbnails, overflowing picker ★ | Visible seams | Fix the four listed seams first | P0 |
| Contrast | 5.7:1 secondary | 2.6–2.9:1 secondary ★ | Fails AA | Raise secondary/disabled as in F | P0 |
| Font sizes | ~11 px | 9–13 px, 9 px in the picker ★ | Zoom-dependent strain | Minimum 11 px | P1 |
| Click targets | 24 px | 16 px footer icons, 14 px lock icons ★ | Miss-prone | 24 px minimum hit area, 24 px glyph box | P1 |
| Focus indicators | Browser default | None found ★ | Keyboard unusable | Focus ring system | P1 |
| Dark theme quality | Dark and calm | Mid-grey and busy | Glare + low separation | New token set | P0 |
| Long-session comfort | Neutral canvas, dark panels | Light chrome next to white docs | Eye strain | New token set + canvas shadow | P0 |

---

## C. Visual comparison gallery

All plates are 1:1 captures, composed side by side and captioned. CPhoto is always on the left.

![Default workspace](ux-audit/pair_01_workspace.png)

**Plate 1 — default workspace.** The single clearest difference: CPhoto's chrome is lighter than its canvas; Photopea's dock is darker than its canvas. CPhoto's dock spends its top third on a colour field, its status bar carries developer counters, and its document has no shadow, ruler or scrollbar.

![Window menu](ux-audit/pair_02_windowmenu.png)

**Plate 2 — Window menu.** Both use checkmarks for open panels, so the grammar is shared. CPhoto puts every panel in one alphabetical list where roughly half the visible rows are greyed and the list is taller than the window; its checkmark sits in the far-right shortcut column, where it is hard to scan.

![New document](ux-audit/pair_03_newdoc.png)

**Plate 3 — New Document vs New Project.** CPhoto gives a correct form with four control widths and an empty “Recent: None yet” box. Photopea gives visual preset tiles with sizes and aspect thumbnails, so the dialog teaches the units instead of asking for them.

![Layers](ux-audit/pair_04_layers.png)

**Plate 4 — Layers group.** Same skeleton (tabs, blend, opacity, lock row, footer). CPhoto adds a filter-chip row that out-shouts the selected layer, shows a blank white thumbnail, and leaves 150 px of empty list under one row.

![Move options bar](ux-audit/pair_05_options.png)

**Plate 5 — Move tool options bar.** CPhoto: one unseparated strip of fixed-width fields. Photopea: labelled checkboxes, a content-sized dropdown, align/distribute icons separated from settings, an overflow “…”.

![Status bar](ux-audit/pair_06_status.png)

**Plate 6 — status bar.** CPhoto mixes product and debug information and abbreviates the layer count as `1L`. Photopea keeps zoom, document memory and the tool hint in one 24 px line.

### Additional evidence

![Toolbox](ux-audit/ev_toolbox.png)

**Evidence A — toolbox at 2x.** Every slot carries the same corner bracket, so grouped and single tools look identical; the active brush is a 3 % tint; there are no family separators.

![Status bar on tool hover](ux-audit/ev_status_hover_tool.png)

**Evidence B — hovering the Move tool.** After 8 s of dwell the status bar shows pointer coordinates only: no tool name, no shortcut, no description. Nothing in the application identifies the tool under the pointer.

![Colour picker](ux-audit/ev_colorpicker.png)

**Evidence C — colour picker.** “Add to Swatches” runs underneath the Cancel button and the hex value is clipped at the dialog edge.

![Type options bar](ux-audit/ev_typebar.png)

**Evidence D — Type tool options bar.** The control set is right (font, style, size, alignment, colour, warp), but it is one 30 px row with 9 px units and no group separators.

![Empty state](ux-audit/ev_empty_state.png)

**Evidence E — empty state.** Plain, readable, but the recent list is unstyled text without thumbnails, paths or dates, and the pill buttons are the only place in the product where pills appear.

---

## D. Detailed UX deficiencies

Observed = seen in the captures · Recommendation = design judgement.

| ID | Location | Observed in CPhoto | Photopea reference | Why it is inferior | Recommendation | Expected benefit | Evidence |
|---|---|---|---|---|---|---|---|
| UX-001 | Toolbox | No tooltip, name or shortcut appears on hover (8 s dwell, three tools). Status bar shows only `X n Y n`. | Every tool carries its name and letter (“Move Tool (V)”), exposed to assistive tech and available for a tooltip. | The 24 px glyphs are the primary navigation of the product and are undocumented; a user without Photoshop vocabulary cannot start. | 500 ms tooltip with name, shortcut and one-line description; identical string in the status bar; same for every icon button in the dock. | Turns the toolbox from a memory test into a tutorial. Removes the largest learnability block. | `ev_toolbox.png`, `ev_status_hover_tool.png`, plate 1 |
| UX-002 | Toolbox | Active tool = rounded rect ~3 % lighter than the panel. | Filled tile with accent. | At a glance the active tool cannot be found; every screenshot reads as “no tool selected”. | Filled accent-tinted tile + 2 px accent edge + white icon; keep hover as a lighter neutral so the two states never compete. | Instant orientation; the canvas tool is always identifiable. | plate 1, Evidence A |
| UX-003 | Toolbox | A corner bracket is drawn on every slot, including Move, Hand, Zoom. | Only grouped slots carry a marker. | The marker is meaningless and it collides with the glyph at 24 px, adding noise to every icon. | Marker only on grouped slots, as a 4 px 45° triangle in the corner outside the glyph box. | Cleaner silhouettes; the flyout affordance becomes informative again. | Evidence A |
| UX-004 | Toolbox | 12 rows with no separators between families. | Families separated by 1 px rules. | Scanning 24 icons with no grouping costs more than scanning 6 groups. | 1 px `#3A3A3C` separators every family, 8 px vertical padding around them. | Faster tool finding; visual rhythm in the strip. | Evidence A |
| UX-005 | Options bar | Opacity and Flow sliders are a 1 px line with a 6 px knob. | 4 px track, 12 px handle, filled portion. | They read as separators; users do not discover they are draggable. | Track 4 px, filled portion accent, 12 px circular handle, 24 px hit height. | Sliders become recognisable and operable. | plate 5 |
| UX-006 | Options bar | Two unlabelled circular gauge icons between Opacity and Flow; no separators; ~400 px of empty space at the right. | Labelled checkboxes, separators, overflow “…”. | Unlabelled controls create doubt (“will this change my brush?”), and the empty tail wastes the most valuable horizontal band. | Label or tooltip every icon button; group the bar into Preset / Size / Mode / Opacity / Flow / Smoothing with separators; move rare toggles into an overflow menu. | Predictable, parsable tool configuration. | plate 5 |
| UX-007 | Options bar | Every numeric field is 62 px wide with a 9 px unit inside; the Mode dropdown is 118 px. | Content-sized controls with units outside. | The unit competes with the value at 9 px, and equal widths imply equal importance. | Value right-aligned in tabular figures, unit as an 11 px muted suffix outside the field, widths from content. | Faster reading and scrubbing of numbers. | plate 5, Evidence D |
| UX-008 | Dock | Colour group takes ~220 px of the dock (215x150 px field + hue strip); Layers gets ~150 px and sits below four collapsed rows. | Layers sits in a compact tab stack; colour is a small swatch. | The most-used panel of a graphics editor is the smallest thing in the dock. | Compact colour panel (48 px swatch + hex + RGB readout), expandable on demand; give Layers the residual height with a minimum of 200 px. | Editing is reachable without dock gymnastics. | plate 1, plate 4 |
| UX-009 | Dock | Properties/Character/Navigator/History are accordion rows with `›`; Layers/Channels/Paths are tabs. | All groups are tab stacks. | Two mental models in one dock; `›` suggests navigation, so users click expecting a panel to open elsewhere. | One tab-stack component for every group; `▾/▸` only for collapsing a group. | Predictable panel behaviour; fewer mis-clicks. | plate 1, plate 4 |
| UX-010 | Layers | Thumbnail is an empty white square with a 1 px border; the selected row has no tint; transparency has no checkerboard. | Content thumbnail on checkerboard; selected row tinted. | Users cannot identify layers by sight, and cannot tell which layer they are painting on. | 32 px thumbnail on a 4 px checkerboard, 1 px border; selected row `#2B4A6B` + 2 px accent left bar + 600 weight name. | Immediate layer recognition and a safe answer to “where am I painting?”. | plate 4, Evidence A |
| UX-011 | Layers | Row of four filter chips (`All/Px/Adj/Grp`), `All` filled solid accent. | Absent from the default view. | The loudest colour on screen is a peripheral filter, and the abbreviations are unexplained. | Remove from the default view (panel menu entry); if kept, quiet outlined toggles with tooltips. | Accent returns to meaning “this is active”. | plate 4 |
| UX-012 | Layers | Lock row: four 14 px unlabelled icons, then `File: 100%`. | Lock icons with tooltips; `Fill` labelled. | `File` is unexplained (it is fill opacity) and 14 px targets are hard to hit. | Label `Fill`, keep opacity/fill adjacent, 16 px glyphs in 24 px hit areas, tooltips on every lock. | Removes an unexplained control from the most-used panel. | plate 4 |
| UX-013 | Layers footer | Eight 16 px icons in one row, no separators; disabled ones nearly invisible against the chrome. | Footer icons separated, enabled/disabled legible. | Destructive (delete) and additive (new layer) actions are 16 px apart with identical weight. | Group footer: fx/style · mask · adjustment · new/duplicate · delete, 4 px gaps, 24 px hit areas, tooltips with shortcuts. | Fewer wrong clicks; legible affordances. | plate 4 |
| UX-014 | Status bar | Permanent `Trace JSON` pill and `RAM 7.1M Cache 0.0K Disk 0.0K`. | No developer telemetry in the interface. | Shipping debug chrome signals “unfinished product”, and it steals the widest status segment. | Hide behind F12 (the tracer HUD already exists); in the default build show file size/profile instead. | Perceived maturity; room for useful status. | plate 1, plate 6 |
| UX-015 | Status bar | `94.3 %` · `1200 x 800 px · RGB Color · 8 bit · 1L` · `X 433 Y 168` · `Created replay`, then a wide empty gap. | Zoom, `Doc: 1.3M/6.5M`, tool hint. | `1L` is cryptic, there is no file size or profile, and the message has no timeout. | `1 layer`; add file size and profile; message area with 2 s timeout in a distinct colour; zoom +/-/Fit cluster. | The status bar becomes a trustworthy narration. | plate 6 |
| UX-016 | Menus | File = 24 rows / 842 px; Window = 34 rows; 429 of 665 catalogue entries have no command; grey text at 2.9:1. | Short menus, grey only what the context forbids. | The menus are the product's map, and two thirds of the map is grey: a first-time user concludes the app is broken rather than unfinished. | Keep dead entries (honest), but group them (“Not implemented yet” separator), raise disabled contrast to ≥3:1, add icons for the 10 most used commands, and add a command search (Ctrl+F) that says “not available yet — planned”. | Menus become a readable roadmap instead of a graveyard. | plate 2, `menu_01.png` |
| UX-017 | Menus | Checkmark in the far-right column, after the shortcut text. | Checkmark in a left gutter. | The checked state is hard to scan and competes with shortcuts; users cannot see at a glance which panels are open. | Left gutter 16 px for checkmarks/radio dots; shortcuts stay right. | Faster state reading in Window/View menus. | plate 2 |
| UX-018 | New Document dialog | Field widths 340/240/296 px; half the dialog is an empty “Recent: None yet” box; `Color Mode` value drawn in disabled grey inside an enabled field. | Visual preset tiles, category tabs, aligned fields. | The dialog looks unfinished and asks for numbers a beginner does not have. | Preset tiles with aspect thumbnails; one label column; equal field widths; fill the Recent area with thumbnails or remove it; render available values in primary text. | A first document can be created with confidence in one step. | plate 3 |
| UX-019 | Colour picker dialog | “Add to Swatches” text runs under the Cancel button; the hex field is clipped at the panel edge. | Contained, aligned dialog. | A visible layout collision in a primary dialog signals low quality more than any styling choice. | Two-column footer (swatches action left, Cancel/OK right); hex on its own full-width row; 11 px minimum labels. | Credible dialog; no clipped text anywhere. | Evidence C |
| UX-020 | All modal dialogs | Opening New Document, Image Size, Liquify or the picker replaces the canvas with opaque black. | Scrim over a visible canvas. | The user loses the image they are configuring; for Image Size/Liquify the preview relationship is broken. | 60 % black scrim over the live canvas, dialog with 12 px shadow and 1 px border; keep the preview visible where the dialog has one. | The user keeps context and can judge live previews. | plate 3 |
| UX-021 | Document tab | `×` sits left of the name; no `+` button; no dirty dot; 12 px metadata (`@ 94.3% (Background, RGB/8)`) inside a 24 px tab. | Close on the right, `+` at the end, tooltip on the tab. | Unusual close position causes mis-clicks; metadata at 12 px is hard to read; the tab is a dead end (no context menu). | Close on the right, `+` at the tab bar end, dirty dot before the name, right-click tab menu (Duplicate, Close Others, Reveal in Explorer). | Familiar tab behaviour; fewer accidental closes. | Evidence A |
| UX-022 | Canvas | No rulers, no scrollbars, no border or shadow; the document floats on `#282828`. | Rulers, scrollbars, shadow, mid-neutral surround. | Users cannot measure, cannot tell where they are in a large document, and the artwork has no physical separation from the workspace. | Mid-neutral surround `#3A3A3C`, 1 px border + 12 px shadow, 20 px rulers with drag-out guides, overlay scrollbars. | The document reads as an object with bounds and position. | plate 1 |
| UX-023 | Empty state | Two pill buttons, “or drop an image here”, then a 12 px plain-text recent list with no thumbnails or paths. | Visual start screen with presets and templates. | The coldest possible first impression: no preview of what the app can open, no sense of “my work is here”. | Recent items as 96 px cards (thumbnail, name, size, date); preset tiles for common sizes; keep the drop target. | The product looks like it remembers the user's work. | Evidence E |
| UX-024 | Global tokens | Panels `#535353` are lighter than the canvas surround `#282828`; disabled/secondary text 2.6–2.9:1. | Dark dock `#252525`, mid canvas `#474747`, secondary text 5.7:1. | Inverted hierarchy flattens the workspace and the low-contrast grey makes disabled text both unreadable and unskippable. | Adopt the token set in section F (panels `#252526`, surround `#3A3A3C`, secondary `#B4B4B8`, disabled `#8A8A8E`). | One change that lifts every screen at once. | plate 1, plate 6, §2 |
| UX-025 | Buttons and states | Dialog pills (outlined/filled) vs flat square toolbar buttons; no pressed state observed; hover only 3 % lighter. | One button language, clear hover/press. | Controls do not feel like they belong to the same product or respond to the pointer. | Single button component (28 px, radius 8, primary/secondary/ghost/danger), 120 ms hover, visible pressed state, 2 px focus ring. | The interface feels responsive and coherent. | plates 3, 5 |
| UX-026 | Labels and abbreviations | `1L`, `Px/Adj/Grp`, `File:`, two gauge circles, rail glyphs without names. | Everything labelled or tooltipped. | Every unexplained token is a question the user cannot answer inside the app. | Ban orphan abbreviations: expand, or tooltip on hover of the exact control. | Removes the “what is that?” class of friction entirely. | plates 1, 4, 5, Evidence B |

---

## E. Prioritised improvement backlog

### P0 — Essential (confusing or obstructive)

1. **UX-001 Tooltips and tool identity** everywhere (tools, icon buttons, dock rows).
2. **UX-002 Active tool state** with real accent.
3. **UX-024 Token hierarchy**: panel/canvas/text contrast set; disabled ≥3:1.
4. **UX-010 Layers**: content thumbnails, checkerboard, selected-row highlight.
5. **UX-005 Sliders** that look like sliders.
6. **UX-019 Colour picker** overflow fixed.
7. **UX-020 Dialog scrim** instead of opaque black.
8. **UX-014 Developer telemetry** behind F12.

### P1 — High value

9. UX-003 flyout marker only on grouped slots; UX-004 family separators.
10. UX-006 options-bar grouping, labels, overflow; UX-007 numeric field typography.
11. UX-008 dock proportions (compact colour, Layers ≥200 px).
12. UX-009 one tab-stack component for all dock groups.
13. UX-011 filter chips out of the default view; UX-012 label `Fill`; UX-013 footer grouping with 24 px targets.
14. UX-015 status-bar content (layer count, file size, profile, timed message, zoom cluster).
15. UX-016 menu presentation of unimplemented entries + command search.
16. UX-021 document tab anatomy; UX-022 rulers/scrollbars/canvas shadow.
17. UX-023 empty-state cards; UX-025 single button/state system; UX-026 no orphan abbreviations.
18. Focus rings, keyboard traversal, overlay scrollbars in panels.

### P2 — Polish

19. UX-017 checkmark gutter; UX-018 New Document preset tiles and alignment.
20. Type scale and weight hierarchy (11/12/13/15/20; 400/500/600); tabular numerals.
21. Menu row height 24 px; 8 px spacing scale applied to dock, options bar, dialogs.
22. Chevron rotation, pressed states, 120 ms hover transitions.
23. Toast notifications for completed work; warning colour for errors; undo/redo status message.
24. Dialog transition consistency and 24 px padding rule.

### P3 — Nice to have

25. Workspace presets and panel arrangement persistence.
26. Panel float/dock beyond the current dead entries.
27. Animated flyouts, group expand animation, transform-handle refinements.
28. A second theme once the dark theme is finished.

---

## F. Design system recommendations for CPhoto

CPhoto should keep its own identity (Inter + Lucide + Photoshop-ish density) and fix the tokens that make it feel unfinished. The system below is derived from the measurements in §2 and from what works in Photopea, without copying its palette.

### F.1 Colour tokens

| Token | Value | Use |
|---|---|---|
| `bg.app` | `#1E1E20` | Window background behind everything |
| `bg.panel` | `#252526` | Dock bodies, menu popups, options bar |
| `bg.panelHeader` | `#2D2D30` | Group headers, tab strips, title bars |
| `bg.field` | `#3A3A3C` | Inputs, dropdowns, combobox wells |
| `bg.canvas` | `#3A3A3C` | Canvas surround (lighter than panels, by design) |
| `bg.hover` | `#35353A` | Hover on panel rows and buttons |
| `bg.active` | `#2B2B30` | Pressed state, active group header |
| `border.subtle` | `#3A3A3C` | Panel edges and separators |
| `border.strong` | `#4A4A4E` | Focused field, dialog edge |
| `text.primary` | `#E8E8E8` | Labels, values, menu items |
| `text.secondary` | `#B4B4B8` | Units, hints, metadata (≥6:1) |
| `text.disabled` | `#8A8A8E` | Disabled items (≥3:1, never interactive) |
| `accent` | `#378EF0` | Active tool, focus ring, selection, primary button |
| `accent.soft` | `rgba(55,142,240,0.18)` | Active tool tile, selected tab |
| `selection.row` | `#2B4A6B` | Selected layer/row background |
| `warning` | `#E0A030` | Errors and destructive confirmations |
| `checker` | `#5A5A5E` / `#454547` | Transparency checkerboard, 4 px squares |

Rule of one accent: the accent appears only on the active tool, the focus ring, the selected row/tab and the primary dialog button. Anything else uses neutrals.

### F.2 Typography

| Role | Size / weight | Notes |
|---|---|---|
| Dialog title | 15 / 600 | One per dialog |
| Section / group header | 12 / 500 | Uppercase tracking 0.02em optional |
| Body, menu item, button | 13 / 400 | Menus 13/400, checked item 500 |
| Panel row, tab | 12 / 400 | Layer names 12/400, selected 12/600 |
| Micro label, unit | 11 / 400 | Never below 11 px |
| Numeric values | 12 / 400 tabular | Right-aligned; suffix outside the field |
| Empty-state headline | 20 / 600 | With a 13/400 subtitle |

### F.3 Spacing, sizes, rhythm

- Scale: **2, 4, 8, 12, 16, 24, 32**. Every gap, padding and control offset uses one of these.
- Heights: 20 chip · **24 field/control** · **28 button** · **32 group header** · 26 layer row · 24 tab.
- Icon sizes: 16 glyph in 20 box (menu, footer), 20 glyph in 28 box (toolbar), 24 glyph in 32 box (rail).
- Hit areas never below 24x24, regardless of glyph size.

### F.4 Component rules

**Panel group**: header 32 px (`bg.panelHeader`, title 12/500, chevron 16 right-aligned), tab strip 24 px if tabbed, body 8 px padding, 1 px `border.subtle` bottom. Groups are tab stacks; collapse is a chevron, not navigation.

**Toolbar slot**: 28x28, radius 6, icon 20 centred. Rest transparent; hover `bg.hover`; active `accent.soft` + 2 px accent left/top edge + white icon; pressed `bg.active`. Flyout marker: 4 px triangle bottom-right, only on grouped slots, outside the 20 px glyph box. Family separators: 1 px `border.subtle`, 8 px vertical margin, spanning the column.

**Options bar**: 32 px tall, groups separated by 1 px 20 px-tall rules with 8 px margins. Each group starts with a 12/500 label only if the control is not self-describing. Numeric field: 24 px tall, `bg.field`, value right-aligned tabular, unit outside at 11 px `text.secondary`. Slider: 4 px track, filled portion accent, 12 px handle, 24 px hit height, 60–120 px wide.

**Buttons**: 28 px tall, radius 8, padding 0/12. Primary = accent fill, white 13/500 text. Secondary = `bg.field` + 1 px `border.strong`. Ghost = transparent, text only. Danger = `#C8443C`. Disabled = 40 % opacity, no hover, not focusable.

**Layer row**: 26 px, thumbnail 24x24 with checkerboard, name 12/400 (600 when selected), eye 16 at left gutter, lock 12 right. Selected: `selection.row` + 2 px accent left bar. Hover: `bg.hover`.

**Dialog**: 24 px padding; title 15/600 with 16 px below; label column 96 px right-aligned to a single field column 200 px wide (240 for text); footer right-aligned with 8 px gaps, primary last; scrim 60 % black over a live canvas; Enter = primary, Esc = cancel, Alt = reset.

**Menu**: row 24 px, 12 px horizontal padding, 16 px left gutter for checkmarks/radio, icons 16 px at x=24, label 13/400 at x=48, shortcut 11/400 `text.secondary` right-aligned, separators 1 px with 4 px margin, submenu chevron right, max height 70 % of window with scroll.

### F.5 State matrix

| State | Background | Text | Borders | Notes |
|---|---|---|---|---|
| Rest | `bg.panel` / transparent | `text.primary` | none | — |
| Hover | `bg.hover` | `text.primary` | none | 120 ms ease-out |
| Active/pressed | `bg.active` | `text.primary` | inset 1 px `#00000055` | — |
| Selected | `selection.row` | `text.primary` (600) | 2 px accent left bar | Layer rows, tabs |
| Focus | unchanged | unchanged | 2 px `accent` inset ring | Keyboard only (`:focus-visible`) |
| Disabled | unchanged | `text.disabled` | none | No hover, no focus, tooltip still available with “not available yet” |
| Error | `warning` 12 % tint | `text.primary` | 1 px `warning` | Persist until dismissed |

---

## G. Development roadmap

### Wave 1 — Quick wins (about one week; no layout redesign)

| Item | Change | Acceptance criteria |
|---|---|---|
| Tooltips (UX-001) | Tooltip component + tool/button metadata | Hovering any tool for 500 ms shows name, shortcut and description; the status bar shows the same string; measured delay 400–700 ms |
| Active tool (UX-002) | Accent tile + edge | At 100 % scale the active tool is identifiable in a 1 s glance; it is the only accent in the toolbox |
| Tokens (UX-024) | New palette applied | Panels `#252526`, surround `#3A3A3C`; secondary text ≥4.5:1, disabled ≥3:1, verified by the same sampling method used in §2 |
| Sliders (UX-005) | Track 4 px, 12 px handle | Every slider in the options bar and Properties is recognisable as a slider at 100 % and draggable across its full width |
| Dev chrome (UX-014) | Telemetry behind F12 | Default build shows no `Trace JSON`, RAM/cache/disk text; F12 restores all of it |
| Picker overflow (UX-019) | Footer/field layout | No text overlaps or clipping at 100 % and 150 % scale |
| Dialog scrim (UX-020) | 60 % scrim, live canvas | Canvas remains visible behind New Document, Image Size, Liquify and the picker |
| Layer thumbnail (UX-010a) | Render content thumbnail | A photograph layer shows its content; a transparent layer shows the checkerboard |

### Wave 2 — Structure (two to three weeks)

| Item | Change | Acceptance criteria |
|---|---|---|
| Dock (UX-008, UX-009) | Tab stacks, compact colour, resizable groups | Every group is reachable in one click from its tab; Layers always ≥200 px; divider drag resizes with a resize cursor |
| Selected layer (UX-010b) | Row tint + accent bar | The active layer is identifiable from any screenshot without reading names |
| Layers chrome (UX-011, UX-012, UX-013) | Chips to panel menu, `Fill` labelled, footer grouping | No unexplained abbreviations; every footer icon has a tooltip; delete is visually separated |
| Options bar (UX-006, UX-007) | Groups, separators, overflow, field typography | Each tool's bar reads in ≤4 groups; no control is unlabelled; units outside fields |
| Status bar (UX-015) | New content model + zoom cluster | Shows zoom control, size, mode, layers, file size; message expires after 2 s; no debug text |
| Canvas (UX-022) | Rulers, shadow, scrollbars | Rulers show document coordinates; scrollbars appear when the doc exceeds the viewport; document has a visible edge |
| Tab (UX-021) | Close right, `+`, dirty dot | Standard tab behaviour; middle-click closes; right-click menu present |
| Menus (UX-016, UX-017) | Disabled grouping, checkmark gutter, command search | Dead entries grouped under a labelled separator; checkmarks in a left gutter; Ctrl+F finds a command and states availability |
| Empty state (UX-023) | Recent cards + preset tiles | Recent items show thumbnail, name, date; one click opens |

### Wave 3 — System (ongoing)

| Item | Change | Acceptance criteria |
|---|---|---|
| Button/state system (UX-025) | One component, four variants | No pill buttons outside dialogs; every control has hover/press/focus/disabled states |
| Labels (UX-026) | No orphan abbreviations | A text search of the UI finds no abbreviation without a tooltip |
| Typography and spacing | 11/12/13/15/20 scale, 2/4/8/12/16/24/32 spacing | Spacing audit on each panel shows only scale values |
| Keyboard and focus | Focus ring, tab order, shortcuts surfaced | Tab traversal visible on every focusable control; tool shortcuts shown in tooltips |
| Workspace presets (P3) | Save/restore arrangement | Two presets can be saved and restored across launches |

### Sequencing note

Waves 1 and 2 do not depend on the missing 429 commands, and they are the cheapest way to change how mature CPhoto looks: tooltips, tokens, active-tool state and the dialog scrim together account for most of the difference visible in plates 1–3.

---

## H. What has been implemented since this audit

A first pass of the recommendations above has landed in `src/` (`build.bat` and `build.bat check` green). It is a visual/theme pass, not a feature port: the dead menu entries counted in section 2 are untouched.

| Change | Where | Audit ids it closes |
| --- | --- | --- |
| Third theme `THEME_PHOTOPEA` (`Photo`), now the default on start, with the palette read off the reference pixels (`obj/ux-audit/raw/pp_workspace_wide.png`, 1440×900): the bars and the tool strip are the light `#474747`, the workspace surround and the panels the dark `#252525`, panel inputs `#474747`, icons `#c6c6c6`, the active tool and the selected panel tab the grey chip `#5d5d5d`, accent `#735cff`. This corrects the first attempt, which had the relationship inverted (dark bars, light canvas). Pro Dark and Pro Medium are still in Window ▸ and Preferences ▸ Color Theme. | `src/ui.h`, `src/ui.c` (`tokens_for`, `theme_label`), `src/app.c`, `src/app_menus.c`, `src/gui_menu.c`, `src/gui_dock.c`, `src/gui_live.c`, `src/gui_dlg_prefs.c` | UX-001…UX-006, the whole contrast set |
| Chrome geometry, 1:1: menu bar 30 → **32 px**, options bar 40 → **32 px** (63 px of top chrome together), toolbox 72 → **34 px** single column of 26 px tiles on a 33 px pitch, right rail 40 → **24 px**, layer row 32 → **26 px**; dock stays 300 px, tab 30 px. | `src/app.c`, `src/app.h`, `src/gui_tools.c` | UX-013 |
| The tab strip is dark with only the tab chip light, panel cards are the panel grey `#252525` (they were `#2b2b2b`, a separate card colour), and the selected panel tab is the same `#5d5d5d` chip as the active tool — before this it filled with the panel colour and was invisible. | `src/gui_status.c`, `src/ui.c` (`ui_tab`), tokens | UX-007, UX-009 |
| Side-by-side evidence of the pass: `docs/ux-audit/pair_07_1to1.png` (reference left, CPhoto right). | | |
| **Panel icons**: each dock tab names a Lucide glyph (`DockTab.icon`); the collapsed panel headers draw it before the label (Properties, Character, Navigator, History, Brushes …), as the reference does. | `src/gui_dock.c`, `assets/icons/*` | UX-009 |
| **Menus and filters verified, not rebuilt**: the tree is already the generated Photoshop catalogue (`src/menu_catalog*.c`, 800 entries with nested paths) and `gui_menu.c` already renders submenus at up to four levels with aim-triangles, keyboard walking, scrolling and a Help ▸ search field. Filter ▸ Blur opens its 11 rows and Filter ▸ Blur ▸ Motion Blur opens a working dialog (mode, angle, distance, Quality). `src/filters.h` defines ~60 filter kinds (blur, sharpen, noise, pixelate, distort, render, stylize, other, plus liquify and the photo/gallery set). Measured on the capture, every Blur row's text is `#e8e8e8` (232) — enabled; the earlier impression that they were greyed was wrong. | no code change needed | UX-014 |
| Status bar: the `Trace JSON` button and the `RAM / Cache / Disk` line appear only with the tracer HUD (F12); the document summary reads `1 layer` instead of `1L`. | `src/gui_status_jobs.c` | UX-011, UX-012 |
| Dialogs use a light scrim (`rgba(0,0,0,60)`, ≈24 %) instead of `rgba(0,0,0,110)`, so the document stays readable behind New Document, Image Size and the colour picker. | `src/gui_dialog.c`, `src/app_image.c` | UX-020 |

### Second 1:1 pass (structure)

| Change | Evidence |
| --- | --- |
| **The dock is one contiguous column**: the rail now takes the dock's own fill (`t.dock`, `#252525`) instead of `chrome`, so there is no seam between rail and panels; the rail's buttons are 22 px on a 34 px pitch with the shared `#5d5d5d` chip for an open group, and only the canvas side keeps its 1 px edge. Measured on the capture: every pixel between x 1250 and 1300 at y 500 is `#252525` — no light band. | `obj/ux-audit/raw/final_dock/f004.png` |
| **Panel headers are 26 px** (were 28), with the chevron and menu offsets moved up 1 px; the collapsed headers keep their icon and label at the new height. | `final_dock/f004.png`, `chopen/f005.png` |
| **The document is framed**: `app_draw_doc_border` draws a 1 px `#141414` edge around the page, clipped to the canvas. Measured: the white page starts at x 54 with `#141414` at x 53, and at y 120 with `#141414` at y 119. | `final_dock/f004.png` |
| **Tooltips**: a new `ui_tip`/`ui_draw_tip` pair in `ui.c` shows a delayed (450 ms) label for the tool rail, the dock tabs, the collapsed panel headers and the panel rail; while the delay runs the frame callback invalidates the window so the label appears without another mouse event. Visible on the capture: “Clone Stamp Tool (S)” beside the rail. | `final_dock/f004.png` |
| **Option-bar control metrics**: `gui_field_at` fields are 26 px tall in the 32 px bar (measured on `pp_workspace_wide.png`: the control box runs y 34..59) and their gap goes 12 → 8 px. | `final_dock/f004.png` |
| Submenus and filters re-checked after the change: Filter ▸ Blur still opens its 11 rows with chevrons and the accent highlight. | `final_filter2/f006.png` |

Still open for a true 1:1:

- **Option-bar field widths, not just heights.** Photopea sizes each control to its content; CPhoto still uses per-call constants (`S(u,76)`, `S(u,150)`, `S(u,64)` …). No reliable reference measurement exists for Photopea's brush bar — its capture (`pp_brush.png`) is squeezed by the advertising column — so the widths were left alone rather than guessed.
- The rail is still laid out as its own 24 px rect that shares the dock's fill; Photopea's rail and panel bodies are one flex column, so a future refactor should merge the two rects rather than match their colour.
- **Pre-existing dock bug, not from this pass**: driving the dock with the audit's coordinate replay can leave a group drawn twice (a collapsed row plus its open header with no body). It reproduces with the header height set back to 28 px and on the earlier build, so it is in the group open/close path, not in this geometry work. Captured in `obj/ux-audit/raw/final_geo/f035.png` and `bisect28/f040.png`.
- From the earlier backlog, still untouched: the options-bar *grouping* rules, and the dead-entry product gaps.

**Corrections to the first edition of this report**, made after reading the code: the sliders are a 3 px track with a **12 px** knob (measured again on the capture), not a 6 px knob, so only their colour is wrong; the dialog scrim was already translucent (`rgba(0,0,0,110)`), not opaque — it only *looked* opaque because the canvas underneath is `#282828`; and the `1 px track` claim in the matrix is withdrawn. No other finding changed.

## Limitations of this audit

- Interaction was scripted through CPhoto's replay path at fixed coordinates, so states requiring free-form dragging (marquee, lasso, layer reorder, panel divider drag, guide dragging) were not exercised. Where those matter, the matrix says “not reached” rather than guessing.
- Text entry on canvas, shape editing, masking workflows, undo/redo on canvas, open-a-real-image and multi-document behaviour were not reached; Workflows D, E and F were therefore evaluated mainly at the level of tool selection, option bars and dialogs, not on-canvas manipulation.
- Keyboard-only navigation was tested only with Tab presses; no focus ring became visible in the captures, but this audit cannot prove that none exists — it is reported as a finding about what the user can see, not about the implementation.
- Photopea was inspected in a 1440–1600 px browser with its advertising column present; that column visibly reduces the dock area and is noted as a Photopea trade-off rather than an advantage for CPhoto.
- Contrast values are computed from captured sRGB pixels against the captured background of each element; a window-level colour profile could shift them a few percent, but the 2.6 vs 5.7 ratio difference is far beyond that margin.
- Photopea's visible tooltip was not captured as an image; its tool names and shortcuts were read from the running editor's accessibility tree (for example “Move Tool (V)”), so the comparison rests on the availability of that information, not on a screenshot of a tooltip.
- No source code was read for this report, and no claim is made about why any behaviour occurs, only about what a user sees.

