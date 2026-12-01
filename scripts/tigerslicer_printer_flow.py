#!/usr/bin/env python3
"""TigerSlicer's printer flow limits: machine_max_volumetric_speed for the bundled printers.

The max volumetric speed is a printer setting in TigerSlicer (one value per nozzle), not a filament
setting. A printer that does not set it gets DEFAULT (what the PLA profile allowed while the limit was a
filament setting). This script writes a lower value into the printer profiles whose manufacturer never
goes that high: for each printer and nozzle it takes the highest filament_max_volumetric_speed among the
manufacturer's own filament profiles that are compatible with it, and writes that when it is below
DEFAULT.

TigerSlicer ships no manufacturer filament profiles, so they are read from an OrcaSlicer checkout (the
profiles of the OrcaSlicer version TigerSlicer is based on):

Usage: scripts/tigerslicer_printer_flow.py <OrcaSlicer>/resources/profiles   (from the repository root)

Running it again changes nothing. A vendor whose printer profiles changed gets its version raised, so
that installed copies pick the profiles up.
"""
import collections
import glob
import json
import os
import re
import sys

PROFILES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "resources", "profiles")
LIBRARY = "OrcaFilamentLibrary"
KEY = "machine_max_volumetric_speed"
DEFAULT = 15.0  # DEFAULT_MACHINE_MAX_VOLUMETRIC_SPEED in src/libslic3r/PrintConfig.hpp
KEY_PATTERN = re.compile(r'\n[ \t]*"' + KEY + r'"[ \t]*:[ \t]*\[[^\]]*\][ \t]*,')


def load_dir(root: str, vendor: str, kind: str) -> dict:
    """Profiles of one kind of one vendor, as {name: (path, json)}."""
    out = {}
    for path in glob.glob(os.path.join(root, vendor, kind, "**", "*.json"), recursive=True):
        try:
            with open(path, encoding="utf-8") as f:
                profile = json.load(f)
        except (OSError, ValueError) as error:
            print(f"skipped {path}: {error}", file=sys.stderr)
            continue
        if "name" in profile:
            out[profile["name"]] = (path, profile)
    return out


def resolve(by_name: dict, profile: dict | None, key: str, fallback: dict | None = None):
    """The value of key in a profile or the nearest parent that sets it."""
    for _ in range(30):
        if profile is None:
            return None
        if key in profile:
            return profile[key]
        parent = profile.get("inherits")
        entry = by_name.get(parent) or (fallback or {}).get(parent)
        profile = entry[1] if entry else None
    return None


def as_list(value) -> list[str]:
    """Profile values are a string or a list of strings; a string may hold several, comma separated."""
    if value is None:
        return []
    items = value if isinstance(value, list) else [value]
    return [part.strip() for item in items for part in str(item).split(",")]


def filament_limits(upstream: str, vendor: str, library: dict) -> list[tuple]:
    """(limits, compatible printers, variants, has condition) of the vendor's printable filaments."""
    filaments = load_dir(upstream, vendor, "filament")
    out = []
    for _, filament in filaments.values():
        if filament.get("instantiation") != "true":
            continue
        limits = []
        for text in as_list(resolve(filaments, filament, "filament_max_volumetric_speed", library)):
            try:
                limits.append(float(text))
            except ValueError:
                pass  # "nil"
        if not limits:
            continue
        out.append((limits,
                    resolve(filaments, filament, "compatible_printers", library) or [],
                    resolve(filaments, filament, "filament_extruder_variant", library) or [],
                    bool(resolve(filaments, filament, "compatible_printers_condition", library))))
    return out


def highest_limit(filaments: list[tuple], printer_name: str, allowed_variants: set[str] | None) -> float:
    """The highest limit among the filaments compatible with the printer, 0 when there is none."""
    best = 0.0
    for limits, printers, variants, has_condition in filaments:
        if printers:
            if printer_name not in printers:
                continue
        elif has_condition:
            continue  # compatibility decided by an expression: not evaluated here
        if variants and allowed_variants is not None and len(variants) == len(limits):
            values = [limit for limit, variant in zip(limits, variants) if variant in allowed_variants]
        else:
            values = limits if variants else limits[:1]
        best = max([best] + values)
    return best


