# Slacks of a small design with exceptions. The expected numbers come from OpenSTA 2.5.
source [file dirname [info script]]/util.tcl
load_netlist nangate45 gcd gcd
create_clock -name clk -period 0.7 [get_ports clk]
set_clock_uncertainty 0.02 [get_clocks clk]
set_input_delay 0.2 -clock clk [all_inputs -no_clocks]
set_output_delay 0.2 -clock clk [all_outputs]
set_load 5 [all_outputs]
set_driving_cell -lib_cell BUF_X2 [all_inputs]
source [file dirname [info script]]/sta_expected.tcl
finish
