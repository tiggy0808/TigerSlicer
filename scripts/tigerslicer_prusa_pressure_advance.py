#!/usr/bin/env python3
"""TigerSlicer's table of the pressure advance Prusa sets for its printers.

Prusa's firmware keeps no pressure advance of its own: PrusaSlicer's filament profiles set it in their start
G-code (M572 S, or M900 K on the printers without input shaping), with a value for each nozzle diameter.
TigerSlicer has one filament per material and no such G-code, so it writes that value itself (see
src/libslic3r/GCode/PrusaPressureAdvance.cpp). This script reads the values out of PrusaSlicer's profile
bundle and writes them to src/libslic3r/GCode/PrusaPressureAdvanceTable.inc.

For each printer model, nozzle and filament type it evaluates the start G-code of every filament profile
that PrusaSlicer offers for that printer, and takes the value of the "Generic <type>" profile, or where
there is none the value most of the profiles of that type set.

The bundle is PrusaResearch/<version>.ini of https://github.com/prusa3d/PrusaSlicer-settings-prusa-fff

Usage: scripts/tigerslicer_prusa_pressure_advance.py <PrusaResearch .ini>   (from the repository root)

The conditions of the bundle are evaluated with eval() after being rewritten token by token (names become
dictionary lookups, there are no calls), so only run it on a bundle from the repository above.
"""
import collections
import os
import re
import sys

OUTPUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "libslic3r", "GCode",
                      "PrusaPressureAdvanceTable.inc")
NOZZLES = (0.25, 0.3, 0.4, 0.5, 0.6, 0.8)
# The name the firmware checks with M862.3 (MINI with input shaping is MINIIS here) -> PrusaSlicer's printer_model.
MODELS = {
    "COREONE": "COREONE", "COREONEL": "COREONEL", "COREONEINDX": "COREONE_INDX4T", "MK4S": "MK4S", "MK4": "MK4IS",
    "XL": "XLIS", "MK3.5": "MK3.5", "MINIIS": "MINIIS", "MINI": "MINI", "MK3S": "MK3S",
}
MATERIALS = ("ABS", "ASA", "BVOH", "CPE", "FLEX", "HIPS", "PA", "PC", "PCTG", "PEEK", "PEI", "PEKK", "PET", "PETG",
             "PLA", "PP", "PPA", "PPS", "PVA", "PVB")
HIGH_TEMPERATURE_HOTEND = "HT400"  # in the notes of the printers with the hotend PPA, PPS, PEEK and PEKK need
MAX_PRESSURE_ADVANCE = 2.0  # anything above is a Linear Advance 1.0 value of the 8-bit firmware
TOKEN = re.compile(r'\s*(=~|!~|==|!=|>=|<=|&&|\|\||<|>|\(|\)|\[|\]|!|/(?:[^/\\]|\\.)*/|"[^"]*"|[A-Za-z_]\w*|[0-9.]+)')
TAG = re.compile(r"\{(if|elsif|else|endif)\b([^}]*)\}")
PA_LINE = re.compile(r"^\s*(M572\s+S|M900\s+K)\s*([0-9.]+)", re.M)
MATCH = r"(V\['\w+'\](?:\[[^\]]*\])?)@{}@('(?:[^'\\]|\\.)*'|\"(?:[^\"\\]|\\.)*\")"


def read_bundle(path: str) -> dict:
    """The sections of a PrusaSlicer bundle, as {"filament:name": {key: value}}."""
    sections, current = {}, None
    with open(path, encoding="utf-8") as bundle:
        for line in bundle:
            line = line.rstrip("\n")
            header = re.match(r"^\[(.+)\]$", line)
            if header:
                current = sections.setdefault(header.group(1), {})
            elif current is not None and line and not line.startswith("#") and "=" in line:
                key, value = line.split("=", 1)
                current[key.strip()] = value.strip()
    return sections


def resolve(sections: dict, kind: str, name: str, key: str) -> str | None:
    """A profile's value of a key, its own or inherited (the last parent that has it wins)."""
    section = sections.get(f"{kind}:{name}")
    if section is None:
        return None
    if key in section:
        return section[key]
    for parent in reversed([p.strip() for p in section.get("inherits", "").split(";") if p.strip()]):
        value = resolve(sections, kind, parent, key)
        if value is not None:
            return value
    return None


