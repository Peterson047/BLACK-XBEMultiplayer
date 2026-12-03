#!/usr/bin/env python3
"""Read the weapon inventory of the verified local BLACK disc revision.

This is a version-bound static inspector, not a general GlobData loader. It
does not extract assets, execute the game, or identify character factions.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from extract_mp_map import XboxIso
from prepare_pvp_audio import key_of

EXPECTED_GLOBAL = "3de792bc989fd179821315d3329f9f5a49870b09f1149f5c82e917c5edfcd219"
EXPECTED_LANGUAGE = "5b639425579ef3363798e827f9cc3b612945a353a094ba9b66edbddd24b6eff9"
TABLE = 0x1BF110


def inspect(iso_path):
    iso = XboxIso(str(iso_path))
    try:
        sources = {}

        def read(parts, expected):
            entry = iso.find(parts)
            if entry is None or entry.is_dir:
                raise ValueError("Resource absent: " + "/".join(parts))
            iso.file.seek(entry.offset)
            data = iso.file.read(entry.size)
            digest = hashlib.sha256(data).hexdigest()
            if len(data) != entry.size or digest != expected:
                raise ValueError("Unsupported resource revision: " + "/".join(parts))
            sources["/".join(parts)] = {
                "iso_offset": entry.offset, "bytes": len(data), "sha256": digest,
            }
            return data

        glob = read(["GlobData.bin"], EXPECTED_GLOBAL)
        language = read(["language", "strings", "MainUK.bin"], EXPECTED_LANGUAGE)
        count, table = struct.unpack_from("<II", language, 8)
        strings = {}
        for index, offset in enumerate(struct.unpack_from("<" + "I" * count, language, table)):
            key = struct.unpack_from("<I", language, offset)[0]
            text = language[offset + 4:language.index(0, offset + 4)].decode("latin1")
            strings[key] = {"index": index, "offset": offset, "text": text}

        resources = {}
        for level in iso.find(["levels"]).children:
            directory = iso.find(["levels", level.name, "fpguns"])
            if directory is None:
                continue
            for entry in directory.children:
                if not entry.is_dir and entry.name.lower().endswith(".db"):
                    stem = entry.name.rsplit(".", 1)[0]
                    resources.setdefault(key_of(stem), []).append(
                        "levels/" + level.name + "/fpguns/" + entry.name)

        # Header encodes 17 entries, stride 0x20. Each serialized pointer is
        # relative to its owning entry, matching all 11 existing loadout keys.
        if glob[TABLE - 15] != 17 or struct.unpack_from("<I", glob, TABLE - 12)[0] != 16:
            raise ValueError("Weapon table header does not match the verified layout")
        weapons = []
        for index in range(17):
            at = TABLE + index * 0x20
            values = struct.unpack_from("<8I", glob, at)
            definition = at + values[2]
            first_person = at + values[3]
            ui_record = at + values[6]
            if glob[first_person:first_person + 8] != glob[at:at + 8]:
                raise ValueError("First-person record key mismatch")
            string_key = struct.unpack_from("<I", glob, ui_record + 12)[0]
            if string_key not in strings or glob[at:at + 8] not in resources:
                raise ValueError("Weapon reference unresolved")
            weapons.append({
                "wire_id": index + 1,
                "entry_offset": at,
                "key_a": f"{values[0]:08X}", "key_b": f"{values[1]:08X}",
                "definition_offset": definition,
                "first_person_offset": first_person,
                "ui_offset": ui_record,
                "string_key": f"{string_key:08X}",
                "name": strings[string_key],
                "first_person_candidates": resources[glob[at:at + 8]],
            })
        return {
            "scope": "static, exact verified disc revision; no native equipment/render validation",
            "sources": sources, "weapon_count": len(weapons), "weapons": weapons,
            "unknowns": ["Black Ops/Seventh Wave character resource mapping",
                         "M240 requested product identity", "native TDM arsenal acceptance"],
        }
    finally:
        iso.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, default=Path(__file__).resolve().parent.parent / "assets/Black.iso")
    args = parser.parse_args()
    try:
        print(json.dumps(inspect(args.iso), indent=2, ensure_ascii=False))
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"{error}\n")
