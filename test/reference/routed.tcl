# Writes routed*.txt with OpenSTA. Run it in this directory: sta -no_init -exit routed.tcl
set here [pwd]
set root [file dirname [file dirname $here]]
proc slacks {file} {
  set f [open $file w]
  foreach p [concat [all_registers -data_pins] [all_outputs]] {
    set l [get_property $p full_name]
    foreach k {slack_max_rise slack_max_fall slack_min_rise slack_min_fall} { lappend l [get_property $p $k] }
    puts $f $l
  }
  close $f
}
read_liberty $root/platforms/sky130hd/lib/sky130_fd_sc_hd__tt_025C_1v80.lib
read_verilog $here/routed.v
link_design gcd
read_sdc $here/routed.sdc
slacks $here/routed.txt
read_sdc $here/routed_ocv.sdc
slacks $here/routed_ocv.txt
read_spef $here/routed.spef
slacks $here/routed_spef.txt
# The same with a second, slower and more exact calculator. It wants the wires read again.
set_delay_calculator arnoldi
read_spef $here/routed.spef
slacks $here/routed_arnoldi.txt
