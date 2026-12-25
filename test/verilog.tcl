# Netlist reader and writer: escaped names, buses, constants, hierarchy, round trip.
source [file dirname [info script]]/util.tcl
set f [open [scratch in.v] w]
puts $f {
// a small hierarchical netlist
module leaf (input a, input [1:0] b, output z);
  wire \odd.name[2] ;
  NAND2_X1 u1 (.A1(a), .A2(b[0]), .ZN(\odd.name[2] ));
  NAND2_X1 u2 (.A1(\odd.name[2] ), .A2(b[1]), .ZN(z));
endmodule
module top (clk, d, q, k);
  input clk;
  input [3:0] d;
  output [1:0] q;
  output k;
  wire [1:0] n;
  wire unused;
  leaf i0 (.a(d[0]), .b(d[2:1]), .z(n[0]));
  leaf \i1/x (.a(d[3]), .b({d[0], 1'b1}), .z(n[1]));
  DFF_X1 \r[0] (.D(n[0]), .CK(clk), .Q(q[0]), .QN(unused));
  DFF_X1 \r[1] (.D(n[1]), .CK(clk), .Q(q[1]), .QN());
  assign k = n[0];
endmodule
}
close $f
load_platform nangate45
read_verilog [scratch in.v]
link_design top
same "cells" [llength [get_cells *]] 6
same "flattened name" [get_property [get_cells i0/u1] ref_name] NAND2_X1
same "escaped register" [get_property [get_cells {r[1]}] ref_name] DFF_X1
write_verilog [scratch out1.v]
read_verilog [scratch out1.v]
link_design top
same "cells after a round trip" [llength [get_cells *]] 6
write_verilog [scratch out2.v]
same "stable output" [text_of [scratch out2.v]] [text_of [scratch out1.v]]
finish
