# Pipelined CORDIC, sine and cosine on SKY130 HD. Times in ns, capacitances in pF.
set period 3.2
create_clock -name clk -period $period [get_ports clk]
set_clock_uncertainty [expr {$period * 0.02}] [get_clocks clk]
set_input_delay  [expr {$period * 0.3}] -clock clk [all_inputs -no_clocks]
set_output_delay [expr {$period * 0.3}] -clock clk [all_outputs]
set_driving_cell -lib_cell sky130_fd_sc_hd__buf_2 [all_inputs]
set_load 0.03 [all_outputs]
