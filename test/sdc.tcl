# Constraints that are easy to get wrong without a message.
source [file dirname [info script]]/util.tcl
load_platform sky130hd
read_verilog $root/test/reference/routed.v
link_design gcd
create_clock -name clk -period 3 [get_ports clk]
set_propagated_clock [all_clocks]
set_input_delay 1 -clock clk [all_inputs -no_clocks]
set_output_delay 1 -clock clk [all_outputs]

# Bus bits without braces.
same "one bit" [get_object_name [get_ports in_a[3]]] {in_a[3]}
same "all bits" [llength [get_ports in_a[*]]] 16

# A transition limit of a clock counts for its network, its data pins or both.
proc slew_violations {} { drv_violations -max_slew }
same "no limit" [slew_violations] 0
set_max_transition 0.001 -clock_path [get_clocks clk]
set n [slew_violations]
check "violations on the clock network only: $n" [expr {$n > 0 && $n < 10}]
set_max_transition 10 -clock_path [get_clocks clk]
same "a high limit" [slew_violations] 0
set_max_transition 0.001 -data_path [get_clocks clk]
check "violations on data pins: [slew_violations]" [expr {[slew_violations] > 100}]
set_max_transition 10 [get_clocks clk]
same "a high limit for both" [slew_violations] 0
fails "-clock_path without a clock" {set_max_transition 0.1 -clock_path}

# Derates that are not for delays leave the slack alone.
set wns [worst_slack -max]
set_timing_derate -late 1.2 -cell_check
set_timing_derate -late 1.2 [get_cells _541_]
same "slack after derates for checks and cells" [worst_slack -max] $wns
set_timing_derate -late 1.2
check "slack after a derate" [expr {[worst_slack -max] < $wns}]
set_timing_derate -late 1.0

# The larger load of a port stays.
set_load -max 0.5 [get_ports out_valid]
set slack [get_property [get_ports out_valid] slack_max]
set_load -min 0.01 [get_ports out_valid]
same "slack with a smaller -min load" [get_property [get_ports out_valid] slack_max] $slack

# External delays in the wrong direction are left out.
set_input_delay 0.5 -clock clk [get_ports out_valid]
same "slack of the output" [get_property [get_ports out_valid] slack_max] $slack
fails "two reference pins" {set_input_delay 0.5 -clock clk -reference_pin [get_pins {_541_/CLK _542_/CLK}] [get_ports in_valid]}

# A clock ends at a pin.
same "clock of a register" [get_property [get_pins _541_/CLK] clock] clk
set_clock_sense -stop_propagation -clocks [get_clocks clk] [get_pins clkbuf_leaf_1_clk/X]
set with 0
foreach p [all_registers -clock_pins] { incr with [expr {[get_property $p clock] eq "clk"}] }
same "registers that still have a clock" $with 17

# Both spellings of a round trip.
write_sdc [scratch out.sdc]
set wns [worst_slack -max]
reset_constraints
read_sdc [scratch out.sdc]
same "slack after a round trip" [worst_slack -max] $wns
finish
