# AGENTS.md

Win32 **x86** DLL built as `H4CN.asi`: an ASI plugin that inline-hooks 7 font functions and the
window procedure in HoMM IV `heroes4.exe` (2003 Complete) so text renders / measures / wraps
GBK-aware, Chinese displays, and edit boxes accept keyboard/IME text. It also carries the four
`Heroes4GL` mod exports, so the same binary drops in as `mods\H4CN.mod`.
Host tests run with `-Test`; there is no CI or package manager.

Sources are Google C++ style (`.cc`/`.h`, `clang-format --style=file`, 80 columns, `kCamelCase`
constants, `PascalCase` functions, `snake_case` variables).

| File | Role |
|---|---|
| `game_types.h` | game structs, `static_assert`-locked layouts |
| `game_addrs.h` | every absolute address + each hook's expected prologue and length |
| `inline_hook.*` | prologue check, patch, trampoline, restore on detach (the 7 font hooks fully replace, so they pass `orig=nullptr`; the window-procedure hook keeps a trampoline) |
| `diagnostics.*` | `OutputDebugStringA` + `plugins\H4CN.log`; startup summary logged every run; opt-in `[general].perf_log` self-timing slots (one summary line per 2048 calls per hook) |
| `config.*` / `font_profile.*` | H4CN.toml (`toml++`): channel switches + `[render]` (backend, supersample, ascii_original, boldness; all per-font overridable) + per-profile face/cell overrides. A profile is `b<base_line>-h<original height>-u<unknown_10>`. |
| `render_backend.h` / `raster_gdi.cc` / `raster_dwrite.cc` | the `Rasterizer` seam: `FontContext` owns caches + the engine-independent post-processing (box downsample → boldness → 4-bit quantise → baked shadow → ink box); a backend turns a code into metrics + a supersampled 0..255 coverage grid. GDI = v3.1.0 TextOut/DIB; DirectWrite = `IDWriteBitmapRenderTarget1` grayscale glyph runs (premultiplied alpha channel is the coverage). Chosen per font profile via `[render].backend`. |
| `font_cache.*` | `FontContext` per (face, rendered size, supersample, boldness, backend), advance + pixel caches, profile→context memo (lock-free fast path after the profile lookup), per-context recursive lock; records each font's original height before `PatchFontMetrics` overwrites it |
| `blit.*` | `GlyphRouter` (original-bitmap vs GDI per char, the shared `Advancer`) + 4-bit alpha → RGB565 blend + `DrawLine` |
| `wrap.*` | line breaking (`WrapText`) via the `Advancer` interface, no game memory — unit-tested |
| `text_edit_model.*` | pure GBK-aware insert/backspace/delete/caret-boundary model — unit-tested |
| `text_input.*` | the window-procedure hook: routes printable `WM_CHAR` and `WM_IME_*` results into the focused `t_text_edit_window`, keeps at least one editable row when the substitute line height exceeds the box, invokes the change handler, and makes Backspace/Left/Right/Delete character-aware |
| `hooks.*` / `main.cc` | the 7 font hooks + `InstallTextInputHook()`; one-shot `Initialize()` from `DllMain` + the `zk` export, restore on detach, and the four `Heroes4GL` mod-export stubs |

## Build

```powershell
./build.ps1 -Config Debug            # or -Config Release, -DeployDir '<game dir>\plugins', -Clean
./build.ps1 -Config Debug -Test      # additionally builds + runs the WrapText/Config/text-edit host tests (ctest)
```

`-DeployDir` copies `H4CN.asi` into the ASI loader's `plugins\`; `-ModDir '<game dir>\mods'` copies
the same binary as `H4CN.mod` for the `Heroes4GL` loader. Install one host copy, not both.

