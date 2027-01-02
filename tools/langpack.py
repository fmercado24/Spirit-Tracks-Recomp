#!/usr/bin/env python3
"""Language packs for the Spirit Tracks port: the game's text as plain text files.

A pack is a folder in the port's 'idiomas' folder (next to spirit-tracks.ini):

    idiomas/pt/
        idioma.ini          name=Português (Brasil)
                            language=pt      the computer's language it is for
                            base=es          the game's language it replaces (es, en, fr, de, it)
        Message/*.txt       the text of <base language>/Message/*.bmg, one file each
        archivos/...        optional: files that replace the ROM's file at the same path
                            (a .txt in place of a .bmg is text, like Message/)

The port builds the game's message files from the pack when the game starts, in
memory: the ROM file is never changed. Letters the game's fonts lack are added to
them when they can be made from others (ã õ Ã Õ, from a o A O and the tilde of ñ Ñ).

    python3 tools/langpack.py export <rom.nds> <pack folder> [--base es]
        writes the pack's text files with the text of your own ROM, to translate
    python3 tools/langpack.py check <pack folder> <rom.nds> [<rom.nds>...]
        says what is wrong in a pack: unknown messages, codes unlike those of the
        message in any of the ROMs, letters the fonts can't show, lines wider than
        the text box (or than the message in any of the ROM's languages) and empty
        lines that start a page

The text files: each message starts with a line '@<number>'; its text follows, with
its line breaks. Lines starting with # before the first message are comments. The
game's codes (colours, pauses, names, choices...) are written [group.type:parameters]
and stay as they are; in [4.1:0000|points|point|points] the words after | are the
forms for 0, 1 and several, and are translated. A [ in the text is written [[.
A page of a dialogue is 3 lines (2 in most cutscenes) of about 180 pixels: empty
lines fill the rest of a page, and the line after a full page starts the next one.

Nothing from the ROM is meant to be committed: a pack made from it is yours.
"""
from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ndsrom import NdsRom  # noqa: E402

BASES = {"en": "English", "fr": "French", "de": "German", "it": "Italian", "es": "Spanish"}
HEADER_RE = re.compile(r"^@(\d+)[ \t]*$")
TAG_RE = re.compile(r"\[([0-9a-f]{1,2})\.([0-9a-f]{1,4})(?::([0-9a-f]*)((?:\|[^|\]\n]*)*))?\]")
PLURAL = (4, 1)   # its parameters after the first two bytes: UTF-16 words separated by 0000


# --- BMG --------------------------------------------------------------------------------

class Bmg:
    """A message file: MESGbmg1, UTF-16, sections INF1 DAT1 [FLW1 FLI1]."""

    def __init__(self, data: bytes):
        if data[:8] != b"MESGbmg1":
            raise ValueError("not a BMG file")
        size, nsec, self.encoding = struct.unpack_from("<IIB", data, 8)
        if self.encoding != 2:
            raise ValueError(f"BMG encoding {self.encoding}, not UTF-16")
        self.head = data[:0x20]
        self.sections: list[tuple[bytes, bytes]] = []
        off = 0x20
        for _ in range(nsec):
            magic, sz = data[off:off + 4], struct.unpack_from("<I", data, off + 4)[0]
            body = data[off:off + sz]
            body += b"\0" * (sz - len(body))   # the last one can be cut short in the file
            self.sections.append((magic, body))
            off += sz
        inf = self.section(b"INF1")
        self.count, self.esz = struct.unpack_from("<HH", inf, 8)
        dat = self.section(b"DAT1")[8:]
        self.messages: list[bytes] = []   # each as UTF-16LE with its codes, without the final 0000
        for i in range(self.count):
            o = struct.unpack_from("<I", inf, 16 + i * self.esz)[0]
            self.messages.append(message_bytes(dat, o))

    def section(self, magic: bytes) -> bytes:
        for m, body in self.sections:
            if m == magic:
                return body
        raise ValueError(f"no {magic.decode()} section")

    def build(self) -> bytes:
        """The file again, with self.messages."""
        dat = bytearray(b"\0\0")   # offset 0: the empty message
        where: dict[bytes, int] = {b"": 0}
        offsets = []
        for m in self.messages:
            if m not in where:
                where[m] = len(dat)
                dat += m + b"\0\0"
            offsets.append(where[m])
        out = bytearray(self.head)
        for magic, body in self.sections:
            if magic == b"INF1":
                body = bytearray(body)
                for i, o in enumerate(offsets):
                    struct.pack_into("<I", body, 16 + i * self.esz, o)
            elif magic == b"DAT1":
                body = b"DAT1\0\0\0\0" + dat
                body += b"\0" * (-len(body) % 32)
                body = bytearray(body)
                struct.pack_into("<I", body, 4, len(body))
            out += body
        struct.pack_into("<I", out, 8, len(out))
        return bytes(out)