def unquote(value: str) -> str:
    return value[1:-1] if len(value) > 1 and value.startswith('"') and value.endswith('"') else value


def to_python(expression: str) -> str:
    """PrusaSlicer's condition syntax as a Python expression over the dictionary V."""
    out, position = [], 0
    expression = expression.strip()
    while position < len(expression):
        token = TOKEN.match(expression, position)
        if not token:
            raise ValueError(f"cannot read {expression[position:position + 30]!r}")
        text, position = token.group(1), token.end()
        if text in ("=~", "!~"):
            out.append("@MATCH@" if text == "=~" else "@NOMATCH@")
        elif text in ("!", "&&", "||", "and", "or", "not"):
            out.append({"!": " not ", "&&": " and ", "||": " or "}.get(text, f" {text} "))
        elif text.startswith("/") and len(text) > 1:
            out.append(repr(text[1:-1]))
        elif re.match(r"[A-Za-z_]", text):
            out.append(f"V[{text!r}]")
        else:
            out.append(text)
    python = re.sub(MATCH.format("MATCH"), r"(re.search(\2, \1, re.S) is not None)", "".join(out))
    python = re.sub(MATCH.format("NOMATCH"), r"(re.search(\2, \1, re.S) is None)", python)
    if "@" in python:
        raise ValueError(f"cannot read the match in {expression!r}")
    return python


def is_true(expression: str, variables: dict) -> bool:
    return bool(eval(to_python(expression), {"__builtins__": {}, "re": re, "V": variables}))  # noqa: S307


def render(template: str, variables: dict) -> str:
    """G-code with its {if}{elsif}{else}{endif} blocks resolved; other placeholders are left as they are."""
    out, stack, position = [], [], 0  # stack of [a branch was taken, this branch is active, the parent is active]
    for tag in TAG.finditer(template):
        if all(level[1] for level in stack):
            out.append(template[position:tag.start()])
        position = tag.end()
        kind, condition = tag.group(1), tag.group(2)
        if kind == "if":
            parent = all(level[1] for level in stack)
            taken = parent and is_true(condition, variables)
            stack.append([taken, taken, parent])
        elif kind == "elsif":
            level = stack[-1]
            level[1] = (not level[0]) and level[2] and is_true(condition, variables)
            level[0] = level[0] or level[1]
        elif kind == "else":
            level = stack[-1]
            level[1] = (not level[0]) and level[2]
            level[0] = True
        else:
            stack.pop()
    out.append(template[position:])
    return "".join(out)


def printer_variables(sections: dict, name: str) -> dict:
    def get(key: str, default: str = "") -> str:
        return resolve(sections, "printer", name, key) or default

    diameters = [float(x) for x in get("nozzle_diameter", "0.4").split(",")]
    high_flow = [x.strip() == "1" for x in get("nozzle_high_flow", "0").split(",")]
    return {
        "printer_model": get("printer_model"), "printer_notes": unquote(get("printer_notes")).replace("\\n", "\n"),
        "nozzle_diameter": diameters, "nozzle_high_flow": high_flow + [high_flow[-1]] * (len(diameters) - len(high_flow)),
        "single_extruder_multi_material": get("single_extruder_multi_material", "0") == "1",
        "num_extruders": len(diameters), "filament_extruder_id": 0, "current_extruder": 0, "initial_tool": 0,
        "initial_extruder": 0, "printer_variant": get("printer_variant"), "true": True, "false": False,
    }


def pressure_advance(gcode: str) -> tuple[float | None, float | None]:
    """What rendered filament G-code sets: (the last M572 S, the first M900 K, which is the Linear Advance 1.5 one)."""
    s_value, k_value = None, None
    for command, value in PA_LINE.findall(gcode):
        if command.startswith("M572"):
            s_value = float(value)
        elif k_value is None:
            k_value = float(value)
    return s_value, k_value


