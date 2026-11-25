# SVRF Parser for C

A standalone C17 library and command-line tool for parsing Calibre Standard Verification Rule Format (SVRF). Use it to extract rule names, export syntax trees, format decks, or check references and supported operation contracts. Only the C standard library is required at runtime. It does not execute layout checks, evaluate Tcl, expand macros, or decrypt data.

## Build and test

Use CMake 3.21 or newer and a C17 compiler. Run the commands from the C project root. The two Release presets use separate build directories so you can switch compilers without deleting a cache. Python is optional for the build.

**MSVC:** use an x64 Native Tools Command Prompt or Developer PowerShell configured for x64. The preset uses `cl` and NMake from that environment.

```bat
cmake --preset msvc
cmake --build --preset msvc
ctest --preset msvc
cmake --install build/msvc
```

**GCC:** on Windows, use the MSYS2 **MSYS shell** with its own `cmake`, `gcc`, and GNU `make` on `PATH`. The preset uses Unix Makefiles and also works with that toolchain on Unix-like systems.

```sh
cmake --preset gcc
cmake --build --preset gcc --parallel
ctest --preset gcc
cmake --install build/gcc
```

The install step is optional. It stages just the CLI, static library, and [public header](include/svrf.h) under `build/msvc/package` or `build/gcc/package`. MSVC produces `svrfparser.lib`; GCC produces `libsvrfparser.a`. On Windows the MSYS GCC executable requires `msys-2.0.dll`; use the MSVC build for a Windows executable that does not require MSYS. Release tests check that the executable and archive do not embed local source or build paths. Do not distribute CMake caches or debug symbols.

For example, from PowerShell this prints `METAL.W.1` using the MSVC build:

```powershell
@'
LAYER METAL 10
METAL.W.1 { INTERNAL METAL < 0.1 }
'@ | .\build\msvc\svrfparse.exe --rules -
```

## Command line

Pass one or more files, regardless of extension. Use `-` for a deck on standard input or `--files-from LIST` for one filename per line (`--files-from -` reads the list from standard input). Options apply to subsequent inputs, so put them first. Use `--` before filenames that start with a dash.

| Output | What it writes |
| --- | --- |
| `--ast` (default) | One JSON syntax tree per successfully parsed input. |
| `--statements` | One JSON object per top-level statement. Use `--spans` with this or `--ast` to include node positions. |
| `--rules` | Rule check names in tree order, including nested checks. |
| `--summary` | One JSON object per input: status, diagnostic, rule, and protected-block counts. With validation, also includes `valid` and unresolved-symbol counts. |
| `--diagnostics` | A JSON array of diagnostics per input. Add `--origins` for source filenames and include stacks. |
| `--format` | Canonical SVRF, not a byte-for-byte rewrite of whitespace and comments. |
| `--profile` | Validates the input and prints its dialect and feature counts. |

Parsing alone never opens includes. It recovers where possible; `--strict` stops at syntax errors. Add `--validate` for include and semantic checks. A successful parse status does not mean the deck passed validation: check `valid` in the validation summary. The process exits nonzero on failed input or validation, or invalid usage. Add `--fail-on-warnings` to fail on any diagnostic, even after tolerant recovery.

The executable accepts file paths, not directories. To try **every file recursively**, including hidden files and names such as `a.15a`, `b.13a`, or `deck`, enumerate the directory in the calling shell:

```powershell
Get-ChildItem -LiteralPath .\decks -File -Force -Recurse |
    ForEach-Object { $_.FullName } |
    .\build\msvc\svrfparse.exe --summary --files-from -
```

Use `--output NEWFILE` before inputs to create a binary output file; it will not overwrite an existing file. Prefer a file input and `--format --output NEWFILE` when original line endings inside a TVF script or protected payload matter: Windows standard streams may translate newlines. Trees, rules, diagnostics, and formatted decks can reveal input data even without `--origins`. Use `--summary` for counts without source text or filenames.

## Validation

```text
svrfparse --validate --strict --run-directory decks --diagnostics decks/top.15a
svrfparse --validate --no-includes --summary deck
svrfparse --practical --manifest symbols.json --companion definitions.13a --summary top.15a
```

