# Constraints of the STA test, read by HuePnR and by OpenSTA.
create_clock -name clk -period 0.7 -waveform {0 0.3} [get_ports clk]
create_clock -name io -period 1.4
set_clock_latency 0.05 [get_clocks clk]
set_clock_latency -source 0.03 [get_clocks clk]
set_clock_uncertainty -setup 0.02 [get_clocks clk]
set_clock_uncertainty -hold 0.01 [get_clocks clk]
set_clock_transition 0.03 [get_clocks clk]
set_input_delay -max 0.20 -clock clk [get_ports {in_a* in_valid out_ready rst_n}]
set_input_delay -min 0.05 -clock clk [get_ports {in_a* in_valid out_ready rst_n}]
set_input_delay 0.40 -clock io [get_ports in_b*]
set_output_delay -max 0.20 -clock clk [get_ports {out[*] out_valid in_ready}]
set_output_delay -min -0.02 -clock clk [get_ports {out[*] out_valid in_ready}]
set_load 5 [get_ports {out[*] out_valid}]
set_load 12 [get_ports in_ready]
set_driving_cell -lib_cell BUF_X2 [get_ports in_a*]
set_input_transition 0.08 [get_ports in_b*]
set_false_path -from [get_ports rst_n]
set_false_path -from [get_ports {in_a[3]}]
set_multicycle_path 2 -setup -to [get_ports {out[15]}]
set_multicycle_path 1 -hold -to [get_ports {out[15]}]
set_max_delay 0.5 -from [get_ports {in_b[7]}]
set_timing_derate -early 0.95
set_timing_derate -late 1.05
