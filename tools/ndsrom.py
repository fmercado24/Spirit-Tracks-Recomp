#!/usr/bin/env python3
"""Nintendo DS ROM inspector / extractor for the spirit-tracks-recomp pipeline.

Pure Python 3, no dependencies. Works on the user's own ROM dump; nothing
extracted from it is meant to be committed or redistributed.

    python3 tools/ndsrom.py info    <rom.nds>
    python3 tools/ndsrom.py extract <rom.nds> <out_dir>

`extract` writes:
    header.bin            the 0x200-byte cartridge header (+ rest of the 0x4000 area)
    arm9.bin              ARM9 static module exactly as stored in the ROM
    arm9_dec.bin          ARM9 static module after BLZ decompression
    autoload/<addr>.bin   ARM9 autoload blocks (ITCM, DTCM, ...) split out
    arm7.bin              ARM7 static module
    overlays/ovNNN.bin    ARM9 overlays, decompressed
    files/...             NitroFS file tree
    rom.json              every number the later stages need
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
import zlib
from dataclasses import asdict, dataclass, field
from pathlib import Path

NITROCODE = 0xDEC00621  # marker at the end of the ARM9 module params / footer

# ROMs this project has been checked against (sha1 of the full .nds file).
KNOWN_ROMS = {
    "9e99cc803a14ce038eb908db585431f8254f09ee": "Spirit Tracks (Europe) BKIP rev 0",
    "1f0921b5e99db9d92d24710f1b004e4f3c997b73": "Spirit Tracks (USA) BKIE rev 0",
}


def u16(b: bytes, o: int) -> int:
    return struct.unpack_from("<H", b, o)[0]


def u32(b: bytes, o: int) -> int:
    return struct.unpack_from("<I", b, o)[0]


def crc16(data: bytes, crc: int = 0xFFFF) -> int:
    """CRC-16/MODBUS, the variant used by the DS BIOS and cartridge header."""
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def blz_decompress(data: bytes, end: int | None = None) -> bytes:
    """Undo Nintendo's 'backward LZ' (MI_UncompressBackward / BLZ).

    The compressed stream ends at `end` (default: end of `data`) with an
    8-byte footer: [enc_len:24 | hdr_len:8] [inc_len:32]. Everything before
    `end - enc_len` is stored uncompressed. Output grows by inc_len bytes.
    """
    if end is None:
        end = len(data)
    footer, inc_len = u32(data, end - 8), u32(data, end - 4)
    hdr_len, enc_len = footer >> 24, footer & 0xFFFFFF
    out = bytearray(data[:end]) + bytearray(inc_len)
    src = end - hdr_len
    dst = end + inc_len
    stop = end - enc_len
    while src > stop:
        src -= 1
        flags = out[src]
        for _ in range(8):
            if flags & 0x80:
                src -= 2
                hi, lo = out[src + 1], out[src]
                length = (hi >> 4) + 3
                disp = (((hi & 0x0F) << 8) | lo) + 3
                for _ in range(length):
                    dst -= 1
                    out[dst] = out[dst + disp]
            else:
                src -= 1
                dst -= 1
                out[dst] = out[src]
            flags <<= 1
            if src <= stop:
                break
    if dst != stop:
        raise ValueError(f"BLZ: output pointer ended at {dst:#x}, expected {stop:#x}")
    return bytes(out) + data[end:]


@dataclass
class Autoload:
    ram_address: int
    size: int
    bss_size: int
    kind: str  # itcm / dtcm / main / other


@dataclass
class Overlay:
    id: int
    ram_address: int
    ram_size: int
    bss_size: int
    sinit_start: int
    sinit_end: int
    file_id: int
    compressed: bool
    compressed_size: int
    rom_offset: int = 0
    rom_size: int = 0
    decompressed_size: int = 0


@dataclass
class Arm9Info:
    rom_offset: int
    entry: int
    ram_address: int
    rom_size: int
    module_params: int
    autoload_list: int
    autoload_list_end: int
    autoload_start: int
    bss_start: int
    bss_end: int
    compressed_static_end: int
    sdk_version: int
    decompressed_size: int = 0
    autoloads: list[Autoload] = field(default_factory=list)


class NdsRom:
    def __init__(self, path: Path):
        self.path = path
        self.data = path.read_bytes()
        d = self.data
        if len(d) < 0x4000:
            raise ValueError("file too small to be a DS ROM")
        self.title = d[0:12].rstrip(b"\0").decode("ascii", "replace")
        self.gamecode = d[12:16].decode("ascii", "replace")
        self.maker = d[16:18].decode("ascii", "replace")
        self.unitcode = d[0x12]
        self.version = d[0x1E]
        self.sha1 = hashlib.sha1(d).hexdigest()

    # --- header -----------------------------------------------------------
    def h(self, off: int) -> int:
        return u32(self.data, off)

    def checks(self) -> dict[str, bool | str]:
        d = self.data
        secure_id = d[0x4000:0x4008]
        if secure_id == bytes.fromhex("ffdeffe7ffdeffe7"):
            secure = "decrypted (standard dump)"
        elif secure_id == b"encryObj":
            secure = "decrypted, id intact"
        else:
            secure = "ENCRYPTED or unknown"
        return {
            "logo_crc_ok": u16(d, 0x15C) == crc16(d[0xC0:0x15C]) == 0xCF56,
            "header_crc_ok": u16(d, 0x15E) == crc16(d[0:0x15E]),
            "secure_area": secure,
            "known_dump": KNOWN_ROMS.get(self.sha1, "unknown (not tested)"),
        }

    # --- ARM9 static module -------------------------------------------------
    def arm9_raw(self) -> bytes:
        off, size = self.h(0x20), self.h(0x2C)
        return self.data[off:off + size]

    def arm9_info(self) -> Arm9Info:
        off, size, ram = self.h(0x20), self.h(0x2C), self.h(0x28)
        footer = self.data[off + size:off + size + 12]
        if len(footer) < 12 or u32(footer, 0) != NITROCODE:
            raise ValueError("ARM9 nitrocode footer not found")
        mp_off = u32(footer, 4)
        raw = self.arm9_raw()
        mp = struct.unpack_from("<9I", raw, mp_off)
        if mp[7] != 0xDEC00621 or mp[8] != 0x2106C0DE:
            raise ValueError(f"ARM9 module params not found at {mp_off:#x}")
        return Arm9Info(
            rom_offset=off, entry=self.h(0x24), ram_address=ram, rom_size=size,
            module_params=ram + mp_off,
            autoload_list=mp[0], autoload_list_end=mp[1], autoload_start=mp[2],
            bss_start=mp[3], bss_end=mp[4], compressed_static_end=mp[5],
            sdk_version=mp[6],
        )

    def arm9_decompressed(self, info: Arm9Info) -> bytes:
        raw = self.arm9_raw()
        if not info.compressed_static_end:
            dec = bytearray(raw)
        else:
            end = info.compressed_static_end - info.ram_address
            dec = bytearray(blz_decompress(raw, end))
        # Mark it decompressed the same way the SDK does after unpacking.
        mp_off = info.module_params - info.ram_address
        struct.pack_into("<I", dec, mp_off + 0x14, 0)
        info.decompressed_size = len(dec)
        return bytes(dec)

    def autoloads(self, info: Arm9Info, dec: bytes) -> list[tuple[Autoload, bytes]]:
        base = info.ram_address
        out = []
        pos = info.autoload_start - base
        for ent in range(info.autoload_list, info.autoload_list_end, 12):
            addr, size, bss = struct.unpack_from("<3I", dec, ent - base)
            if 0x01FF8000 <= addr < 0x02000000 or addr < 0x00008000:
                kind = "itcm"
            elif 0x02000000 <= addr < 0x03000000 and size + bss <= 0x4000 and addr >= 0x027C0000:
                kind = "dtcm"
            elif 0x02000000 <= addr < 0x03000000:
                kind = "main"
            else:
                kind = "other"
            out.append((Autoload(addr, size, bss, kind), dec[pos:pos + size]))
            pos += size
        info.autoloads = [a for a, _ in out]
        return out

    # --- overlays and file system --------------------------------------------
    def fat(self) -> list[tuple[int, int]]:
        off, size = self.h(0x48), self.h(0x4C)
        return [struct.unpack_from("<II", self.data, off + i) for i in range(0, size, 8)]

    def overlays9(self) -> list[Overlay]:
        off, size = self.h(0x50), self.h(0x54)
        fat = self.fat()
        ovs = []
        for i in range(0, size, 32):
            f = struct.unpack_from("<8I", self.data, off + i)
            ov = Overlay(id=f[0], ram_address=f[1], ram_size=f[2], bss_size=f[3],
                         sinit_start=f[4], sinit_end=f[5], file_id=f[6],
                         compressed=bool(f[7] & 0x01000000),
                         compressed_size=f[7] & 0xFFFFFF)
            start, end = fat[ov.file_id]
            ov.rom_offset, ov.rom_size = start, end - start
            ovs.append(ov)
        return ovs

    def overlay_data(self, ov: Overlay) -> bytes:
        blob = self.data[ov.rom_offset:ov.rom_offset + ov.rom_size]
        if ov.compressed:
            blob = blz_decompress(blob, ov.compressed_size or len(blob))
        ov.decompressed_size = len(blob)
        if len(blob) != ov.ram_size:
            raise ValueError(f"overlay {ov.id}: got {len(blob):#x} bytes, table says {ov.ram_size:#x}")
        return blob

    def code_crc32(self) -> int:
        """CRC-32 of the game's code, which the port checks (runtime/setup.cpp): the ARM9
        binary after its first 2 KB (encrypted in some dumps), the ARM9 overlay table and
        every overlay's file, in the table's order."""
        off, size = self.h(0x20), self.h(0x2C)
        crc = zlib.crc32(self.data[off + 0x800:off + size])
        toff, tsize = self.h(0x50), self.h(0x54)
        crc = zlib.crc32(self.data[toff:toff + tsize], crc)
        for ov in self.overlays9():
            crc = zlib.crc32(self.data[ov.rom_offset:ov.rom_offset + ov.rom_size], crc)
        return crc

    def file_tree(self) -> dict[int, str]:
        """Map NitroFS file id -> path, walking the FNT."""
        base = self.h(0x40)
        d = self.data
        names: dict[int, str] = {}

        def walk(dir_id: int, prefix: str) -> None:
            entry = base + (dir_id & 0xFFF) * 8
            sub_off, first_file = u32(d, entry), u16(d, entry + 4)
            p = base + sub_off
            file_id = first_file
            while True:
                tl = d[p]
                p += 1
                if tl == 0:
                    break
                n = tl & 0x7F
                name = d[p:p + n].decode("ascii", "replace")
                p += n
                if tl & 0x80:
                    sub = u16(d, p)
                    p += 2
                    walk(sub, f"{prefix}{name}/")
                else:
                    names[file_id] = prefix + name
                    file_id += 1

        walk(0xF000, "")
        return names


def hx(v: int) -> str:
    return f"0x{v:08X}"


def cmd_info(rom: NdsRom) -> None:
    a9 = rom.arm9_info()
    dec = rom.arm9_decompressed(a9)
    autoloads = rom.autoloads(a9, dec)
    ovs = rom.overlays9()
    for ov in ovs:
        rom.overlay_data(ov)
    files = rom.file_tree()
    print(f"Title      {rom.title}   gamecode {rom.gamecode}   maker {rom.maker}   "
          f"unit {rom.unitcode}   rev {rom.version}")
    print(f"SHA-1      {rom.sha1}")
    for k, v in rom.checks().items():
        print(f"  {k:14s} {v}")
    sdk = a9.sdk_version
    print(f"NitroSDK   {sdk >> 24}.{(sdk >> 16) & 0xFF}.{sdk & 0xFFFF}  (raw {hx(sdk)})")
    print(f"ARM9       entry {hx(a9.entry)}  load {hx(a9.ram_address)}  rom size {a9.rom_size:#x}"
          f"  -> decompressed {a9.decompressed_size:#x}")
    print(f"           module params {hx(a9.module_params)}  .bss {hx(a9.bss_start)}-{hx(a9.bss_end)}")
    for al, blob in autoloads:
        print(f"  autoload {al.kind:5s} {hx(al.ram_address)}  size {al.size:#8x}  bss {al.bss_size:#8x}")
    print(f"ARM7       entry {hx(rom.h(0x34))}  load {hx(rom.h(0x38))}  size {rom.h(0x3C):#x}")
    code = sum(o.ram_size for o in ovs)
    print(f"Overlays   {len(ovs)} (ARM9), {sum(o.compressed for o in ovs)} compressed, "
          f"{code / 1024:.0f} KiB decompressed in total")
    slots: dict[int, list[int]] = {}
    for o in ovs:
        slots.setdefault(o.ram_address, []).append(o.id)
    print(f"           {len(slots)} distinct load addresses:")
    for addr in sorted(slots):
        ids = slots[addr]
        size = max(o.ram_size + o.bss_size for o in ovs if o.ram_address == addr)
        print(f"             {hx(addr)}  {len(ids):3d} overlay(s), up to {size / 1024:6.1f} KiB")
    print(f"NitroFS    {len(files)} named files, {len(rom.fat())} FAT entries")


def cmd_extract(rom: NdsRom, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    a9 = rom.arm9_info()
    dec = rom.arm9_decompressed(a9)
    (out / "header.bin").write_bytes(rom.data[:0x4000])
    (out / "arm9.bin").write_bytes(rom.arm9_raw())
    (out / "arm9_dec.bin").write_bytes(dec)
    (out / "autoload").mkdir(exist_ok=True)
    for al, blob in rom.autoloads(a9, dec):
        (out / "autoload" / f"{al.kind}_{al.ram_address:08X}.bin").write_bytes(blob)
    a7off, a7size = rom.h(0x30), rom.h(0x3C)
    (out / "arm7.bin").write_bytes(rom.data[a7off:a7off + a7size])

    ovs = rom.overlays9()
    (out / "overlays").mkdir(exist_ok=True)
    for ov in ovs:
        (out / "overlays" / f"ov{ov.id:03d}.bin").write_bytes(rom.overlay_data(ov))

    fat = rom.fat()
    files = rom.file_tree()
    froot = out / "files"
    for fid, name in files.items():
        start, end = fat[fid]
        dest = froot / name
        if ".." in Path(name).parts or Path(name).is_absolute():
            raise ValueError(f"refusing odd path in FNT: {name!r}")
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(rom.data[start:end])

    meta = {
        "rom": {"title": rom.title, "gamecode": rom.gamecode, "version": rom.version,
                "sha1": rom.sha1, "code_crc32": f"{rom.code_crc32():08x}", **rom.checks()},
        "arm9": asdict(a9),
        "arm7": {"rom_offset": a7off, "entry": rom.h(0x34), "ram_address": rom.h(0x38),
                 "size": a7size},
        "overlays": [asdict(o) for o in ovs],
        "files": {str(fid): {"name": files[fid], "offset": fat[fid][0],
                             "size": fat[fid][1] - fat[fid][0]} for fid in sorted(files)},
    }
    (out / "rom.json").write_text(json.dumps(meta, indent=1))
    print(f"extracted to {out}: arm9 {len(dec):#x} bytes, {len(ovs)} overlays, {len(files)} files")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_info = sub.add_parser("info", help="print what is inside the ROM")
    p_info.add_argument("rom", type=Path)
    p_ext = sub.add_parser("extract", help="unpack code, overlays and files")
    p_ext.add_argument("rom", type=Path)
    p_ext.add_argument("out", type=Path)
    args = ap.parse_args()
    rom = NdsRom(args.rom)
    if rom.gamecode[:3] != "BKI":
        print(f"warning: gamecode {rom.gamecode} is not Spirit Tracks (BKIx)", file=sys.stderr)
    if args.cmd == "info":
        cmd_info(rom)
    else:
        cmd_extract(rom, args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