def message_bytes(dat: bytes, o: int) -> bytes:
    j = o
    while j + 1 < len(dat):
        c = struct.unpack_from("<H", dat, j)[0]
        if c == 0:
            break
        j += dat[j + 2] if c == 0x1A else 2
    return dat[o:j]


# --- text <-> bytes -----------------------------------------------------------------------

def to_text(m: bytes) -> str:
    out = []
    j = 0
    while j < len(m):
        c = struct.unpack_from("<H", m, j)[0]
        if c == 0x1A:
            ln, g, t = m[j + 2], m[j + 3], struct.unpack_from("<H", m, j + 4)[0]
            p = m[j + 6:j + ln]
            if (g, t) == PLURAL and len(p) >= 2:
                words = p[2:].decode("utf-16-le").split("\0")
                out.append(f"[{g:x}.{t:x}:{p[:2].hex()}|{'|'.join(words)}]")
            else:
                out.append(f"[{g:x}.{t:x}:{p.hex()}]" if p else f"[{g:x}.{t:x}]")
            j += ln
            continue
        ch = chr(c)
        if ch == "[":
            out.append("[[")
        elif c < 0x20 and ch != "\n":
            raise ValueError(f"control character {c:#x} in a message")
        else:
            out.append(ch)
        j += 2
    return "".join(out)


def to_bytes(text: str) -> bytes:
    out = bytearray()
    i = 0
    while i < len(text):
        ch = text[i]
        if ch == "[":
            if text.startswith("[[", i):
                out += "[".encode("utf-16-le")
                i += 2
                continue
            m = TAG_RE.match(text, i)
            if not m:
                raise ValueError(f"a [ that is no code (write [[ for a [): {text[i:i + 20]!r}")
            g, t = int(m.group(1), 16), int(m.group(2), 16)
            p = bytes.fromhex(m.group(3) or "")
            if m.group(4):
                if (g, t) != PLURAL:
                    raise ValueError(f"words after | in a code that has none: {m.group(0)!r}")
                p += "\0".join(m.group(4)[1:].split("|")).encode("utf-16-le")
            if g > 0xFF or t > 0xFFFF or 6 + len(p) > 0xFF:
                raise ValueError(f"code too long: {m.group(0)!r}")
            out += struct.pack("<HBBH", 0x1A, 6 + len(p), g, t) + p
            i = m.end()
            continue
        if ord(ch) > 0xFFFF or (ord(ch) < 0x20 and ch != "\n"):
            raise ValueError(f"character {ch!r} can't be in a message")
        out += ch.encode("utf-16-le")
        i += 1
    return bytes(out)


def read_text_file(path: Path) -> dict[int, str]:
    """{message number: text} of a pack text file."""
    src = path.read_text(encoding="utf-8-sig")
    out: dict[int, str] = {}
    cur: int | None = None
    lines: list[str] = []
    for n, line in enumerate(src.split("\n"), 1):
        line = line.rstrip("\r")
        m = HEADER_RE.match(line)
        if m:
            if cur is not None:
                out[cur] = "\n".join(lines)
            cur = int(m.group(1))
            if cur in out:
                raise ValueError(f"{path.name}:{n}: message @{cur} twice")
            lines = []
        elif cur is None:
            if line.strip() and not line.startswith("#"):
                raise ValueError(f"{path.name}:{n}: text before the first @number line")
        else:
            lines.append(line)
    if cur is not None:
        if lines and lines[-1] == "" and src.endswith("\n"):
            lines.pop()   # the file's own final line break
        out[cur] = "\n".join(lines)
    return out


