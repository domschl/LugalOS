#!/usr/bin/env python3
"""
Pack Moonbase Lambda sprites and textures into a single binary asset pack
(`moonbase.pak`) for on-demand loading from `/sd0/games/moonbase.pak` or
`/nvme0/games/moonbase.pak`.
"""

import argparse
import re
import struct
import zlib
from pathlib import Path

MPAK_MAGIC = b"MPAK"
MPAK_VERSION = 1

SPRITE_SPECS: tuple[tuple[str, int], ...] = (
    ("g_sprite_lander", 4096),
    ("g_sprite_solar_array", 3072),
    ("g_sprite_battery_bank", 3072),
    ("g_sprite_habitat_dome", 7680),
    ("g_sprite_sinterer", 3072),
    ("g_sprite_o2_extractor", 3072),
    ("g_sprite_hydrolox_plant", 7680),
    ("g_sprite_cryo_dewar", 3072),
    ("g_sprite_landing_pad", 57344),
    ("g_sprite_starship", 6144),
)


def extract_c_array(source_text: str, symbol: str, expected_len: int, fmt_char: str) -> bytes:
    """Extract a C array literal by symbol name and pack as little-endian bytes."""
    pattern = re.compile(
        rf"\b{re.escape(symbol)}\s*\[[^\]]*\]\s*=\s*\{{(.*?)\}};",
        re.DOTALL,
    )
    match = pattern.search(source_text)
    if not match:
        raise ValueError(f"Array '{symbol}' not found")
    body = match.group(1)
    tokens = re.findall(r"0x[0-9a-fA-F]+|\d+", body)
    if len(tokens) != expected_len:
        raise ValueError(
            f"Array '{symbol}' has {len(tokens)} elements, expected {expected_len}"
        )
    values = [int(tok, 0) for tok in tokens]
    return struct.pack(f"<{expected_len}{fmt_char}", *values)


def build_pack(sprites_c: Path, textures_c: Path) -> bytes:
    sprites_src = sprites_c.read_text(encoding="utf-8")
    textures_src = textures_c.read_text(encoding="utf-8")

    sprite_chunks = [
        extract_c_array(sprites_src, sym, count, "H")
        for sym, count in SPRITE_SPECS
    ]
    sprite_blob = b"".join(sprite_chunks)

    regolith_pal = extract_c_array(textures_src, "g_tex_regolith_pal", 16, "H")
    regolith_4bit = extract_c_array(textures_src, "g_tex_regolith_4bit", 8192, "B")
    cliff_blob = extract_c_array(textures_src, "g_tex_cliff", 8192, "H")

    payload = sprite_blob + regolith_pal + regolith_4bit + cliff_blob
    crc = zlib.crc32(payload) & 0xFFFFFFFF

    header = struct.pack(
        "<4s7I",
        MPAK_MAGIC,
        MPAK_VERSION,
        len(payload),
        crc,
        len(sprite_blob),
        len(regolith_pal),
        len(regolith_4bit),
        len(cliff_blob),
    )
    return header + payload


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sprites", required=True, type=Path, help="Path to moon_sprites.c")
    ap.add_argument("--textures", required=True, type=Path, help="Path to moon_textures.c")
    ap.add_argument("--out", required=True, type=Path, help="Output moonbase.pak path")
    args = ap.parse_args()

    pack = build_pack(args.sprites, args.textures)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    if args.out.exists() and args.out.read_bytes() == pack:
        return
    args.out.write_bytes(pack)
    print(f"[moonbase] packed {len(pack)} bytes -> {args.out}")


if __name__ == "__main__":
    main()
