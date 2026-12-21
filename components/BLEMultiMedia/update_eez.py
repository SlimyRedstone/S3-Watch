#!/usr/bin/env python3
"""
Rewrite EEZ Studio output in ./ui/ to prefix every top-level symbol with
'BLEMultiMedia_' so multiple apps can coexist without multiple-definition link
errors.

Run from this app's folder:
    python update_eez.py

Idempotent. Re-running is safe.
Struct / union names (typedef names, tags) are prefixed, never their members:
neither the member declarations nor `.name` / `->name`. Members wrongly
prefixed by older versions are restored.
"""

import bisect
import re
import sys
from pathlib import Path

APP_NAME = "BLEMultiMedia"
PREFIX   = APP_NAME + "_"
UI_DIR   = Path(__file__).resolve().parent / "ui"

# Names starting with any of these are left alone (LVGL, ESP, libc, etc.).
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
    "printf", "malloc", "free", "fopen", "fclose", "fread", "fwrite",
}

# Match a top-level function definition: `<return type> <name>(<args>) {`
FUNC_RE = re.compile(r'^[\w\s\*]+?\s+(\w+)\s*\([^\)]*\)\s*\{', re.M)
# Match a top-level array variable definition: `<type> <name>[] = { ... };`
ARR_RE  = re.compile(r'^[\w\s\*]+?\s+(\w+)\s*\[\s*\]\s*=', re.M)
# Match a top-level scalar / pointer VARIABLE definition such as:
#   `static int16_t currentScreen = -1;`
#   `objects_t objects;`
#   `lv_obj_t *tick_value_change_obj = NULL;`
# Only the variable name is captured; the type token is left alone.
# Anchored at column 0 so indented (function-local) decls are ignored.
VAR_RE  = re.compile(
    r'^(?:static\s+|const\s+|extern\s+|volatile\s+)*'
    r'\w+(?:\s*\*+)?\s+(\w+)\s*(?:=[^;{}]*?)?;',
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


def collect_names(text: str) -> set:
    names = set()
    found = [m.group(1) for rx in (FUNC_RE, ARR_RE, VAR_RE) for m in rx.finditer(text)]
    for n in found + sorted(struct_names(blank_noise(text))):
        if n.startswith(PREFIX): continue
        if n in SKIP_NAMES: continue
        if any(n.startswith(p) for p in SKIP_PREFIXES): continue
        names.add(n)
    return names


def read(f: Path) -> str:
    with f.open(encoding="utf-8", newline="") as fh:   # keeps CRLF files CRLF
        return fh.read()


def main() -> int:
    if not UI_DIR.exists():
        print(f"  ! ui/ folder not found at {UI_DIR}")
        return 1

    files = sorted(list(UI_DIR.rglob("*.c")) + list(UI_DIR.rglob("*.h")))
    if not files:
        print(f"  ! no .c or .h files in {UI_DIR}")
        return 1

    # Pass 1: gather every renameable symbol.
    all_names = set()
    for f in files:
        try:
            all_names |= collect_names(read(f))
        except UnicodeDecodeError:
            pass

    # Sort longest-first so substring collisions don't truncate replacements.
    sorted_names = sorted(all_names, key=len, reverse=True)
    if all_names:
        print(f"Renaming {len(all_names)} symbol(s) with prefix '{PREFIX}':")
        for n in sorted_names:
            print(f"    {n}  ->  {PREFIX}{n}")
    else:
        print("  = no symbols to rename. (already prefixed?)")
    # Optional `.` / `->` before a name: the name is a struct member, left as is.
    # Prefixed names are matched too, to restore members prefixed by older versions.
    pattern = re.compile(
        r'((?:\.|->)\s*)?\b(' + re.escape(PREFIX) + r'\w+'
        + ''.join('|' + re.escape(n) for n in sorted_names) + r')\b'
    )

    # Pass 2: substitute references everywhere in ui/ (not in `#include`
    # lines: a symbol sharing a header's name would break the path).
    changed = 0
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
            if n.startswith(PREFIX):
                return access + n[len(PREFIX):] if is_member else m.group(0)
            return m.group(0) if is_member else PREFIX + n

        new = pattern.sub(repl, original)
        if new != original:
            with f.open("w", encoding="utf-8", newline="") as fh:
                fh.write(new)
            print(f"  ~ {f.relative_to(UI_DIR.parent)}")
            changed += 1

    print(f"Done. {changed} file(s) updated.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
