#!/usr/bin/env python3
"""
Project-wide EEZ Studio symbol prefixer.

Walks every components/<App>/ui/ folder, derives the prefix from the
component folder name, and rewrites every top-level function and array
variable definition (and all references to them) inside the .c/.h files
so they cannot collide with the same names used by other apps.

Idempotent. Safe to run on every configure.
Struct / union names (typedef names, tags) are prefixed, never their members:
neither the member declarations nor `.name` / `->name`. Members wrongly
prefixed by older versions are restored. Same rules as the per-app
update_eez.py.

Run from anywhere, but typically from the project's main CMakeLists.txt:
    python dev/prefix_eez.py
"""

import bisect
import re
import sys
from pathlib import Path

SCRIPT_DIR     = Path(__file__).resolve().parent
PROJECT_ROOT   = SCRIPT_DIR.parent
COMPONENTS_DIR = PROJECT_ROOT / "components"

# Names starting with any of these are left alone.
SKIP_PREFIXES = (
    "lv_", "LV_", "_lv_",
    "esp_", "ESP_", "__esp_",
    "ble_", "nimble_",
    "xpowers_", "XPowers",
    "__", "_",
)

SKIP_NAMES = {
    "main", "if", "for", "while", "switch", "return", "do", "else",
    "void", "int", "char", "float", "double", "long", "short",
    "unsigned", "signed", "static", "const", "extern", "struct",
    "typedef", "sizeof", "true", "false", "NULL",
    "memcpy", "memset", "memcmp", "strcpy", "strcmp", "strlen", "snprintf",
    "printf", "malloc", "free", "fopen", "fclose", "fread", "fwrite", "include"
}

# `<return type> <name>(<args>) {`  — top-level function definition
FUNC_RE = re.compile(r'^[\w\s\*]+?\s+(\w+)\s*\([^\)]*\)\s*\{', re.M)
# `<type> <name>[] = `              — top-level array variable definition.
ARR_RE  = re.compile(r'^[\w\s\*]+?\s+(\w+)\s*\[(\s|\d)*\]\s*=', re.M)
# `<type> <name>;` or `<type> <name> = ...;` — top-level scalar / pointer
# VARIABLE definition. Only the variable name is captured; the type token is
# left alone. Anchored at column 0 so indented (function-local) decls are
# ignored. Excludes function declarations (no `(` between name and `;`).
VAR_RE  = re.compile(
    r'^(?:static\s+|const\s+|extern\s+|volatile\s+)*'
    r'\w+(?:\s*\*+)?\s+\*?(\w+)\s*(?:=[^;{}]*?)?;',
    re.M
)

# Comments and string / char literals, blanked before looking for structs.
NOISE_RE     = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
STRUCT_RE    = re.compile(r'\b(?:struct|union)\b(?:\s+(\w+))?\s*\{')
TYPEDEF_RE   = re.compile(r'\btypedef\s+(?:(?:const|volatile)\s+)*$')
ATTRIBUTE_RE = re.compile(r'__attribute__\s*\(\(.*?\)\)', re.S)
# Member declarator name: `(*name)(...)`, else the last word before `[..]` / `: bits`.
FPTR_RE      = re.compile(r'\(\s*\*\s*(\w+)\s*\)')
LAST_WORD_RE = re.compile(r'(\w+)\s*(?:\[[^\]]*\]\s*)*(?::\s*\w+\s*)?$')
INCLUDE_RE   = re.compile(r'^[ \t]*#include\b', re.M)


def blank_noise(text: str) -> str:
    return NOISE_RE.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text)


def closing_brace(code: str, start: int) -> int:
    depth = 1
    for m in re.finditer(r'[{}]', code[start:]):
        depth += 1 if m.group(0) == '{' else -1
        if depth == 0:
            return start + m.start()
    return len(code)


def split_top_level(seg: str, base: int):
    """Split a declaration at commas outside () / []: yields (text, offset)."""
    depth, start = 0, 0
    for i, c in enumerate(seg):
        if c in '([':
            depth += 1
        elif c in ')]':
            depth -= 1
        elif c == ',' and depth == 0:
            yield seg[start:i], base + start
            start = i + 1
    yield seg[start:], base + start


