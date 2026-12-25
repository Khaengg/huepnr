# Histogram with two memory macros on Nangate45. The memories sit left and right with their pins
# towards the logic in the middle.
set cfg(top)         hist
set cfg(netlist)     $cfg(dir)/netlist/nangate45.v
set cfg(sdc)         $cfg(dir)/nangate45.sdc
set cfg(lefs)        $cfg(dir)/macros/fakeram45_256x32.lef
set cfg(libs)        $cfg(dir)/macros/fakeram45_256x32.lib
set cfg(die_area)    {0 0 196.08 72.8}
set cfg(core_area)   {1.9 1.4 194.18 71.4}
set cfg(macros)      {{mem1 0 2.8 MY} {mem0 113.62 2.8 R0}}
