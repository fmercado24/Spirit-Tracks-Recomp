#!/usr/bin/env python3
"""The port's own texts (menus, the first screen, messages) in several languages.

The code writes them in Spanish inside tr("...") or trf("...", ...), or N_("...") for a text
in a table that is given to tr() later (runtime/i18n.h);
runtime/i18n_text.inc has each one in Spanish, English and Portuguese:

    T("Gráficos",
      "Graphics",
      "Gráficos")

    python3 tools/i18n.py check             every tr() text has its line in the table (exit 1 if not)
    python3 tools/i18n.py check --add       and adds the missing ones, English and Portuguese empty
    python3 tools/i18n.py scan FILE...      Spanish-looking texts not in tr() yet, to review
    python3 tools/i18n.py wrap FILE...      puts those in tr() (review the diff afterwards)
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TABLE = ROOT / "runtime/i18n_text.inc"
SOURCES = sorted((ROOT / "runtime").glob("*.cpp")) + sorted((ROOT / "runtime/win").glob("*.cpp"))

# calls whose texts are not for the player (logs, files, settings keys)
NOT_UI = {"fprintf", "printf", "fatal", "SDL_Log", "getenv", "setenv", "strcmp", "strncmp", "SDL_strcasecmp",
          "option", "fopen", "SDL_IOFromFile", "SDL_CreateDirectory", "SDL_GetPathInfo", "strstr", "find",
          "rfind", "compare", "SDL_GetHint", "SDL_SetHint", "SDL_SetHintWithPriority", "log", "vk_fail", "dlopen",
          "GetProcAddress", "LoadLibraryW", "LoadLibraryA", "SDL_LoadFunction", "SDL_LoadObject", "get", "put",
          "ini_get", "kv", "key", "starts_with", "ends_with", "tr", "trf", "N_", "BeginChild", "BeginTable", "PushID",
          "TableSetupScrollFreeze", "glGetUniformLocation", "glBindAttribLocation", "watch_log", "SDL_SetAppMetadata",
          "SDL_SetAppMetadataProperty", "SDL_SetWindowTitle"}


def lex(src: str):
    """String-literal groups (adjacent literals) of C++ source: (start, end, text, is_char)."""
    toks = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            i = src.find("\n", i)
            i = n if i < 0 else i
        elif src.startswith("/*", i):
            i = src.find("*/", i) + 2
        elif c == '"' or (c in "uUL" and src[i + 1:i + 2] == '"') or src.startswith('u8"', i):
            start = i
            i = src.index('"', i) + 1
            while src[i] != '"':
                i += 2 if src[i] == "\\" else 1
            i += 1
            toks.append((start, i))
        elif c == "'":
            j = i + 1
            while src[j] != "'":
                j += 2 if src[j] == "\\" else 1
            i = j + 1
        elif c == "#" and (i == 0 or src[i - 1] == "\n"):   # preprocessor line
            i = src.find("\n", i)
            i = n if i < 0 else i
        else:
            i += 1
    groups = []
    for s, e in toks:
        if groups and src[groups[-1][1]:s].strip() == "":
            groups[-1][1] = e
        else:
            groups.append([s, e])
    out = []
    for s, e in groups:
        out.append((s, e, decode(src[s:e])))
    return out


def decode(lits: str) -> str:
    """The text of adjacent C++ string literals (as a Python str)."""
    text = ""
    for m in re.finditer(r'(?:u8|u|U|L)?"((?:[^"\\]|\\.)*)"', lits, re.S):
        body = m.group(1)
        text += re.sub(r'\\(["\\nt])', lambda x: {"n": "\n", "t": "\t"}.get(x.group(1), x.group(1)), body)
    return text


def caller(src: str, pos: int) -> str:
    """The function whose call the text at pos is an argument of, if any."""
    depth = 0
    i = pos - 1
    while i >= 0:
        c = src[i]
        if c in ")]}":
            depth += 1
        elif c in "([{":
            if depth == 0:
                if c != "(":
                    return ""
                j = i - 1
                while j >= 0 and src[j] in " \t\n":
                    j -= 1
                k = j
                while k >= 0 and (src[k].isalnum() or src[k] in "_:"):
                    k -= 1
                return src[k + 1:j + 1].split("::")[-1]
            depth -= 1
        elif c == ";" and depth == 0:
            return ""
        i -= 1
    return ""


def spanishish(text: str) -> bool:
    if len(re.findall(r"[A-Za-zÀ-ÿ]", text)) < 2 or text.startswith("[") or text.startswith("#"):
        return False
    if re.search(r"[áéíóúñÁÉÍÓÚÑ¿¡]", text):
        return True
    words = re.findall(r"[A-Za-zÀ-ÿ]+", text)
    if not re.search(r"\s", text.strip()):
        return bool(words) and words[0][0].isupper() and text[:1].isalpha()
    return True


def candidates(path: Path):
    src = path.read_text(encoding="utf-8")
    for s, e, text in lex(src):
        if not spanishish(text):
            continue
        call = caller(src, s)
        if call in NOT_UI:
            continue
        line = src.count("\n", 0, s) + 1
        yield s, e, text, line, call


def cmd_scan(files):
    for f in files:
        p = Path(f).resolve()
        for s, e, text, line, call in candidates(p):
            print(f"{p.relative_to(ROOT)}:{line}: [{call}] {text[:90]!r}")


def cmd_wrap(files):
    for f in files:
        p = Path(f).resolve()
        src = p.read_text(encoding="utf-8")
        cands = list(candidates(p))
        for s, e, text, line, call in reversed(cands):
            src = src[:s] + "tr(" + src[s:e] + ")" + src[e:]
        p.write_text(src, encoding="utf-8")
        print(f"{p.relative_to(ROOT)}: {len(cands)} texts")


def used_texts():
    """Every text given to tr() / trf() or marked N_() in the runtime: {text: first place}."""
    out = {}
    for p in SOURCES:
        src = p.read_text(encoding="utf-8")
        for s, e, text in lex(src):
            call = caller(src, s)
            before = src[:s].rstrip()
            if call in ("tr", "trf", "N_") and before.endswith(call + "("):
                text = text.split("##")[0]
                if text:
                    out.setdefault(text, f"{p.relative_to(ROOT)}:{src.count(chr(10), 0, s) + 1}")
    return out


def table():
    """The table: {spanish: (english, portuguese)}."""
    if not TABLE.exists():
        return {}
    src = TABLE.read_text(encoding="utf-8")
    out = {}
    for m in re.finditer(r'\bT\(((?:\s*(?:u8)?"(?:[^"\\]|\\.)*")+)\s*,((?:\s*(?:u8)?"(?:[^"\\]|\\.)*")+)\s*,'
                         r'((?:\s*(?:u8)?"(?:[^"\\]|\\.)*")+)\s*\)', src):
        out[decode(m.group(1))] = (decode(m.group(2)), decode(m.group(3)))
    return out


def c_literal(text: str, indent: str) -> str:
    """A C++ literal for text, split at its line breaks."""
    esc = text.replace("\\", "\\\\").replace('"', '\\"').replace("\t", "\\t")
    parts = esc.split("\n")
    lits = [f'"{p}\\n"' for p in parts[:-1]] + ([f'"{parts[-1]}"'] if parts[-1] or len(parts) == 1 else [])
    return ("\n" + indent).join(lits)


def cmd_check(add: bool):
    used, have = used_texts(), table()
    missing = [t for t in used if t not in have]
    empty = [t for t in used if t in have and (not have[t][0] or not have[t][1])]
    unused = [t for t in have if t not in used]
    for t in missing:
        print(f"falta: {used[t]}: {t[:80]!r}")
    for t in empty:
        print(f"sin traducir: {used[t]}: {t[:80]!r}")
    for t in unused:
        print(f"sin usar: {t[:80]!r}")
    # the same printf conversions in every language (no " " flag: "33 % las dos" in a help text is none)
    conv = re.compile(r"%[-+#0]*\d*(?:\.\d+)?(?:ll|l|h|z)?[diouxXfFeEgGcsp%]")
    bad = [t for t, (en, pt) in have.items()
           if (en and conv.findall(en) != conv.findall(t)) or (pt and conv.findall(pt) != conv.findall(t))]
    for t in bad:
        print(f"formato distinto: {t[:80]!r}")
    if add and missing:
        with TABLE.open("a", encoding="utf-8") as f:
            for t in missing:
                f.write(f"\nT({c_literal(t, '  ')},\n  \"\",\n  \"\")\n")
        print(f"añadidos {len(missing)} a {TABLE.relative_to(ROOT)}")
    print(f"{len(used)} textos, {len(have)} en la tabla")
    return 1 if missing or empty or bad else 0


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    cmd = sys.argv[1]
    if cmd == "scan":
        cmd_scan(sys.argv[2:])
    elif cmd == "wrap":
        cmd_wrap(sys.argv[2:])
    elif cmd == "check":
        return cmd_check("--add" in sys.argv)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
