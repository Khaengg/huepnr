# Writes sta.txt with OpenSTA. Run it in this directory: sta -no_init -exit sta.tcl
set here [pwd]
set root [file dirname [file dirname $here]]
read_liberty $root/platforms/nangate45/lib/NangateOpenCellLibrary_typical.lib
read_verilog $root/examples/gcd/netlist/nangate45.v
link_design gcd
read_sdc $here/sta.sdc
set f [open $here/sta.txt w]
foreach p [concat [all_registers -data_pins] [all_outputs]] {
  puts $f "[get_property $p full_name] [get_property $p slack_max] [get_property $p slack_min]"
}
close $f
