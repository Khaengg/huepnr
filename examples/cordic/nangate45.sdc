# Pipelined CORDIC, sine and cosine on Nangate45. Times in ns, capacitances in fF.
set period 0.7
create_clock -name clk -period $period [get_ports clk]
set_clock_uncertainty [expr {$period * 0.02}] [get_clocks clk]
set_input_delay  [expr {$period * 0.3}] -clock clk [all_inputs -no_clocks]
set_output_delay [expr {$period * 0.3}] -clock clk [all_outputs]
set_driving_cell -lib_cell BUF_X2 [all_inputs]
set_load 5 [all_outputs]
