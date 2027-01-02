#!/usr/bin/env python3
"""
Extract the authoritative Disney Infinity 3.0 SKU database from
`assets/presentation/virtualreaderpc_data.lua` into `data/sku_database.json`.

Covers:
  - AvatarData       -> category "avatar" (1.0, 2.0, 3.0, Crystal, Light FX, modded)
  - HexCoinData      -> category "hex_disc"
  - RoundCoinData    -> category "round_disc"
  - PlaysetData      -> category "playset"
  - ToyBoxGameData   -> category "toybox_game"
"""

import json
import os
import re
from pathlib import Path


SECTIONS = {
    "VirtualReaderPC_Data.AvatarData": "avatar",
    "VirtualReaderPC_Data.HexCoinData": "hex_disc",
    "VirtualReaderPC_Data.RoundCoinData": "round_disc",
    "VirtualReaderPC_Data.PlaysetData": "playset",
    "VirtualReaderPC_Data.ToyBoxGameData": "toybox_game",
}

# Franchise / character LED theme colors (RGB)
FRANCHISE_COLORS = {
    "StarWars": [30, 144, 255],
    "Starwars": [30, 144, 255],
    "Marvel": [220, 35, 35],
    "Disney": [0, 180, 255],
    "Pixar": [255, 190, 0],
}

NAME_COLOR_HINTS = {
    "Anakin": [30, 144, 255],
    "Ahsoka": [220, 240, 255],
    "ObiWan": [30, 144, 255],
    "Yoda": [30, 220, 60],
    "Luke": [30, 220, 60],
    "Vader": [255, 20, 20],
    "Maul": [255, 20, 20],
    "KyloRen": [255, 25, 25],
    "BobaFett": [40, 180, 80],
    "Hulk": [30, 220, 40],
    "IronMan": [255, 60, 20],
    "CaptainAmerica": [20, 100, 255],
    "Thor": [100, 190, 255],
    "SpiderMan": [230, 25, 40],
    "Elsa": [120, 220, 255],
    "Anna": [210, 60, 180],
    "Joy": [255, 230, 40],
    "Anger": [255, 30, 20],
    "Sadness": [40, 110, 255],
    "Disgust": [60, 220, 80],
    "Fear": [170, 60, 255],
    "Buzz": [120, 230, 40],
    "Mickey": [255, 50, 50],
}


OFFICIAL_PLAYSET_NAMES = {
    "IGP_PLAYSET_InsideOut": "Inside Out",
    "IGP_PLAYSET_TheCloneWars": "Star Wars: Twilight of the Republic",
    "IGP_PLAYSET_Empire": "Star Wars: Rise Against the Empire",
    "IGP_PLAYSET_PlaysetX": "Star Wars: The Force Awakens",
    "IGP_PLAYSET_BattleArena": "Marvel Battlegrounds",
    "IGP_PLAYSET_FindingDory": "Finding Dory",
    "IGP_PLAYSET_Speedway": "Toy Box Speedway",
    "IGP_PLAYSET_Takeover": "Toy Box Takeover",
}


def prettify_name(internal_name: str, category: str) -> str:
    if internal_name in OFFICIAL_PLAYSET_NAMES:
        return OFFICIAL_PLAYSET_NAMES[internal_name]
    s = internal_name
    for prefix in ("IGP_PLAYSET_", "IGP_COIN_", "IGP_HEX_", "IGP_ROUND_", "LFX_", "AV_"):
        if s.startswith(prefix):
            if prefix == "LFX_":
                s = s[len(prefix):] + " (Light FX)"
            else:
                s = s[len(prefix):]
            break
    # Strip 3-letter franchise prefix like AVG_, TCW_, EMP_, OUT_, FRO_, etc.
    if re.match(r"^[A-Z0-9]{2,4}_", s):
        s = s.split("_", 1)[1]
    s = s.replace("_", " ")
    # Split CamelCase nicely
    s = re.sub(r"([a-z])([A-Z])", r"\1 \2", s)
    return s.strip()