def model_values(sections: dict, filaments: list, model: str) -> tuple[str, dict]:
    """One printer model's command letter and {(high flow, material): [value per nozzle or None]}."""
    found = collections.defaultdict(list)  # (high flow, nozzle index, material) -> [(is generic, S, K)]
    for full in sections:
        name = full[len("printer:"):]
        if not full.startswith("printer:") or name.startswith("*") or resolve(sections, "printer", name, "printer_model") != model:
            continue
        variables = printer_variables(sections, name)
        diameter = variables["nozzle_diameter"][0]
        if diameter not in NOZZLES:
            continue
        key = (variables["nozzle_high_flow"][0], NOZZLES.index(diameter))
        for filament, material, condition, gcode in filaments:
            if material not in MATERIALS or (condition and not is_true(condition, variables)):
                continue
            s_value, k_value = pressure_advance(render(gcode, variables))
            if s_value is not None or k_value is not None:
                found[key + (material,)].append((filament.split(" @")[0] == f"Generic {material}", s_value, k_value))
    is_linear_advance = not any(s is not None for rows in found.values() for _, s, _ in rows)
    table = {}
    for (high_flow, nozzle, material), rows in found.items():
        values = [(generic, k if is_linear_advance or s is None else s) for generic, s, k in rows]
        values = [(generic, v) for generic, v in values if v is not None and v <= MAX_PRESSURE_ADVANCE]
        preferred = [v for generic, v in values if generic] or [v for _, v in values]
        if preferred:
            row = table.setdefault((high_flow, material), [None] * len(NOZZLES))
            row[nozzle] = collections.Counter(preferred).most_common(1)[0][0]
    return ("K" if is_linear_advance else "S"), table


def table_rows(sections: dict) -> list[str]:
    filaments = []
    for full in sections:
        name = full[len("filament:"):]
        if full.startswith("filament:") and not name.startswith("*"):
            filaments.append((name, resolve(sections, "filament", name, "filament_type"),
                              unquote(resolve(sections, "filament", name, "compatible_printers_condition") or ""),
                              unquote(resolve(sections, "filament", name, "start_filament_gcode") or "").replace("\\n", "\n")))
    by_table = collections.defaultdict(list)  # the same values -> the models that have them
    for firmware_name, model in MODELS.items():
        command, table = model_values(sections, filaments, model)
        if not table:
            raise SystemExit(f"no values for {firmware_name}: is {model} still PrusaSlicer's printer_model?")
        by_table[(command, tuple(sorted((key, tuple(row)) for key, row in table.items())))].append(firmware_name)
    rows = []
    for (command, table), models in sorted(by_table.items(), key=lambda item: item[1]):
        by_values = collections.defaultdict(list)  # (high flow, values) -> materials
        for (high_flow, material), values in table:
            by_values[(high_flow, values)].append(material)
        for (high_flow, values), materials in sorted(by_values.items(), key=lambda item: (item[0][0], item[1])):
            numbers = ", ".join("kNone" if v is None else f"{v:g}" for v in values)
            rows.append(f'{{"{" ".join(models)}", {"true" if high_flow else "false"}, \'{command}\', '
                        f'"{" ".join(sorted(materials))}", {{{numbers}}}}},')
    return rows


def main() -> int:
    if len(sys.argv) != 2 or not os.path.isfile(sys.argv[1]):
        print(__doc__, file=sys.stderr)
        return 2
    sections = read_bundle(sys.argv[1])
    version = sections.get("vendor", {}).get("config_version", "unknown")
    header = [
        f"// Generated by scripts/tigerslicer_prusa_pressure_advance.py from PrusaSlicer's PrusaResearch {version} profiles.",
        "// Do not edit: run the script on a newer bundle instead.",
        "// {firmware models, high flow nozzle, S of M572 or K of M900, filament types, values for the nozzles "
        + ", ".join(f"{d:g}" for d in NOZZLES) + "}",
    ]
    with open(OUTPUT, "w", encoding="utf-8", newline="\n") as output:
        output.write("\n".join(header + table_rows(sections)) + "\n")
    print(f"wrote {os.path.normpath(OUTPUT)} from PrusaResearch {version}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
