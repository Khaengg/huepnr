# Constraints of the test with two corners, read by HuePnR and by OpenSTA. The driving cell stands
# in front of the clock port, too.
create_clock -name clk -period 0.9 [get_ports clk]
set_propagated_clock [get_clocks clk]
set_clock_uncertainty 0.02 [get_clocks clk]
set_input_delay 0.2 -clock clk [get_ports {rst_n in_valid out_ready in_a* in_b*}]
set_output_delay 0.2 -clock clk [all_outputs]
set_driving_cell -lib_cell BUF_X2 [all_inputs]
set_load 4 [all_outputs]