def write_text_file(path: Path, title: str, texts: list[str]) -> None:
    out = [f"# {title}",
           "# Each message starts with a line @number; its text follows, with its line breaks.",
           "# [..] are the game's codes: leave them as they are. A [ in the text is written [[.",
           "# In [4.1:....|a|b|c] the words a, b, c are the forms for 0, 1 and several: translate them."]
    for i, t in enumerate(texts):
        if any(HEADER_RE.match(line) for line in t.split("\n")):
            raise ValueError(f"message {i} has a line that looks like a @number line")
        out.append(f"@{i}")
        if t:
            out.append(t)
    path.write_text("\n".join(out) + "\n", encoding="utf-8")


# --- fonts ----------------------------------------------------------------------------------

def lz10_decompress(d: bytes) -> bytes:
    if d[0] != 0x10:
        return d
    n = d[1] | d[2] << 8 | d[3] << 16
    out = bytearray()
    i = 4
    while len(out) < n:
        flags = d[i]
        i += 1
        for b in range(8):
            if len(out) >= n:
                break
            if flags & (0x80 >> b):
                x = d[i] << 8 | d[i + 1]
                i += 2
                disp = (x & 0xFFF) + 1
                for _ in range((x >> 12) + 3):
                    out.append(out[-disp])
            else:
                out.append(d[i])
                i += 1
    return bytes(out)


class Font:
    """An NFTR font: which characters it has and how wide they are."""

    def __init__(self, data: bytes):
        d = lz10_decompress(data)
        if d[:4] != b"RTFN":
            raise ValueError("not an NFTR font")
        hs = struct.unpack_from("<H", d, 0xC)[0]
        pg, pw, pm = struct.unpack_from("<III", d, hs + 0x10)
        widths: dict[int, int] = {}
        p = pw
        while p:
            first, last, nxt = struct.unpack_from("<HHI", d, p)
            for g in range(first, last + 1):
                widths[g] = d[p + 8 + 3 * (g - first) + 2]
            p = nxt
        self.advance: dict[str, int] = {}
        p = pm
        while p:
            first, last, typ = struct.unpack_from("<HHH", d, p)
            nxt = struct.unpack_from("<I", d, p + 8)[0]
            if typ == 0:
                g0 = struct.unpack_from("<H", d, p + 12)[0]
                pairs = [(c, g0 + c - first) for c in range(first, last + 1)]
            elif typ == 1:
                pairs = [(c, struct.unpack_from("<H", d, p + 12 + 2 * (c - first))[0]) for c in range(first, last + 1)]
            else:
                n = struct.unpack_from("<H", d, p + 12)[0]
                pairs = [struct.unpack_from("<HH", d, p + 14 + 4 * k) for k in range(n)]
            for c, g in pairs:
                if g != 0xFFFF and g in widths:
                    self.advance[chr(c)] = widths[g]
            p = nxt

    def width(self, line: str) -> int:
        return sum(self.advance.get(ch, 0) for ch in line)


# letters the port adds to the fonts: (letter, base, with the mark, without it)
MADE = {"ã": ("a", "ñ", "n"), "õ": ("o", "ñ", "n"), "Ã": ("A", "Ñ", "N"), "Õ": ("O", "Ñ", "N")}


# --- the ROM ------------------------------------------------------------------------------

class Rom:
    def __init__(self, path: Path):
        self.rom = NdsRom(path)
        self.name = path.name
        fat = self.rom.fat()
        self.files = {p: fat[i] for i, p in self.rom.file_tree().items()}

    def read(self, path: str) -> bytes:
        s, e = self.files[path]
        return self.rom.data[s:e]

    def languages(self) -> list[str]:
        return [code for code, folder in BASES.items() if any(p.startswith(folder + "/Message/") for p in self.files)]

    def message_files(self, folder: str) -> list[str]:
        return sorted(p for p in self.files if p.startswith(folder + "/Message/") and p.endswith(".bmg"))


def visible(text: str) -> str:
    """The text without its codes: what takes room on screen (a name, a number are not counted)."""
    return TAG_RE.sub("", text.replace("[[", "["))