def printer_values(machines: dict, machine: dict, filaments: list[tuple]) -> list[float] | None:
    """machine_max_volumetric_speed for a printer, or None when every nozzle takes DEFAULT."""
    nozzles = max(1, len(as_list(resolve(machines, machine, "nozzle_diameter"))))
    variant_list = resolve(machines, machine, "extruder_variant_list") or []
    limits = []
    for extruder in range(nozzles):
        allowed = None
        if variant_list:
            allowed = set(as_list(variant_list[extruder] if extruder < len(variant_list) else variant_list[0]))
        highest = highest_limit(filaments, machine["name"], allowed)
        limits.append(min(DEFAULT, highest) if highest > 0 else DEFAULT)
    if all(limit >= DEFAULT for limit in limits):
        return None
    # One value per nozzle, or one per nozzle variant when the printer lists several.
    variant_ids = as_list(resolve(machines, machine, "printer_extruder_id"))
    if len(variant_ids) > nozzles:
        return [limits[min(max(int(i), 1), nozzles) - 1] for i in variant_ids]
    return limits


def rewrite(path: str, values: list[float] | None) -> bool:
    """Sets or removes the key in a printer profile, keeping the file's formatting. True when it changed."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    stripped = KEY_PATTERN.sub("", text)
    new_text = stripped
    if values is not None:
        name_line = re.search(r'\n([ \t]*)"name"[ \t]*:[^\n]*,\n', stripped)
        if name_line is None:
            raise ValueError(f"{path}: no \"name\" line to add the limit after")
        indent = name_line.group(1)
        items = ("," + "\n" + indent * 2).join(f'"{value:g}"' for value in values)
        entry = f'{indent}"{KEY}": [\n{indent * 2}{items}\n{indent}],\n'
        new_text = stripped[:name_line.end()] + entry + stripped[name_line.end():]
        if json.loads(new_text).get(KEY) != [f"{value:g}" for value in values]:
            raise ValueError(f"{path}: the limit did not go in as intended")
    if new_text == text:
        return False
    with open(path, "w", encoding="utf-8") as f:
        f.write(new_text)
    return True


def raise_version(vendor: str) -> None:
    """Raises the last part of the vendor's version, so installed profiles are replaced."""
    path = os.path.join(PROFILES, vendor + ".json")
    with open(path, encoding="utf-8") as f:
        text = f.read()
    match = re.search(r'("version"[ \t]*:[ \t]*")([0-9.]+)\.([0-9]+)(")', text)
    if match is None:
        raise ValueError(f"{path}: no version to raise")
    last = str(int(match.group(3)) + 1).zfill(len(match.group(3)))
    with open(path, "w", encoding="utf-8") as f:
        f.write(text[:match.start()] + match.group(1) + match.group(2) + "." + last + match.group(4) + text[match.end():])


def main() -> None:
    if len(sys.argv) != 2 or not os.path.isdir(os.path.join(sys.argv[1], LIBRARY)):
        sys.exit(__doc__)
    upstream = sys.argv[1]
    library = load_dir(upstream, LIBRARY, "filament")
    counts = collections.Counter()
    lowered = []
    for vendor in sorted(d for d in os.listdir(PROFILES) if os.path.isdir(os.path.join(PROFILES, d, "machine"))):
        machines = load_dir(PROFILES, vendor, "machine")
        filaments = filament_limits(upstream, vendor, library)
        changed = False
        for name, (path, machine) in sorted(machines.items()):
            if machine.get("instantiation") != "true" or machine.get("type") != "machine":
                continue
            values = printer_values(machines, machine, filaments)
            counts["printers"] += 1
            if values is not None:
                counts["below the default"] += 1
                lowered.append((vendor, name, values))
            if rewrite(path, values):
                changed = True
                counts["files changed"] += 1
        if changed:
            raise_version(vendor)
            counts["vendors changed"] += 1
    for vendor, name, values in lowered:
        print(f"{vendor}: {name}: {', '.join(f'{value:g}' for value in values)}")
    print(", ".join(f"{count} {what}" for what, count in counts.items()) or "no printers found")


if __name__ == "__main__":
    main()
