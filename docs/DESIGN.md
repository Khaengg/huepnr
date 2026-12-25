# How HuePnR works

This document explains what each engine does and why, where to find it, and what it cannot do. Every
section names the folder under `src/`.

```
Verilog + LEF + Liberty + SDC
        |
   floorplan      fp/        rows, tracks, macros, tap cells, power grid, tie cells
        |
   placement      gpl/ dpl/  global placement, buffering and sizing (rsz/), legal positions
        |
   clock tree     cts/       balanced buffer tree, then setup and hold repair (rsz/)
        |
   routing        grt/ drt/  guides on a coarse grid, then wires on tracks, antenna diodes
        |
   finish         rcx/ sta/  extraction, last timing repair, reports, DEF/GDS/SPEF/Verilog
```

All steps work on one database in memory (`db/`) and on one timing graph (`sta/`). The timing graph is
updated incrementally after every netlist edit, which is what makes the optimizers possible: they can
try a change, look at the exact slack, and take it back.

**Units.** Coordinates are integers in LEF database units. Inside the timing engine: ns, pF, kohm, V, mA,
mW, pJ. The shell converts to and from the units of the first Liberty file.

**Threads.** Loops are split over `std::thread` workers (`util/parallel.*`). Results do not depend on the
number of threads or on the speed of the machine: sums of floating point numbers are always made over the
same blocks, and limits on the effort count timing updates, not seconds.

## Timing analysis (`sta/`)

**Graph.** Pins are the vertices; cell arcs and nets are the edges. Levels come from a topological sort.
A combinational loop is cut at one arc on the loop and reported.

**Tags.** A pin can be reached from several clocks and under several exceptions, so one arrival per pin
is not enough. Each arrival carries a tag: launching clock edge, clock or data, progress through the
exceptions (false path, multicycle, max/min delay), and the clock pin at the launching register. The
last one is needed for clock reconvergence pessimism removal (CRPR): the part of the clock path that
launch and capture share cannot be slow and fast at the same time.

**Delays** (`gate.cpp`). NLDM tables with slew and load. The tables know a gate with a plain capacitor, but a
driver does not see the capacitance behind a resistive wire at once. The RC tree of the net is reduced to a pi
model, and the gate to a ramp behind a resistor that reproduces the delay and slew of the tables (Dartu,
Menezes and Pileggi, IEEE TCAD 1996). Delay and slew are then read from the waveform at the pi model. Wire
delay and slew at the loads come from the moments of the tree.

**Checks.** Setup, hold, recovery, removal, clock gating checks of integrated clock gating cells, output
delays, max/min delay, and the limits for slew, capacitance and fanout.

**Corners.** Several libraries can be loaded as corners (`define_corners`, `read_liberty -corner`). Every
slack is then the worst over the corners, and `report_checks -corner` shows one of them. They share
one set of parasitics. The optimizers estimate with the first corner and accept a change only after
looking at the exact slack, so load the slowest library first.

**Power** (`power.cpp`). Toggle rates and probabilities are propagated through the cell functions; internal
power comes from the Liberty tables. All inputs of a gate change at the same moment, once per cycle, so
glitches are not counted, and inputs count as independent of each other. Activity of the inputs is an
assumption, set with `report_power -activity`. Read the result as an estimate, not as sign-off. The common
alternative, adding up the toggles of all inputs, counts every path through an XOR tree as a toggle and
overshoots by far in arithmetic logic.

## Floorplan and power (`fp/`)

Rows and tracks follow the site and track definitions. IO pins sit on tracks next to the cells they
connect to. The power grid has rails on the lowest layer, straps on upper layers, optional rings, and via
stacks where the nets cross. A strap that would hang over the edge of the core is left out. Around macros
the rows are cut; a channel between two macros is often too narrow for the regular straps, so it gets
straps of its own. Pieces of strap that a macro cuts off from the rest are removed. `check_power_grid`
walks over all shapes and reports pins that are not connected.

**IR drop** (`irdrop.cpp`). The grid becomes a resistor network. Every cell draws its average current from
the rail under it and conjugate gradients solve for the voltage at every node. This is a static
analysis: it says nothing about the peaks when many registers switch together.

## Global placement (`gpl/`)

Cells are treated like charges: density is charge, and the electric field pushes cells from crowded to
empty places (the method known from ePlace and RePlAce). The field is computed on a grid of bins with fast
cosine transforms. The objective is

```
smooth wire length  +  lambda * density energy
```

The smooth wire length is the weighted-average model, which has a gradient everywhere, unlike the half
perimeter of the bounding box. `lambda` grows during the run, so wire length rules first and density wins
at the end. Nesterov's method takes the steps. The run stops when less than 10% of the cell area is above
the target density.

- *Timing-driven:* at a few points of the run the slacks are estimated from the current positions and
  nets on the worst paths get more weight.
- *Routability-driven:* the global router measures the current placement. Cells in overfull tiles are
  treated as if they were wider, which makes room for wires.

## Legal positions and detailed placement (`dpl/`)

Legalization puts cells into rows and sites with the Abacus method: cells are inserted from left to right,
and each row solves for the positions with the least movement. In nearly full rows a wide cell may find no
place although the gaps would be enough in total; then smaller cells of one row move into the gaps of others.
After that, short local moves reduce the wire length: cells go to the best place for their nets,
neighbours are swapped, small groups are reordered, and cells are mirrored. A map of the track usage
limits how many cells may gather in one place.

## Repair of slew, load, setup and hold (`rsz/`)

