# Object queries, properties and errors of the shell.
source [file dirname [info script]]/util.tcl
load_netlist nangate45 gcd gcd
same "inputs" [llength [all_inputs]] 36
same "outputs" [llength [all_outputs]] 18
same "ports of a bus" [llength [get_ports in_a*]] 16
same "one bit" [get_property [get_ports {in_a[3]}] full_name] {in_a[3]}
set regs [all_registers -cells]
same "registers" [llength $regs] 34
same "clock pins" [llength [all_registers -clock_pins]] 34
foreach c [lrange $regs 0 3] { check "$c is a flip-flop" [string match DFF* [get_property $c ref_name]] }
set nets [get_nets -of_objects [get_pins [get_property [lindex $regs 0] full_name]/CK]]
same "clock net" [get_property $nets full_name] clk
same "filter" [llength [get_cells -filter "ref_name =~ DFF*"]] 34
same "library cells" [llength [get_lib_cells */INV_X*]] 6
fails "missing port" { get_ports nothing_here -quiet; get_property [get_ports nothing_here] direction }
# Every command that uses its arguments names them.
redirect -variable all { help * }
set nameless {}
foreach line [split $all \n] { if {[regexp {^  usage: (\S+) \.\.\.$} $line -> c]} { lappend nameless $c } }
same "commands whose arguments have no meaning" [llength $nameless] 17
fails "unknown option" { report_checks -no_such_option }
fails "unknown command" { no_such_command }
fails "missing file" { read_lef /nonexistent.lef }
finish