def page_lines(text: str, prefer: tuple[int, ...] = (3, 2)) -> int | None:
    """Lines per page of a message: 3 in a dialogue, 2 in most cutscenes. Empty lines fill a page's
    last lines; the size is the one its empty lines fit (None: a layout of its own)."""
    lines = visible(text).split("\n")
    blanks = [k for k, line in enumerate(lines[:-1]) if not line.strip()]
    for size in prefer:
        if all(k % size and all(not lines[j].strip() for j in range(k, min(len(lines), (k // size + 1) * size)))
               for k in blanks):
            return size
    return None


def empty_lines(text: str) -> tuple[int, ...]:
    return tuple(k for k, line in enumerate(visible(text).split("\n")) if not line.strip())


def code_kind(tag: re.Match) -> str:
    return f"{tag.group(1)}.{tag.group(2)}"


def code_room(rom: Rom, font: Font, box: int = 180) -> dict[str, int]:
    """What the codes that show something (the hero's name, a number, a word) take on a line: the
    room the game's own lines leave them, in all its languages. A plural takes its longest word."""
    rest: dict[str, int] = {}
    for folder in [BASES[c] for c in rom.languages()]:
        for p in rom.message_files(folder):
            for m in Bmg(rom.read(p)).messages:
                for line in to_text(m).split("\n"):
                    w = font.width(visible(line))
                    for kind in {code_kind(t) for t in TAG_RE.finditer(line)}:
                        rest[kind] = max(rest.get(kind, 0), w)
    return {k: max(0, box - w) for k, w in rest.items() if k.startswith("fe.") or k in ("4.3", "5.0")}


def line_width(line: str, font: Font, room: dict[str, int]) -> int:
    """A line's width on screen: its letters (the ones the port makes count as their base letter),
    with the room its codes take."""
    w = font.width(visible(line).translate({ord(c): MADE[c][0] for c in MADE}))
    for t in TAG_RE.finditer(line.replace("[[", "")):
        if t.group(4):   # a plural: its longest word
            w += max(font.width(word) for word in t.group(4)[1:].split("|"))
        else:
            w += room.get(code_kind(t), 0)
    return w


# --- commands -----------------------------------------------------------------------------

def cmd_export(rom_path: Path, pack: Path, base: str) -> int:
    rom = Rom(rom_path)
    folder = BASES[base]
    files = rom.message_files(folder)
    if not files:
        print(f"{rom.name} has no {folder} text (it has: {', '.join(rom.languages())})")
        return 1
    (pack / "Message").mkdir(parents=True, exist_ok=True)
    ini = pack / "idioma.ini"
    if not ini.exists():
        ini.write_text("# A language pack for the Spirit Tracks port (tools/langpack.py)\n"
                       "name=\nlanguage=\n" f"base={base}\n", encoding="utf-8")
    total = 0
    for p in files:
        bmg = Bmg(rom.read(p))
        name = Path(p).stem
        write_text_file(pack / "Message" / f"{name}.txt", f"{name}: {p} of {rom.name}, {bmg.count} messages",
                        [to_text(m) for m in bmg.messages])
        total += bmg.count
    print(f"{len(files)} files, {total} messages of {folder} in {pack / 'Message'}")
    return 0


def read_ini(pack: Path) -> dict[str, str]:
    out = {}
    for line in (pack / "idioma.ini").read_text(encoding="utf-8-sig").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def cmd_check(pack: Path, rom_paths: list[Path]) -> int:
    problems = 0

    def problem(msg: str) -> None:
        nonlocal problems
        problems += 1
        print(msg)

    ini = read_ini(pack)
    base = ini.get("base", "")
    if base not in BASES:
        problem(f"idioma.ini: base={base!r}, not one of {', '.join(BASES)}")
        return 1
    if not ini.get("name"):
        problem("idioma.ini: no name=")
    folder = BASES[base]
    texts: dict[str, dict[int, str]] = {}
    for f in sorted((pack / "Message").glob("*.txt")):
        try:
            texts[f.stem] = read_text_file(f)
        except (ValueError, UnicodeDecodeError) as e:
            problem(f"{f.name}: {e}")
    # what the game itself does, in any of the ROMs and their languages: a pack made from one
    # version is right for the others when its codes, letters, empty lines and widths are like
    # those of the same message in any of them
    roms = [Rom(p) for p in rom_paths]
    measure = []   # each ROM's message font and the room its codes take
    for rom in roms:
        fonts = {p: Font(rom.read(p)) for p in rom.files if p.startswith("Font/") and p.endswith(".nftr")}
        msg_font = fonts.get("Font/DSZ2_msg.nftr") or next(iter(fonts.values()))
        measure.append((msg_font, code_room(rom, msg_font)))
    codes: dict[tuple[str, int], list[list[str]]] = {}
    layouts: dict[tuple[str, int], set[tuple[int, ...]]] = {}
    letters: dict[tuple[str, int], set[str]] = {}
    widest: dict[tuple[str, int], int] = {}   # its widest line
    box: dict[str, int] = {}   # the width of a file's text box: what its lines take
    for rom, (msg_font, room) in zip(roms, measure):
        for name in texts:
            p = f"{folder}/Message/{name}.bmg"
            if p in rom.files:
                for i, m in enumerate(Bmg(rom.read(p)).messages):
                    codes.setdefault((name, i), []).append(
                        sorted(re.sub(r"\|.*", "", t.group(0)) for t in TAG_RE.finditer(to_text(m))))
                    layouts.setdefault((name, i), set()).add(empty_lines(to_text(m)))
                    letters.setdefault((name, i), set()).update(visible(to_text(m)))
            widths = []
            for lang in [BASES[c] for c in rom.languages()]:
                if f"{lang}/Message/{name}.bmg" not in rom.files:
                    continue
                for i, m in enumerate(Bmg(rom.read(f"{lang}/Message/{name}.bmg")).messages):
                    w = [line_width(line, msg_font, room) for line in to_text(m).split("\n")]
                    widest[(name, i)] = max([widest.get((name, i), 0)] + w)
                    widths += [msg_font.width(visible(line)) for line in to_text(m).split("\n")]
            widths.sort()
            if widths:
                box[name] = max(box.get(name, 0), widths[len(widths) * 99 // 100])
    for rom, (msg_font, room) in zip(roms, measure):
        if folder not in [BASES[c] for c in rom.languages()]:
            problem(f"{rom.name}: has no {folder} text, the pack's base")
            continue
        for name, msgs in texts.items():
            p = f"{folder}/Message/{name}.bmg"
            if p not in rom.files:
                problem(f"{name}.txt: {rom.name} has no {p}")
                continue
            base_msgs = Bmg(rom.read(p)).messages
            count = len(base_msgs)
            for i, text in msgs.items():
                where = f"{name}.txt @{i}"
                if i >= count:
                    problem(f"{where}: {rom.name}'s {name} has messages 0-{count - 1}")
                    continue
                try:
                    to_bytes(text)
                except ValueError as e:
                    problem(f"{where}: {e}")
                    continue
                shown = visible(text)
                for ch in sorted(set(shown) - {"\n"} - letters.get((name, i), set())):
                    if ch not in msg_font.advance and ch not in MADE:
                        problem(f"{where}: the game's fonts have no {ch!r}")
                # the same codes as the text it replaces (in any order; the words of a plural aside)
                tags = [re.sub(r"\|.*", "", m.group(0)) for m in TAG_RE.finditer(to_text(base_msgs[i]))]
                mine = [re.sub(r"\|.*", "", m.group(0)) for m in TAG_RE.finditer(text)]
                if sorted(mine) not in codes.get((name, i), [sorted(tags)]):
                    problem(f"{where}: codes {' '.join(mine) or 'none'}, the original has {' '.join(tags) or 'none'}")
                limit = max(box.get(name, 0), widest.get((name, i), 0))
                lines = shown.split("\n")
                page = page_lines(to_text(base_msgs[i]), (2, 3) if name.startswith("demo") else (3, 2))
                if empty_lines(text) in layouts.get((name, i), set()):
                    page = None
                for k, line in enumerate(lines):
                    w = line_width(text.split("\n")[k], msg_font, room)
                    if limit and w > limit:
                        problem(f"{where} line {k + 1}: {w} px, wider than this text box ({limit} px): {line!r}")
                    if page and k % page == 0 and k < len(lines) - 1 and not line.strip():
                        problem(f"{where} line {k + 1}: an empty line starts a page (a page here is {page} "
                                f"lines; empty lines fill its last ones)")
    n = sum(len(m) for m in texts.values())
    print(f"{len(texts)} files, {n} messages: " + (f"{problems} problems" if problems else "no problems"))
    return 1 if problems else 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("export", help="write a pack's text files from your ROM")
    e.add_argument("rom", type=Path)
    e.add_argument("pack", type=Path)
    e.add_argument("--base", default="es", choices=sorted(BASES))
    c = sub.add_parser("check", help="check a pack against your ROMs")
    c.add_argument("pack", type=Path)
    c.add_argument("roms", type=Path, nargs="+")
    a = ap.parse_args()
    if a.cmd == "export":
        return cmd_export(a.rom, a.pack, a.base)
    return cmd_check(a.pack, a.roms)


if __name__ == "__main__":
    sys.exit(main())
