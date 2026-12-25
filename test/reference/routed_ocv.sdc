# Read after routed.sdc: early and late clocks, derates, and output delays that count from the clock
# source. OpenSTA 2.5 takes the late clock at the reference pin of an output delay also for setup,
# so that option is compared without variation only.
set_clock_latency -source -early 0.05 [get_clocks clk]
set_clock_latency -source -late 0.09 [get_clocks clk]
set_output_delay 0.8 -clock clk [get_ports {out[*] out_valid}]
set_timing_derate -early 0.96
set_timing_derate -late 1.04
