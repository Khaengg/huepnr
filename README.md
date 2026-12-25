# HuePnR

HuePnR places and routes digital circuits. It reads a gate-level netlist and the files of a standard cell
library and writes the finished layout: floorplan, power grid, placement, clock tree, routing, timing
repair, parasitics and GDSII, all in one program with a Tcl shell.

It is written from scratch in C++17 and depends on nothing but Tcl. The commands have the names that
OpenROAD and OpenSTA use, so scripts and habits carry over. The code of those tools is not part of it.

![riscv32i on SKY130, routed](docs/riscv32i.png)

*A RISC-V processor (`examples/riscv32i`) on SKY130, drawn with `save_image`.*

> **What it is for:** learning, experiments and small designs on open PDKs. It is not a sign-off tool. Read
> [the limits](docs/DESIGN.md#limits) before you rely on a result.

Hướng dẫn tiếng Việt: [docs/HUONG_DAN.md](docs/HUONG_DAN.md)

## Build

You need a C++17 compiler, make and the Tcl 8.6 headers.

```
sudo apt install g++ make tcl-dev        # Debian, Ubuntu
make -j                                  # makes build/huepnr
make test                                # about 5 seconds
```

CMake works too: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j`.

## First run

```
build/huepnr -exit flow/flow.tcl sky130hd gcd
```

This takes a second or two and writes to `results/sky130hd/gcd/`:

| File | Content |
|---|---|
| `layout.html` | the layout in a browser: click cells and nets, walk along timing paths, density and IR drop maps |
| `layout.png` | a picture of it |
| `timing.rpt` `design.rpt` `ir_drop.rpt` `drc.rpt` | reports |
| `final.def` `final.gds` `final.v` `final.sdc` `final.spef` | the design for other tools |
| `metrics.json` | the main numbers |

Settings are given as `name=value`, and a run can start or stop at any stage:

```
build/huepnr -exit flow/flow.tcl nangate45 aes utilization=70
build/huepnr -exit flow/flow.tcl nangate45 aes from=cts to=route
```

[examples/README.md](examples/README.md) lists the eight designs and shows how to add your own.
[platforms/README.md](platforms/README.md) does the same for libraries.

## The shell

`build/huepnr` without arguments opens a Tcl shell. `help` lists the commands, `help report*` shows how to
use the ones that match. The same text is in [docs/COMMANDS.md](docs/COMMANDS.md).

```tcl
read_lef      tech.lef
read_lef      cells.lef
read_liberty  cells.lib
read_verilog  top.v
link_design   top
read_sdc      top.sdc
initialize_floorplan -utilization 50 -core_space 2 -site unithd
# ... see flow/flow.tcl for a complete flow
report_checks -path_delay max -fields {slew cap}
write_html    top.html
```

## Results

Full flow on 4 cores of a cloud machine, with the clock periods in `examples/*/<platform>.sdc`. Slack is
after extraction of the final wires. "Violations" are the routing violations that the built-in checker
finds at the end.

<!-- table -->

## How far to trust it

These checks were made with other tools on results of the flow:

<!-- checks -->

`test/run.sh` repeats the comparisons with OpenSTA against stored reference numbers.

## Folders

| Folder | Content |
|---|---|
| `src/` | the program, one folder per engine, explained in [docs/DESIGN.md](docs/DESIGN.md) |
| `flow/` | `flow.tcl` from netlist to GDSII, `synth.sh` for synthesis with Yosys |
| `platforms/` | Nangate45 and SKY130HD |
| `examples/` | eight designs with RTL, netlists and constraints |
| `test/` | regression tests |
| `tools/` | small helpers |

## Licence

HuePnR is under the [BSD 3-Clause licence](LICENSE). The files in `platforms/` and some of the examples
have their own licences, named in the README of each folder.
