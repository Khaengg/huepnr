# Constraints of the test on a routed design, read by HuePnR and by OpenSTA.
create_clock -name clk -period 3.0 [get_ports clk]
set_propagated_clock [get_clocks clk]
create_clock -name ext -period 3.0 -waveform {0.2 1.6}
set_clock_latency -source 0.07 [get_clocks clk]
set_clock_latency -source 0.13 [get_clocks ext]
set_clock_latency 0.31 [get_clocks ext]
set_clock_uncertainty -setup 0.05 [get_clocks {clk ext}]
set_clock_uncertainty -hold 0.02 [get_clocks {clk ext}]
set_input_transition 0.05 [get_ports clk]
set_input_transition -rise 0.12 [get_ports {in_a* in_b*}]
set_input_transition -fall 0.21 [get_ports {in_a* in_b*}]

# Delays that count from a register clock pin, as seen behind the clock tree.
set_input_delay -max 0.9 -clock clk -reference_pin [get_pins _541_/CLK] [get_ports in_a*]
set_input_delay -min 0.1 -clock clk -reference_pin [get_pins _541_/CLK] [get_ports in_a*]
set_output_delay 0.8 -clock clk -reference_pin [get_pins _560_/CLK] [get_ports {out[*] out_valid}]
# An external clock with its latencies.
set_input_delay 0.7 -clock ext [get_ports in_b*]
set_input_delay 0.7 -clock ext -network_latency_included [get_ports in_b[3]]
set_input_delay 0.7 -clock ext -source_latency_included [get_ports in_b[4]]
set_input_delay 0.7 -clock ext -source_latency_included -network_latency_included [get_ports in_b[5]]
set_input_delay 0.2 -clock ext -clock_fall [get_ports in_b[6]]
set_input_delay -rise 0.4 -clock ext [get_ports in_valid]
set_input_delay -fall 0.6 -clock ext [get_ports in_valid]
set_input_delay 0.3 -clock clk [get_ports {out_ready rst_n}]
set_output_delay 0.5 -clock ext [get_ports in_ready]
set_output_delay 0.4 -clock ext -clock_fall -add_delay [get_ports in_ready]
set_load 0.03 [all_outputs]

# Exceptions that depend on the edge.
set_false_path -rise_from [get_ports in_a[0]]
set_false_path -fall_from [get_ports {in_b[1] in_b[2]}]
set_false_path -setup -fall_to [get_pins {_541_/D _542_/D _543_/D}]
set_false_path -rise -to [get_pins {_550_/D _551_/D}]
set_multicycle_path 2 -setup -rise_from [get_clocks ext]
set_multicycle_path 1 -hold -rise_from [get_clocks ext]
set_max_delay 1.1 -from [get_ports out_ready] -rise_to [get_pins {_560_/D _561_/D _562_/D _563_/D}]