- **`repair_design`** fixes slew, capacitance and fanout. For one net it builds a Steiner tree and runs a
  dynamic program from the loads to the driver that keeps the best trade-offs of load, delay and area at
  every point (van Ginneken's method, with buffer sizes).
- **`repair_timing -setup`** works in three steps. First, all cells are sized together by Lagrangian
  relaxation: every timing arc gets a price that rises while its paths are late, and each cell picks the
  size with the lowest total of area and priced delay. Second, critical nets are rebuilt with buffers
  and equivalent input pins are swapped. Last, the worst paths are repaired one change at a time with
  exact timing; a change that does not help is undone.
- **`repair_timing -hold`** adds delay near the endpoints, and only where the setup slack allows it.
- **Area recovery** shrinks cells that have more slack than they need.

After routing, `-post_route` limits this to few changes, because every change means new wires.

## Clock tree (`cts/`)

The tree is built from the registers upwards. Registers are grouped into compact clusters with similar
load, each cluster gets a buffer, and these buffers are the sinks of the next level. So every register sees
the same number of buffers. Branches behind clock gates are built first and join the main tree at the level
where their latency fits. The tool tries a few slew targets and keeps the tree with the least latency, skew and
load. Then it balances the tree (`balance.cpp`): it times the tree with the delay model of the timing engine and
tries small changes at the earliest and latest registers as long as the skew shrinks: another size or place for
a buffer, a register that moves to a neighbouring group, one more buffer. A clock port with a weak driver gets a buffer
close to it, so that the long wire to the middle of the chip has a strong driver.

## Global routing (`grt/`)

The chip is divided into tiles of 15 tracks. Every tile edge on every layer has a capacity: its tracks
minus blockages, minus a share set by `set_global_routing_layer_adjustment`. Each net gets a Steiner tree;
dynamic programming then finds the cheapest layers and L or Z shapes for its branches. Nets that pass
overfull edges are ripped up and routed again with a maze search whose prices remember past trouble. The
result is a guide per net for the detailed router and, before that, a better RC estimate.

## Detailed routing (`drt/`)

Wires run on tracks. For each piece of track and each possible via the router keeps a counter: how many
shapes nearby would break a rule with it. One search step therefore needs one table lookup instead of a
geometric check. The search is A* inside the guide, with extra cost outside.

Nets with violations are ripped up and routed again. The price of a conflict grows from round to round,
and places where violations were seen before stay expensive, so nets that fight over the same track
finally spread out. Violations that remain are found by an exact check of the final shapes
(`shapes.cpp`, also behind `check_drc`), not by the counters.

At first only the lowest three routed layers may step sideways to the next track; above them a wire changes
the track through the layer below or above. That fails where two cuts on neighbouring tracks are too close
to each other. When the number of violations has not fallen for a few rounds, every layer may step sideways.
If that does not help either, the routes of the best round come back, the prices start from zero, and only the
nets with violations are routed again.

Up to 24 nets that do not share a tile are routed at the same time without seeing each other. Their shapes
are compared afterwards, and a net that clashes goes first in the next round. This keeps the result
independent of the number of threads.

**Rules:** width, spacing by width and parallel run length, notches, cut spacing, minimum area and minimum
enclosed area. Pins that lie off the tracks are reached with short extra wires. When a technology LEF has
rules that the router does not check, such as end-of-line spacing or minimum step, a warning names
them as the file is read.

**Antennas** (`antenna.cpp`). During manufacturing a long wire that is not yet connected to a diffusion can
collect charge and damage a gate. The checker follows the order in which the layers are made and compares
the area (or side area) of the metal and cuts of each layer with the connected gate area, using the ratios
in the LEF. `repair_antennas` adds a diode next to the gate and routes only these nets again. A diode
raises the limit by a fixed amount, which does not help a very long wire. In that case the net has to
change to the layer above close to the gate, so that the long wire is not connected to the gate yet while
its own layer is etched. Tools measure overlapping shapes in slightly different ways, so the flow keeps 5%
distance to the limits.

## Extraction (`rcx/`)

Every wire is cut where its surroundings change: distance to the neighbours on both sides, metal below and
metal above. The capacitance per micron of each combination comes from an OpenRCX rule table. Coupling
capacitance is counted as capacitance to ground, so there is no crosstalk analysis. `write_spef` writes the
result, `read_spef` reads parasitics from another tool.

## Shell and files (`shell/`, `io/`, `ui/`)

The shell is a Tcl interpreter with about 175 extra commands. Options that exist in OpenROAD or OpenSTA but
do nothing here are declared as such and print a warning when used. The viewer (`write_html`) is one HTML
file with the layout inside, compressed; it needs a browser and nothing else.

## Limits

Know these before you trust a result:

| Area | What is missing |
|---|---|
| Libraries | NLDM only (no CCS or ECSM). Library corners share one set of parasitics |
| Variation | flat early/late derates for the whole design, with CRPR. No AOCV, POCV or LVF, no derates on single cells |
| Signal integrity | none: no crosstalk delay, no glitch |
| Clocks | latches do not borrow time. No gating check is inferred on plain AND/OR gates. No checks of pulse width, clock period or data against data |
| Placement | standard cells of one row height only. Macros are placed by you with `place_macro` |
| Power grid | no grid inside macros; their power pins connect to straps that cross them |
| Optimization | no logic restructuring, no cell cloning, no useful skew |
| Routing rules | the rules of the two platforms here (see above); no end-of-line or minimum step rules, no multi-patterning, no non-default rules, no metal fill |
| IR drop | static only, currents from estimated activity |
| Sign-off | none. Use the foundry's decks and sign-off tools before you manufacture anything |

One known difference from OpenSTA 2.5: for an output delay with `-reference_pin`, HuePnR takes the early
clock at that pin for the setup check and gives credit for the shared path. OpenSTA 2.5 takes the late
clock without credit. The results differ only when early and late delays differ.