def member_positions(code: str) -> set:
    """Offsets of every member name declared in a struct / union body."""
    found = set()
    for m in STRUCT_RE.finditer(code):
        body, end = m.end(), closing_brace(code, m.end())
        depth, seg_start = 0, body
        for t in re.finditer(r'[{};]', code[body:end]):
            pos = body + t.start()
            if t.group(0) == '{':
                depth += 1
            elif t.group(0) == '}':
                depth -= 1
                if depth == 0:
                    seg_start = pos + 1   # nested body: its declarator follows
            elif depth == 0:
                for decl, off in split_top_level(code[seg_start:pos], seg_start):
                    w = FPTR_RE.search(decl) or LAST_WORD_RE.search(decl)
                    if w:
                        found.add(off + w.start(1))
                seg_start = pos + 1
    return found


def struct_names(code: str) -> set:
    """Struct / union tags and typedef names."""
    names = set()
    for m in STRUCT_RE.finditer(code):
        if m.group(1):
            names.add(m.group(1))
        if TYPEDEF_RE.search(code[max(0, m.start() - 64):m.start()]):
            end = closing_brace(code, m.end())
            semi = code.find(';', end)
            if semi >= 0:
                names.update(re.findall(r'\w+', ATTRIBUTE_RE.sub(' ', code[end + 1:semi])))
    return names


def collect_names(text: str, prefix: str) -> set:
    names = set()
    found = [m.group(1) for rx in (FUNC_RE, VAR_RE, ARR_RE) for m in rx.finditer(text)]
    for n in found + sorted(struct_names(blank_noise(text))):
        if n.startswith(prefix + "_") : continue
        if n in SKIP_NAMES: continue
        if any(n.startswith(p) for p in SKIP_PREFIXES): continue
        names.add(n)
    return names


def read(f: Path) -> str:
    with f.open(encoding="utf-8", newline="") as fh:   # keeps CRLF files CRLF
        return fh.read()


def process_app(ui_dir: Path, prefix: str) -> int:
    files = sorted(list(ui_dir.rglob("*.c")) + list(ui_dir.rglob("*.h")))
    if not files:
        return 0

    all_names = set()
    for f in files:
        try:
            all_names |= collect_names(read(f), prefix)
        except UnicodeDecodeError:
            continue

    # Sort longest-first so substring collisions don't truncate replacements.
    sorted_names = sorted(all_names, key=len, reverse=True)
    # Optional `.` / `->` before a name: the name is a struct member, left as is.
    # Prefixed names are matched too, to restore members prefixed by older versions.
    pat = re.compile(
        r'((?:\.|->)\s*)?\b(' + re.escape(prefix + "_") + r'\w+'
        + ''.join('|' + re.escape(n) for n in sorted_names) + r')\b'
    )

    # Not in `#include` lines: a symbol sharing a header's name would break the path.
    changed_files = 0
    for f in files:
        try:
            original = read(f)
        except UnicodeDecodeError:
            continue
        members = member_positions(blank_noise(original))
        includes = [m.start() for m in INCLUDE_RE.finditer(original)]

        def on_include_line(pos: int) -> bool:
            i = bisect.bisect_right(includes, pos) - 1
            return i >= 0 and '\n' not in original[includes[i]:pos]

        def repl(m: re.Match) -> str:
            access, n = m.group(1) or "", m.group(2)
            is_member = bool(access) or m.start(2) in members
            if on_include_line(m.start(2)):
                return m.group(0)
            if n.startswith(prefix + "_"):
                return access + n[len(prefix) + 1:] if is_member else m.group(0)
            return m.group(0) if is_member else f"{prefix}_{n}"

        new = pat.sub(repl, original)
        if new != original:
            with f.open("w", encoding="utf-8", newline="") as fh:
                fh.write(new)
            changed_files += 1

    if changed_files:
        print(f"  [{prefix}] +{len(all_names)} symbol(s) prefixed in {changed_files} file(s)")
    return changed_files


def main() -> int:
    if not COMPONENTS_DIR.is_dir():
        print(f"  ! components folder not found: {COMPONENTS_DIR}")
        return 1

    print(f"Scanning {COMPONENTS_DIR.relative_to(PROJECT_ROOT)} for ui/ subfolders ...")
    total = 0
    for comp in sorted(COMPONENTS_DIR.iterdir()):
        if not comp.is_dir():
            continue
        ui_dir = comp / "ui"
        if not ui_dir.is_dir():
            continue
        total += process_app(ui_dir, comp.name)

    if total == 0:
        print("  = nothing to do (already prefixed or no EEZ files yet).")
    else:
        print(f"Done. {total} file(s) updated across all components.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
