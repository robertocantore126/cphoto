# Controlling cphoto from an LLM (MCP)

`cphoto` exposes its headless engine and live GUI over the [Model Context Protocol (MCP)](https://modelcontextprotocol.io/) using JSON-RPC 2.0 on stdin/stdout.

## Modes

### 1. Headless mode (`cphoto.exe --mcp`)
Runs a headless `Session` with no window and no blocking dialogs. Suitable for batch automation, CI, or editing files directly.

Example Claude Code / MCP client configuration:
```json
{
  "mcpServers": {
    "cphoto": {
      "command": "C:\\path\\to\\cphoto.exe",
      "args": ["--mcp"]
    }
  }
}
```

### 2. Live GUI attach mode (`cphoto.exe --mcp --attach`)
Start the GUI with `--llm-pipe` (or with the environment variable `CPHOTO_LLM_PIPE=1`) and it listens on the Windows named pipe `\\.\pipe\cphoto-mcp`. The pipe is off by default: while it is on, any process of your user can drive the editor. It takes one local client at a time and refuses remote ones. `--mcp --attach` forwards every MCP request to the open window on its UI thread, so you watch edits happen live and can take over at any time.

A call that arrives while you are dragging or have a dialog open is refused with an error saying so; try it again afterwards. `paint_stroke` uses its own tool, brush and colour and puts yours back.

```json
{
  "mcpServers": {
    "cphoto-live": {
      "command": "C:\\path\\to\\cphoto.exe",
      "args": ["--mcp", "--attach"]
    }
  }
}
```

Use `--pipe \\.\pipe\<custom-name>` to override the pipe name.

## Tools

| Tool | Purpose | Key Arguments |
|---|---|---|
| `doc_new` | Create a new blank document | `width`, `height`, `background` (`white`/`black`/`transparent`/`background_color`), `name`, `dpi` |
| `doc_open` | Open `.pcc`, `.psd`, `.psb`, `.png`, `.jpg`, `.bmp`, `.tif` | `path` |
| `doc_save` | Save to `.pcc`, `.psd`, `.png`, `.jpg` | `path` (optional if already saved), `jpeg_quality` |
| `doc_info` | Document dimensions, mode, depth, active layer, selection bounds, history position | *(none)* |
| `layers_get` | Full layer stack as JSON (bottom-to-top, with `id`, `kind`, `blend`, `opacity`, `parent_id`, `depth`, `locks`, `bounds`) | *(none)* |
| `layer_set` | Edit layer properties; every value is checked before any is applied, and the changes are one undo step | `index` or `id`, plus any of: `name`, `visible`, `opacity` (0–100 %), `fill_opacity` (0–100 %), `blend`, `clipped`, `order`, `active` |
| `commands_list` | List all engine commands and parameterized dialog operations with current `enabled` state and JSON `schema` | `enabled_only`, `prefix` |
| `command_run` | Run any command or parameterized dialog operation | `id`, optional `settings` object |
| `select_rect` | Rectangular marquee selection | `x`, `y`, `w`, `h`, `op` (`new`/`add`/`subtract`/`intersect`) |
| `select_ellipse` | Elliptical marquee selection | `x`, `y`, `w`, `h`, `op`, `aa` |
| `select_lasso` | Polygonal lasso selection | `points` (`[[x,y], ...]`), `op`, `aa` |
| `select_subject` | AI Select Subject | `op`, `aa`, `all_layers` |
| `select_object` | AI Object Selection | `box` (`{x,y,w,h}`) or `point` (`{x,y}`), `op`, `aa`, `all_layers` |
| `paint_stroke` | Paint a brush, pencil, or eraser stroke | `points` (`[[x,y]` or `[x,y,pressure 0..1]`), `tool`, `size` (px), `hardness`, `opacity`, `flow`, `spacing` (all %), `blend`, `color` (`"#RRGGBB"` or `[r,g,b]` in 0..255) |
| `undo` | Step backward one history state | *(none)* |
| `redo` | Step forward one history state | *(none)* |
| `history_get` | List all history states and current position | *(none)* |
| `render` | Render the composite, one `layer`, or a `region` as a downscaled PNG returned as an MCP image | `layer`, `region` (`{x,y,w,h}`), `max_dim` (default `1024`) |
| `ui_screenshot` | Capture the live GUI window as a PNG (requires `--mcp --attach`) | `max_dim` (default `1280`) |

Save work as `.pcc`. PSD and PSB are not a priority: opening or saving them may lose content.

## Parameterized Dialog Operations (`command_run`)

Dialog-based operations accept a `settings` object in `command_run` and share the same apply functions as the GUI dialogs. Call `commands_list` to inspect the live JSON schema for every operation.

The schemas are strict and enforced: every number has a `minimum` and `maximum`, choices are enums, and an unknown key, a wrong type or an out-of-range value is refused with the key named and nothing changed. Percentages are 0–100 (never 0–1), colours are `"#rrggbb"` or `[r, g, b]` in 0..255, and blend modes are snake-case keys (`normal`, `multiply`, `linear_dodge_add`, `pass_through`...).

Every filter (`filter.*`) and adjustment (`image.adjustments.<key>` on the pixels, `layer.adjustment.<key>` as an adjustment layer) is generated from the same parameter table its dialog or Properties panel is drawn from (`src/filters_params.c`, `src/adjust_params.c`), so the LLM sees exactly the dialog's settings and ranges. Per-channel or per-range values go in a nested object (`{"red": {"gamma": 1.4}}`); a setting that only applies in some modes (Lighting's `cone` for a spot light) is refused when its mode is not chosen. Examples:

