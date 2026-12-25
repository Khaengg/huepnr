# Examples

Every folder holds the RTL, a netlist for both platforms, constraints and the settings for the flow.
Run one with

```
build/huepnr -exit flow/flow.tcl sky130hd gcd
```

| Design | What it is | Source of the RTL | Licence |
|---|---|---|---|
| `gcd` | 16-bit greatest common divisor, valid/ready handshake | written for HuePnR | BSD-3-Clause |
| `cordic` | pipelined CORDIC, sine and cosine, 16 bit | written for HuePnR | BSD-3-Clause |
| `spi` | SPI slave | Embedded Micro | MIT (in the file) |
| `uart` | UART with AXI stream ports | Alex Forencich | MIT (`rtl/LICENSE`) |
| `aes` | AES-128 cipher | ASICs World Services, OpenCores | BSD-like (`rtl/LICENSE`) |
| `picorv32` | RISC-V processor | Claire Xenia Wolf, YosysHQ | ISC (`rtl/LICENSES`) |
| `riscv32i` | single-cycle RV32I processor | an OSU undergraduate course, 2019 | Apache-2.0 (`rtl/LICENSE`) |

The sources of `spi`, `uart`, `aes`, `picorv32` and `riscv32i` were taken unchanged from
OpenROAD-flow-scripts (commit 45fa57e8), which names their origin in the README of each folder.

The files in `netlist/` were made with `flow/synth.sh <platform> <design>` (Yosys 0.33). Test benches for
the two designs written here run with Icarus Verilog:

```
iverilog -o tb examples/cordic/rtl/cordic.v examples/cordic/rtl/cordic_tb.v && vvp tb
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

3. Run `huepnr -exit flow/flow.tcl sky130hd path/to/folder`.
