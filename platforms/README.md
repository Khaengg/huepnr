# Platforms

| Folder | Library | Notes |
|---|---|---|
| `nangate45` | Nangate 45 nm Open Cell Library, FreePDK45 metal stack | made for research, cannot be manufactured |
| `sky130hd` | SkyWater 130 nm, `sky130_fd_sc_hd` standard cells | typical corner, 25 C, 1.8 V |

Each folder holds LEF, Liberty, GDS, the extraction rules (`rcx.rules`), the GDS layer map and
`platform.tcl` with the settings of the flow: tracks, tap cells, power grid, wire RC, routing layers,
and the cells to use as fillers, ties and diodes.

## Where the files come from

All library data was taken from
[OpenROAD-flow-scripts](https://github.com/The-OpenROAD-Project/OpenROAD-flow-scripts), commit
`45fa57e8a86a5048bf9ae3cd612403a087925385`, folder `flow/platforms`. Both libraries are published under
the Apache License 2.0. The text is in the `LICENSE` file of each folder, and the copyright notices of
the owners (Nangate Inc. and the SkyWater PDK Authors) are still at the top of the files that have one.

The Nangate files belong to the release `PDKv1.3_v2010_12.Apache.CCL`, which was published through Si2. The Liberty
and technology LEF files in it still have an older header that speaks of a licence agreement. That header is part of
the public release and was left as it is.

| File here | File there | Changed |
|---|---|---|
| `nangate45/gds`, `nangate45/lib`, `nangate45/LICENSE` | same names | no |
| `nangate45/rcx.rules` | `nangate45/rcx_patterns.rules` | no |
| `nangate45/lef/*.lef` | same names | yes, antenna data added, see below |
| `sky130hd/gds`, `sky130hd/lef`, `sky130hd/lib` | same names | no |
| `sky130hd/rcx.rules` | `sky130hs/rcx_patterns.rules`, which the `sky130hd` folder links to | no |
| `platform.tcl`, `gds.map` | | written for HuePnR; track offsets, power grid and RC values follow the settings in that repository |

**Antenna data for Nangate45.** The library LEF has neither gate nor diffusion areas and the technology
LEF has no antenna rule, so a router cannot see the violations that the public FreePDK45 DRC deck
reports. `tools/antenna_from_gds.py` measures the areas in the library GDS and writes them to the LEF
files, together with the ratio of the deck (300:1).

## Another platform

Copy one of the folders and change `platform.tcl`. The flow uses these names:

| Name | Meaning |
|---|---|
| `pdk(lefs)` `pdk(libs)` `pdk(gds)` | library files, technology LEF first |
| `pdk(gds_map)` `pdk(rcx_rules)` | GDS layer map and OpenRCX rule file |
| `pdk(site)` | placement site of the rows |
| `pdk(dont_use)` `pdk(fillers)` | cells to avoid, filler cells from wide to narrow |
| `pdk(tie_high)` `pdk(tie_low)` `pdk(diode)` | `cell/pin` of the ties, antenna diode |
| `pdk(io_hor)` `pdk(io_ver)` | layers for the pins on the left/right and top/bottom edges |
| `pdk(core_space)` `pdk(utilization)` | defaults for the floorplan |
| `pdk_tracks` `pdk_tapcells` `pdk_power_grid` | procedures called by the floorplan stage |
| `pdk_wire_rc` `pdk_routing` | procedures that set the wire RC and the routing layers |

`set_wire_rc -signal` is the RC of an average signal wire before routing. In both platforms it is a mix of the
layers that signals use, fitted to designs whose routed wires were extracted.

The router covers rules of the kind these two platforms use: spacing tables, minimum width, minimum area,
enclosed area, cut spacing and antenna ratios. A LEF with other rules, such as end-of-line spacing, gives the
warning `LEF-0003` with their names. Newer nodes need such rules, so do not expect clean results there.