- **Gaussian Blur**: `{"id": "filter.gaussianBlur", "settings": {"radius": 6.0}}`
- **Unsharp Mask**: `{"id": "filter.unsharpMask", "settings": {"amount": 80, "radius": 1.5, "threshold": 4}}`
- **Levels**: `{"id": "image.adjustments.levels", "settings": {"input_black": 20, "gamma": 1.2, "red": {"input_white": 240}}}`
- **Image Size**: `{"id": "image.imageSize", "settings": {"width": 1920, "height": 1080, "resample": true, "method": "bicubic"}}`
- **Canvas Size**: `{"id": "image.canvasSize", "settings": {"width": 2000, "height": 2000, "anchor_x": "center", "anchor_y": "center", "extension": "transparent"}}`
- **Fill**: `{"id": "edit.fill", "settings": {"contents": "color", "color": "#1e293b", "opacity": 90, "blend": "normal"}}`
- **Select Modify**: `{"id": "select.modify.feather", "settings": {"radius": 8}}`
- **Layer Style**: `{"id": "layer.layerStyle.dropShadow", "settings": {"color": "#000000", "opacity": 60, "distance": 12, "size": 16}}`

## Guarantees

- **No blocking dialogs:** Modal file pickers, new-document dialogs, and message boxes are suppressed during LLM calls and returned as structured JSON errors.
- **One call, one undo step:** whatever a call changes is a single history state; use `undo`, `redo`, and `history_get` freely.
- **Errors only when nothing happened:** a message the engine would have shown in a dialog is the call's error when nothing changed, and a `notice` in the result when something did.

## The contract gate (every build)

`build.bat` links a candidate `obj\cphoto-candidate.exe`, runs it with `--llm-selftest`, and only replaces `cphoto.exe` when it passes (`tests/test_llm_api.c` runs the same checks). The gate (`src/engine/llm_selftest.c`) fails the build when:

- a `FilterKind` or `AdjustKind` has no parameter table, or a table entry is not in the menu;
- a hand-written operation or MCP tool has no case in `src/engine/llm_selftest_cases.c` (its fixture, settings, and what it must do);
- a schema lacks ranges or limits, or an out-of-range value, wrong choice or unknown key is accepted;
- an operation is not exactly one undo step, does not change what it claims to, or undo does not restore the image;
- a table parameter leaves the output the same at both ends of its range and 3/8 of the way;
- a call changes the user's tool, brush or colours;
- a new dialog (a `...` menu entry) has no operation.

Checks that cannot hold say why in `ST_EXEMPT`, parameters that need another setting first get it from `ST_CONTEXT`, and the dialogs without operations are listed in `ST_DIALOG_DEBT`. All three only shrink: an entry nothing needs any more fails the build too. The report is `obj\llm_selftest.txt`.