- Standalone `INCLUDE` and `#INCLUDE` expand **before parsing**. An include may supply just part of an expression or rule body. Relative paths resolve against `--run-directory` or the process working directory, not the including file's directory. For a deck on stdin, pass `--run-directory` to enable expansion.
- Both conditional branches are checked, not executed. Standalone includes inside ordinary block comments can expand; disable this with `--ignore-commented-includes`. Embedded filename-list arguments, Tcl code, and opaque or partially parsed protected payloads never trigger reads. Only statically extracted SVRF in a TVF wrapper can supply includes. Use `--no-includes` to skip expansion entirely.
- Validation checks scopes, conditional availability, declaration order, macro arity and recursion, and supported directive and operation contracts. For example, `RESOLUTION` needs positive integers, `CONNECT` accepts at most 32 layers, and `DFM DV ANALYZE` requires an input layer and an `RDB` filename. `--strict` also promotes selected semantic warnings.
- `--practical` groups repeated unresolved references and can use a JSON manifest to acknowledge known external names. Strict validation does not suppress them. A manifest can contain global names or per-file rules; its globs select **policies**, not input files. For example: `{"external_symbols":["TECH_NET"],"rules":[{"file_globs":["*.15a"],"scalar_parameters":["GRID_STEP"]}]}`.
- To classify unresolved references using sibling definitions, pass candidates explicitly with repeatable `--companion FILE`. Unlike the Python implementation, the C library does not enumerate siblings. Use `--no-classify-external` to leave unresolved layer references unclassified.

## Library API

Include `svrf.h` and link the static library. `svrf_parse` / `svrf_validate` take bytes and a length; `svrf_parse_file` / `svrf_validate_file` take a filename. Null options select defaults. Test the API status **and**, for validation, `svrf_valid`. A result can contain diagnostics after a failed call; always free it.

```c
#include "svrf.h"

int main(int argc, char **argv) {
    svrf_validation_options options = {0};
    svrf_result *result = NULL;
    if (argc != 2) return 2;

    options.parser.strict = 1;
    options.skip_includes = 1;  /* Check this file without expanding includes. */
    svrf_status status = svrf_validate_file(argv[1], &options, &result);
    int ok = status == SVRF_OK && svrf_valid(result);
    if (!ok && result) svrf_write_diagnostics(stderr, result);
    svrf_free(result);
    return ok ? 0 : 1;
}
```

Inspect the tree with `svrf_root`, `svrf_field`, `svrf_count`, and `svrf_at`. `svrf_text` returns a length-delimited string or number spelling; views are valid only while their result is alive. `svrf_walk` visits nodes in preorder and can skip children or stop early. Spans have zero-based byte and decoded-character offsets, an exclusive end, and one-based lines and columns. `svrf_locate` maps an expanded span to its original file and include stack; `svrf_input` returns the original, unexpanded input.

For in-memory validation, set a real `filename`, a `run_directory`, or a custom include `reader` to enable expansion. Applications can supply companion paths and a manifest via `svrf_validation_options`. Manifests loaded with `svrf_manifest_read` or `svrf_manifest_parse` remain caller-owned; release them with `svrf_manifest_free`.

## Syntax and limits

| Construct | What to expect in the tree |
| --- | --- |
| Rules and layers | Full rule names retain compact colon and numeric components. `LayerMap` stores exact `gds_num`/`type_num` selectors as integers and ranges as arrays of `Constraint` nodes. `internal_num` is the target layer; `target_texttype` is nullable. |
| Geometry and connectivity | `INTERNAL`, `EXTERNAL`, and `ENCLOSURE` normalize to `INT`, `EXT`, and `ENC`. `GROW`, `SHRINK`, and `EXPAND EDGE` may take their layer on the line after a directional distance, without merging an independent expression after a complete operation. `WITH EDGE` supports a count before the second layer. `CONNECT` and `SCONNECT` preserve ordered quoted and qualified layer names; `BY`, `LINK`, and `ABUT ALSO` clauses can continue across lines. |
| Devices and macros | `Device` distinguishes pins and swap lists from net, shape, text, signature, and template clauses. `#UNDEFINE` retires a definition on its branch. Standalone and inline macro calls are checked without expansion; `FMACRO` needs `#USING KEYWORD FMACRO`. |
| DFM and local SVRF | `DFM SPEC VIA` preserves ordered `VIASHAPE`, `ENC1`, and `ENC2` clauses. `LocalSvrf` keeps input names and `NODAL` flags, outputs, variable defaults, plain or comment-wrapped parsed bodies, and `CENTER`. Visible outer variables are available inside; unrelated outer layers and local results do not cross that boundary. |
| TVF, PERC, and protected text | `TVF FUNCTION` keeps its original bracketed Tcl script as its last argument. PERC procedure names retain case. Between `#ENCRYPT` or `#DECRYPT` and `#ENDCRYPT`, recognizable plaintext is parsed and payload is preserved; `parse_status` distinguishes `plaintext`, `partial`, and `opaque`. |