def pick_led_rgb(internal_name: str, metadata: str, category: str) -> list[int]:
    if category in ("playset", "toybox_game"):
        return [255, 190, 0]
    if category == "hex_disc":
        return [255, 140, 0]
    for hint, rgb in NAME_COLOR_HINTS.items():
        if hint.lower() in internal_name.lower():
            return rgb
    for fran, rgb in FRANCHISE_COLORS.items():
        if fran.lower() in metadata.lower():
            return rgb
    return [0, 160, 255]


def extract_table_body(text: str, table_name: str) -> str:
    m = re.search(rf"^{re.escape(table_name)}\s*=\s*\{{", text, re.M)
    if not m:
        return ""
    pos = m.end()
    depth = 1
    in_str = False
    while pos < len(text) and depth > 0:
        ch = text[pos]
        if ch == '"' and (pos == 0 or text[pos - 1] != "\\"):
            in_str = not in_str
        elif not in_str:
            if ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
        pos += 1
    return text[m.end() : pos - 1]


def strip_lua_comments(text: str) -> str:
    lines = []
    for line in text.splitlines():
        stripped = line.lstrip()
        if stripped.startswith("--"):
            continue
        lines.append(line)
    return "\n".join(lines)


def parse_entries(body: str, category: str) -> list[dict]:
    clean = strip_lua_comments(body)
    entries = []
    pos = 0
    while pos < len(clean):
        start = clean.find("{", pos)
        if start == -1:
            break
        depth = 1
        i = start + 1
        in_str = False
        while i < len(clean) and depth > 0:
            ch = clean[i]
            if ch == '"' and clean[i - 1] != "\\":
                in_str = not in_str
            elif not in_str:
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
            i += 1
        block = clean[start + 1 : i - 1]
        pos = i

        name_m = re.search(r'\bName\s*=\s*"([^"]+)"', block)
        sku_m = re.search(r'\bsku_id\s*=\s*"(\d+)"', block)
        if not name_m or not sku_m:
            continue

        internal_name = name_m.group(1)
        sku = int(sku_m.group(1))
        icon_m = re.search(r'\bIcon\s*=\s*"([^"]*)"', block)
        meta_m = re.search(r'\bMetaData\s*=\s*"([^"]*)"', block)

        icon = icon_m.group(1) if icon_m else ""
        metadata = meta_m.group(1) if meta_m else ""
        franchise = metadata.split(",")[0].strip() if metadata else "Disney"

        entries.append(
            {
                "model_id": sku,
                "game_sku": sku,
                "category": category,
                "internal_name": internal_name,
                "display_name": prettify_name(internal_name, category),
                "icon": icon,
                "franchise": franchise,
                "led_rgb": pick_led_rgb(internal_name, metadata, category),
                "pc_supported": True,
            }
        )
    return entries


def main():
    script_dir = Path(__file__).resolve().parent
    base_revival_dir = script_dir.parent
    game_root = base_revival_dir.parent.parent
    lua_path = game_root / "assets" / "presentation" / "virtualreaderpc_data.lua"
    out_path = base_revival_dir / "data" / "sku_database.json"

    text = lua_path.read_text(encoding="utf-8", errors="ignore")
    toys_by_id: dict[int, dict] = {}
    counts: dict[str, int] = {}

    for table_name, category in SECTIONS.items():
        body = extract_table_body(text, table_name)
        items = parse_entries(body, category)
        counts[category] = len(items)
        for item in items:
            toys_by_id[item["model_id"]] = item

    # Sort deterministically by model_id
    sorted_toys = [toys_by_id[k] for k in sorted(toys_by_id.keys())]

    out_path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "version": 1,
        "source": "assets/presentation/virtualreaderpc_data.lua",
        "counts": counts,
        "total": len(sorted_toys),
        "toys": sorted_toys,
    }
    out_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    print(f"[OK] Wrote {len(sorted_toys)} toys to {out_path}")
    for cat, cnt in counts.items():
        print(f"  - {cat}: {cnt}")


if __name__ == "__main__":
    main()
