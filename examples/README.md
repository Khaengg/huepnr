# Examples

Every folder holds the RTL, a netlist for both platforms (`hist`: only Nangate45), constraints and the
settings for the flow. Run one with

```
build/huepnr -exit flow/flow.tcl sky130hd gcd
```

| Design | What it is | Source of the RTL | Licence |
|---|---|---|---|
| `gcd` | 16-bit greatest common divisor, valid/ready handshake | written for HuePnR | BSD-3-Clause |
| `cordic` | pipelined CORDIC, sine and cosine, 16 bit | written for HuePnR | BSD-3-Clause |
| `hist` | histogram with two 256x32 memory macros | written for HuePnR | BSD-3-Clause, macro see below |
| `spi` | SPI slave | Embedded Micro | MIT (in the file) |
| `uart` | UART with AXI stream ports | Alex Forencich | MIT (`rtl/LICENSE`) |
| `aes` | AES-128 cipher | ASICs World Services, OpenCores | BSD-like (`rtl/LICENSE`) |
| `picorv32` | RISC-V processor | Claire Xenia Wolf, YosysHQ | ISC (`rtl/LICENSES`) |
| `riscv32i` | single-cycle RV32I processor | an OSU undergraduate course, 2019 | Apache-2.0 (`rtl/LICENSE`) |

`hist/macros/fakeram45_256x32.lef` and `.lib` describe a memory that does not exist: there is no layout
for it, so the GDSII file has an empty cell in its place and the run ends with a warning about that. Both
files are unchanged copies from OpenROAD-flow-scripts (commit 45fa57e8, `flow/platforms/nangate45`, Apache
License 2.0 like that folder), where they were made with the BSG black-box SRAM generator.

The sources of `spi`, `uart`, `aes`, `picorv32` and `riscv32i` were taken unchanged from
OpenROAD-flow-scripts (commit 45fa57e8), which names their origin in the README of each folder.

The files in `netlist/` were made with `flow/synth.sh <platform> <design>` (Yosys 0.33). `synth.cfg` in each
folder names the sources, the clock period for the mapper, and with `map=speed` a mapping that suits long
carry chains; without it the netlist gets smaller. Test benches for the designs written here run with
Icarus Verilog:

```
iverilog -o tb examples/cordic/rtl/cordic.v examples/cordic/rtl/cordic_tb.v && vvp tb
iverilog -DSIMULATION -o tb examples/hist/rtl/*.v && vvp tb
```

## Your own design

1. Make a folder with a gate-level netlist (one Verilog file, any tool) and an SDC file.
2. Add `<platform>.tcl` to it:

```tcl
set cfg(top)         my_top
set cfg(netlist)     $cfg(dir)/my_top.v
set cfg(sdc)         $cfg(dir)/my_top.sdc
set cfg(utilization) 45
```

3. Run `build/huepnr -exit flow/flow.tcl sky130hd path/to/folder`.

Designs with macros also need `cfg(lefs)`, `cfg(libs)`, `cfg(gds_files)`, a fixed `cfg(die_area)` and
`cfg(core_area)`, and `cfg(macros)` with name, x, y and orientation of every macro. `hist/nangate45.tcl`
shows it. All settings are listed at the top of `flow/flow.tcl`.