`DFM COPY` input lists can span lines. A `NET AREA RATIO` operation can own conditional `ACCUMULATE` and `RDB` fragments, represented by `IfDef` and `OperationClause`. Grouped `DFM DP` arguments retain their source order without specialized option validation. Device macros can contain `DeviceAuxLayers`, property programs, and conditional `PropertyDeclaration` nodes. `PATHCHK` accepts an optional layer and selection options such as `PORTS ALSO`.

A `#!tvf` file produces a `TvfScript` node containing the original `content` and a `body` of SVRF statements from consecutive, literal, top-level `tvf::VERBATIM { ... }` commands. Parsing stops at the first command that requires Tcl evaluation, even if later text resembles SVRF. The wrapper's `parse_status` is `literal`, `partial`, or `opaque`; a partial result carries a diagnostic, is rejected by `--strict`, and does not pass validation. The formatter preserves the wrapper source. No Tcl or macros are executed.

The compiled dictionary covers 760 distinct primary commands from 771 of 829 reference topics. It distinguishes operations from similarly named specifications, such as `DFM PATTERN MATCH` versus `DFM PATTERN MATCH REPORT`. Validation checks 335 literal forms across 162 closed-choice commands and uses documented minimum positional counts for 224 more. Other operations and directives can have specialized validators. A dictionary entry alone is not full grammar support; the 58 topics without a local usage line do not supply detailed option grammars.

In particular, recognizing `DFM PATTERN MATCH` and `DRC EXECUTE LUP_GROW` does not validate every pattern option or keyword/value position in those operations.

`NET INTERACT` accepts either prefix or infix placement and requires two layers and a constraint. `EXPAND TEXT` preserves the wildcard pattern, optional layer, `BY` distance expression, and text selection flags. `DFM DEFAULTS` validates options against the selected operation. The two `DFM SPEC VIA REDUNDANCY` variants preserve connectivity definitions in ordered `DfmClause` nodes, check their delimiters and target markers, and do not compute physical connectivity. No external manual, table file, or Python installation is needed at runtime.

## Tests

Library sources are in [src/](src/); the [CLI](cli/main.c) and [tests](tests/) are separate. Both presets run the same native tests. When a Python interpreter is available, CTest also runs independent CLI and release-artifact checks. Neither test needs a Python parser checkout.

To add table and parser comparisons, point `SVRF_PYTHON_REFERENCE` at a Python parser checkout containing its public fixtures. Python 3.10+ is required for these comparisons. After building, use the commands for the matching shell:

```powershell
$pythonParser = Read-Host 'Python parser checkout'
cmake --preset msvc "-DSVRF_PYTHON_REFERENCE:PATH=$pythonParser"
ctest --preset msvc -L reference
```

```bash
read -r -p 'Python parser checkout: ' python_parser
cmake --preset gcc "-DSVRF_PYTHON_REFERENCE:PATH=$python_parser"
ctest --preset gcc -L reference
```

Omit `-L reference` to run all registered tests. On all **1,731** public inputs, C and Python agreed on normalized trees, strict parse outcomes, validation diagnostic codes and severities (including their counts, with include expansion off), and dialect profiles. All **1,682** clean inputs survived a C format/reparse round trip. All **5** fatal lexical cases matched on status and location. These are regression checks against the Python parser, not Calibre certification.

To compare a directory of your own decks, use the same PowerShell session:

```powershell
$decks = Read-Host 'Deck directory'
python -B tests/corpus.py "$pythonParser" build/msvc/svrfparse.exe "$decks" --jobs 2
```

The corpus check tries every file recursively. It compares ordered rule names, whole trees, and diagnostics, and checks recognizable layer declarations against the source. Output is aggregate; it does not print deck paths or source. Full-tree differences can still occur on real decks even when the rule names match.

In the **pre-fix** 2026-11-25 warm-cache benchmark (189 files, 769.31 MiB), the Release CLI took 23.233 s with MSVC and 23.217 s with GCC, versus 1,051.567 s for Python. That benchmark predates static TVF extraction and is not a timing of the current parser. The companion Python project's `BENCHMARK.md` separates those timings from the post-fix accuracy checks.