`build.ps1` does the three things that are easy to get wrong: locates VS via `vswhere`, enters the
**x86** developer environment (`Enter-VsDevShell -DevCmdArguments '-arch=x86 -host_arch=x64'`), and
prepends the VS-bundled cmake/ninja to `PATH` — a stray `cmake.exe` resolved first from `PATH`
(e.g. Strawberry Perl's) dies with `0xC000007B` (bad image). It then runs
`cmake --preset x86-<cfg>` / `cmake --build --preset x86-<cfg>` (`CMakePresets.json`, Ninja,
`architecture.strategy: external`). Output: `out/build/x86-<cfg>/H4CN.asi`, always a 32-bit PE —
`heroes4.exe` is 32-bit, and `game_types.h`'s `static_assert` values fail an x64 compile on purpose.

CRT is the default `/MD` (and `/MDd` for Debug): **Release needs the VC++ 2015-2022 x86
redistributable on the player's machine, and the Debug `.asi` cannot load without VS installed —
never ship Debug.**

If an incremental build ignores a header/`version.h` change ("ninja: no work to do"), the
`.ninja_deps` database lost the `/showIncludes` entries (happens when a bad PATH `ninja`/`cmake`
compiles objects outside `build.ps1`): check with `<VS>\...\Ninja\ninja.exe -C out/build/x86-<cfg>
-t deps CMakeFiles/H4CN.dir/<obj>` (`#deps 0`), fix with `./build.ps1 -Config <cfg> -Clean`.

## Verify (only loop that exists)

Copy `H4CN.asi` into your game folder's **`plugins\`** (`-DeployDir` does it on every build) and run
the game. The loader is Ultimate ASI Loader (`version.dll` proxy); its `version.ini` sets
`LoadPlugins=1` **`LoadFromScriptsOnly=1`**, so it scans **only the `plugins\` subfolder** — the game
root is the wrong place and `Mp3dec.asi` there is *not* a loader plugin, it is the game's own Miles
Sound System MP3 decoder (loaded by `Mss32.dll`). The `.asi` suffix in CMakeLists is for the loader's
scan pattern, nothing to do with `Mp3dec.asi`. Check: multi-size UI on one screen, combat labels
(draw_to_rect), mission briefing / story text (wrap), scrollable text windows, popups, mixed CN+EN
text, number abbreviations. Proof-of-life: `plugins\H4CN.log` gets one summary line per run
(`7/7 font hooks installed`), `text input hook installed (keyboard + IME)`, and
`font profile bB-hH-uU (...) -> '<face>' cell K px ssN boldX` per resolved profile.
Optionally place `H4CN.toml` (schema: `H4CN.example.toml`) in `plugins\` — face/cell overrides and
channel switches; a broken file must only log and fall back to defaults.

## Hard constraints

- Every address in `game_addrs.h` is an absolute VA valid for **that one exe build**. Confirm against
  IDA (`heroes4.exe.i64` of the 2003 Complete exe) before adding or changing one.
- A hook's byte length **must end on a real instruction boundary**: the trampoline re-executes a
  verbatim copy of those bytes and then jumps to `addr + len`, so a partial instruction makes it run
  the following jump as operand bytes. The length is pinned together with the prologue in each
  `HookTarget` (0x71BD50→7, 0x71BDE0→6, 0x71BE40→8, 0x71C100/0x71C7F0/0x71C900→7 SEH,
  0x71C5E0→5). Check the prologue in IDA before hooking anything new.
- `InstallInlineHook` compares the prologue bytes and **refuses to patch on mismatch**, so a wrong
  exe shows mojibake instead of corrupting code. Keep that behaviour. All 7 hooks fully replace the
  original and pass `orig == nullptr` (the old `kFontWrapTextMm` delegation to the stock width search
  was replaced by `WrapTextOptimal`); an unused trampoline is only a way to run stale machine code.
- Hook signatures mirror the game's `__thiscall` methods by being `__fastcall` with an unnamed second
  `uint32_t` (EDX) parameter. Do not "clean that up".
- Line breaking lives in exactly one function, `WrapText` in `wrap.cc`, used by `HookFontWrapText`
  (0x71C100), `HookFontDrawToRect` (0x71C7F0), `HookFontGetWrappedHeight` (0x71C900) and, through
  `WrapTextOptimal`, `HookFontWrapTextMm` (0x71C5E0). If those ever disagree, the game's scrollbar
  init gets a zero scroll range → integer divide-by-zero crash. Never re-grow a second copy of the
  wrap logic; build new search behaviour on top of `WrapText`, not beside it.
- Measurement must not rasterize: `FontContext::Advance` (used by get_width / get_column /
  wrapping / height) only reads the advance table, ASCII is primed at context creation, and
  `GetGlyph` is the only path that runs GDI text output. Re-unifying them re-introduces the bug this
  split was made to fix.
- `GlyphRouter` (`blit.*`) is the single per-character decision of **original-bitmap vs GDI**. When
  `[render].ascii_original` (default true; per-font overridable) is on, printable ASCII 0x20–0x7E
  that the live `t_font` actually contains is drawn straight through the game's own
  `t_font_bitmap::draw_to @0x71B820` (intact — it is *not* one of the seven hooks), a pixel-identical
  stock blit; the substitute faces are Chinese fonts whose Latin glyphs are the weak point. The range
  is contiguous (`glyphs[ch - first_char]`; observed first_char 0x1F, count 225 → whole 0x20–0x7E
  present at every size), but the router still re-checks it and falls back to GDI if a code is absent.
  The router is BOTH the `Advancer` the width/column/wrap/height hooks measure with AND what
  `DrawLine` draws with, and the kept-glyph advance (`margin_left+width+margin_right`, no first/last
  trim) is identical in both, so wrapping can never drift from layout (see the divide-by-zero rule
  above). Routing is per font profile only (`Config::AsciiOriginal`); it never enters the
  `(face, rendered size, supersample, boldness, backend)` context key, and does not affect GBK or supersample of
  GDI glyphs.
- One `FontContext` **per (face, rendered size, supersample, boldness, backend)**. The game mixes a
  dozen-plus font profiles (21 resources: Prose Antique 10..36, Script 14..20, Small Fonts 5..7),
  and two profiles that render identically may still share a context. A single
  global font + cache keyed by code only is the old design: it destroyed and rebuilt the font and
  emptied the whole cache on every size change.
- Never write into a buffer the game owns. `Line` is a `{ptr, len}` range; the old code temporarily
  NUL-terminated the caller's string, which is unsafe for `.data`/`.rdata` strings and shared buffers.
- The game uses the VC6 STL ABI. `game::Vc6String` / `game::StringVector` mirror it, and results are
  built with the game's own helpers (`0x5ABC70` clear, `0x440F50` insert, `0x401D30` assign,
  `0x401CE0` `_Tidy` — `_Tidy(&s, 0)` is the default-constructor idiom). Never hand a modern MSVC
  `std::string`/`vector` to game memory.
- A game font's identity *for this plugin* is the resource triple
  `(t_font+0x04 m_base_line, t_font+0x0C original m_height, t_font+0x10 unknown_10)`. The baseline is
  **not** a size and is not unique; Script.18 and Prose Antique 18 even share baseline 13 and height
  18, differing only in unknown_10. `font_profile.*` keys H4CN.toml's
  `[fonts.b<base>-h<height>-u<unknown_10>]` by it. Legacy numeric `[fonts.<baseline>]` keys still
  work and select every resource with that baseline, but the profile mapping takes priority. New
  profiles default the GDI cell to the original height + `default_bias` **0**, i.e. the resource's
  original height; a legacy numeric
  mapping keeps its old baseline-relative bias. Do NOT confuse any of these with the
  `get_font@0x875BC0` *request* sizes that binary-search `g_fonts`.
  `PatchFontMetrics` writes the configured render height into `font->line_height` (+0x0C) on
  every hook entry so unhooked paths (`t_text_window_paint`, `t_text_window_update_layout`)
  use the original cell height — gated by `[general].patch_line_height`. Do not write the
  rasteriser's intrinsic line height (DirectWrite adds lineGap, ~1.14x the em): fixed-height
  labels such as the combat stack counts then drop their whole line. The original
  `m_height` is captured once, before that first write, in the per-font registry in `font_cache.cc`;
  do not reconstruct it from the patched field or key a cache by baseline alone.
- Keyboard/IME input is owned by the window-procedure hook in `text_input.cc`. Do not route
  printable `WM_CHAR` or `WM_IME_COMPOSITION` results back to the stock `key_press`: its signed
  `char` parameter rejects GBK bytes >= 0x80 and its row check rolls every character back when
  `m_max_rows` is 0. The hook writes the focused `t_text_edit_window` through the game's own VC6
  string helpers and `set_text`, calls its change handler, and clips `m_max_rows` to at least 1.
  The window-procedure hook needs its trampoline; all other messages must reach the original
  `window_handler` unchanged. `t_text_edit_window` field offsets are IDB-calibrated and fake
  windows are rejected by vtable check before any field is touched.
- Glyph pixels are 1 byte per pixel: high nibble = foreground coverage, low nibble = a baked 1px
  down-right shadow, which is what the blitter's two blend passes consume. The ink bounding box is
  computed *after* the shadow is baked, and `BlitGlyph` visits only that box. RGB565 masks are read
  live from game globals `0xAAF0D8..0xAAF104` (falling back to the calibrated constants when unset).
- Glyph rendering is GDI into a DIB section whose `bits` pointer is read directly (no `GetDIBits`);
  `ANTIALIASED_QUALITY`, and `GB2312_CHARSET` only for the default face. The DIB and a second HFONT are
  sized for the profile's resolved supersample (`[fonts.bB-hH-uU].supersample`, else global
  `[render].supersample`, default 2 on this branch): the glyph is drawn at N× and each N×N
  box of per-sub-pixel coverage is averaged back to the 1× cell before it is quantised to the nibble,
  which recovers sub-pixel stroke positioning GDI cannot express on its own grid; `1` is the identity
  and reproduces v3.1.0 bit-for-bit. Only the bitmap is supersampled — `Measure`/advance/line height
  stay on the 1× font (which `Rasterize` restores on the shared DC). After the box downsample the
  1× coverage is optionally thickened by `[render].boldness` (0..2 px): whole passes are a 3×3
  max-dilation (+1 px each), the fraction blends toward one more, and only existing ink is spread so
  the background never greys. It is off by default and affects only GDI glyphs, not the original-.fon
  ASCII. The face and cell height come
  from H4CN.toml (`fallback_face` default `LiSu`, per-profile `[fonts.bB-hH-uU]` overrides). GBK bytes are
  converted with codepage 936 explicitly, so rendering does not depend on the system ANSI codepage.
- H4CN.toml is read **lazily on the first hooked call** (`EnsureConfigLoaded` in `config.cc`),
  never in `DllMain`, and a parse/type error degrades to defaults + one log line — never a crash. Only
  `config.cc` includes the single-header `deps/toml.hpp` (one TU).
- Links `gdi32`, `imm32`, `kernel32`, `user32` and `dwrite` (`user32` for `GetDC`/`ReleaseDC`,
  `imm32` for the IME composition result, `dwrite` for the DirectWrite rasteriser selected by
  `[render].backend`). Installation happens in
  an `InitOnceExecuteOnce`-guarded `Initialize()` run exactly once from `DllMain(DLL_PROCESS_ATTACH)`
  or from the `zk` export — a no-arg, no-return `extern "C"` dllexport for other injection tools
  (`GetProcAddress("zk")` after a manual map; once DllMain already ran it is a no-op, and `zk`
  recovers the module handle via `GetModuleHandleExW` when DllMain never did);
  `DLL_PROCESS_DETACH` restores the patched prologues *before* releasing GDI and caches. Keep it
  that way — no loader/injector in this repo, and no heavy work in `DllMain`. The one deliberate exception: `diagnostics.*` appends the startup summary to
  `H4CN.log` (a single best-effort `CreateFile`/`WriteFile`/`CloseHandle`, silently dropped on any
  error) so the file is always proof-of-life. Do not turn that into a general logging path that does
  disk I/O per frame.
- The `Heroes4GL` mod ABI (`mods\*.mod`) is satisfied by four `__stdcall` exports the loader resolves
  in `Mods::Load` and keeps the module only if **all four** are non-null: `GetName`, `GetMenu`,
  `SetHWND`, `LoadPackages`. They are pure no-op stubs (empty `GetName` string, `GetMenu` returns
  `nullptr`, `SetHWND`/`LoadPackages` do nothing) — the mod path still runs the real `DllMain`
  `Initialize()`, so hooks install identically to the ASI path. Match the loader's typedefs exactly
  (`__stdcall`; the `LoadPackages` callback is `__cdecl`). `GetMenu` collides with the `user32`
  prototype, so it is exported via `#pragma comment(linker, "/export:GetMenu=_H4cnModGetMenu@4")`
  aliases, not `__declspec(dllexport)`.

## Docs

Repo layout: sources and build config in `src/`, the annotated example config
`H4CN.example.toml` at the root, project docs under `docs/`. The debug link map
(`heroes4_debug.map`) is external reference material and is **not shipped with this repo**. Read and
edit docs here only:

- `docs/PROGRESS.md` — the single doc: reverse-engineering calibration (map↔exe version caveats, IDB
  traps, font/text_window/button clusters, un-hooked "system 2" §6) **and** the plugin
  implementation (§7 hook table with prologue bytes + lengths, module map §7.6, build/static-analysis
  commands §10). The old `doc.md` files were merged into it; its § numbers are unchanged. Read it
  before touching any address or struct layout.
- `docs/TODO.md` — every unfinished item with priority, evidence and how to verify. Status/tracking
  lives here, never in `docs/PROGRESS.md`.


## Conventions

- Commit messages: conventional prefixes (`fix:`, `feat:`, `refactor:`, `chore:`, `docs:`), English summary.
- Format before committing: `clang-format -i --style=file *.cc *.h` and check with
  `--dry-run -Werror`. The formatter lives at `<VS>\VC\Tools\Llvm\x64\bin\`.
- `clang-tidy` needs a compilation database (presets export one) **and** `--extra-arg=-m32`,
  otherwise it parses as x64 and every layout `static_assert` in `game_types.h` fails spuriously:
  `clang-tidy -p out/build/x86-debug --extra-arg=-m32 --quiet *.cc`.
- Sources and docs are UTF-8 without BOM; comments are English, docs are Chinese+English mixed. This
  pwsh console is GBK, so `Get-Content`/`Select-String` renders Chinese paths and text as mojibake —
  use the Read/Grep tools instead.
