#!/usr/bin/env python3
"""Adds antenna data to the Nangate45 LEF files.

The library LEF has neither gate nor diffusion areas and the technology LEF has no antenna rule,
so a router cannot see the violations that the FreePDK45 DRC deck reports. This script measures
the areas in the library GDS and writes ANTENNAGATEAREA / ANTENNADIFFAREA for every pin, and the
ratio of the deck (300:1, no limit once a diode is connected) for every metal layer.

usage: antenna_from_gds.py cells.gds cells.lef tech.lef out_cells.lef out_tech.lef
needs: pip install klayout
"""
import re
import sys

import klayout.db as db

ACTIVE, NWELL, NPLUS, PPLUS, POLY, CONT, METAL1 = 1, 3, 4, 5, 9, 10, 11
RATIO = 300


def pin_areas(cell, layout, pins):
    """Gate and diode area (um2) of the net behind each pin of a cell."""
    dbu = layout.dbu
    reg = {n: db.Region(cell.begin_shapes_rec(layout.layer(n, 0))) for n in (ACTIVE, NWELL, NPLUS, PPLUS, POLY, CONT, METAL1)}
    gate = (reg[POLY] & reg[ACTIVE]).merged()
    # What the deck calls a diode: n+ diffusion outside the n-well.
    ndiff = ((reg[NPLUS] & reg[ACTIVE]) - reg[NWELL] - reg[POLY]).merged()
    poly, cont, metal = reg[POLY].merged(), reg[CONT].merged(), reg[METAL1].merged()
    out = {}
    for pin, rects in pins.items():
        net = db.Region()
        for r in rects:
            net.insert(db.Box(*[round(v / dbu) for v in r]))
        # Grow from the pin metal through contacts and poly until nothing new is found.
        m = metal.interacting(net)
        p = db.Region()
        while True:
            c = cont.interacting(m) + cont.interacting(p)
            p2 = poly.interacting(c)
            m2 = metal.interacting(c) + metal.interacting(net)
            m2.merge()
            if p2.area() == p.area() and m2.area() == m.area():
                break
            p, m = p2, m2
        c = cont.interacting(m)
        out[pin] = (gate.interacting(p).area() * dbu * dbu, ndiff.interacting(c).area() * dbu * dbu)
    return out


def lef_pins(text):
    """macro -> pin -> metal1 rectangles, signal pins only."""
    macros, macro, pin, layer, power = {}, None, None, None, False
    for line in text.splitlines():
        t = line.split()
        if not t:
            continue
        if t[0] == "MACRO":
            macro = t[1]
            macros[macro] = {}
        elif t[0] == "PIN" and macro:
            pin, power = t[1], False
            macros[macro][pin] = []
        elif t[0] == "USE" and pin and t[1] in ("POWER", "GROUND"):
            del macros[macro][pin]
            pin = None
        elif t[0] == "LAYER":
            layer = t[1]
        elif t[0] == "RECT" and pin and layer == "metal1":
            macros[macro][pin].append(tuple(float(v) for v in t[1:5]))
        elif t[0] == "END" and len(t) > 1:
            if t[1] == pin:
                pin = None
            elif t[1] == macro:
                macro = None
        elif t[0] == "OBS":
            pin = None
    return macros


def main(gds, cells, tech, out_cells, out_tech):
    layout = db.Layout()
    layout.read(gds)
    text = open(cells).read()
    areas = {}
    for macro, pins in lef_pins(text).items():
        cell = layout.cell(macro)
        if cell is not None and pins:
            areas[macro] = pin_areas(cell, layout, pins)
    lines, macro, pin = [], None, None
    for line in text.splitlines():
        t = line.split()
        if t and t[0].startswith("ANTENNA"):
            continue
        if t and t[0] == "MACRO":
            macro = t[1]
        if t and t[0] == "PIN":
            pin = t[1]
        if t and t[0] == "PORT" and pin and pin in areas.get(macro, {}):
            gate, diff = areas[macro][pin]
            if gate > 0:
                lines.append("    ANTENNAGATEAREA %.6f ;" % gate)
            if diff > 0:
                lines.append("    ANTENNADIFFAREA %.6f ;" % diff)
            pin = None
        lines.append(line)
    note = "# Antenna data added by tools/antenna_from_gds.py from the library GDS.\n"
    open(out_cells, "w").write(note + "\n".join(lines) + "\n")
    text = open(tech).read()
    text = re.sub(r"(LAYER metal\d+\n(?:(?!END).*\n)*?)(END metal)", r"\1  ANTENNAAREARATIO %d ;\n\2" % RATIO, text)
    note = "# Antenna ratio added by tools/antenna_from_gds.py, value from the FreePDK45 DRC deck.\n"
    open(out_tech, "w").write(note + text)
    for name in ("INV_X1/A", "INV_X1/ZN", "NAND2_X1/A1", "DFF_X1/D", "DFF_X1/CK", "ANTENNA_X1/A", "BUF_X32/A"):
        m, p = name.split("/")
        print("%-14s gate %.4f  diffusion %.4f um2" % ((name,) + areas[m][p]))


if __name__ == "__main__":
    main(*sys.argv[1:6])
