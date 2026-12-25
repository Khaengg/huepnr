# Nangate 45 nm Open Cell Library (FreePDK45 stack).
# Lengths in um, resistance in kohm (per um for wires, per cut for vias), capacitance in fF/um.

set pdk(name)       nangate45
set pdk(lefs)       [list $pdk(dir)/lef/NangateOpenCellLibrary.tech.lef \
                          $pdk(dir)/lef/NangateOpenCellLibrary.macro.mod.lef]
set pdk(libs)       [list $pdk(dir)/lib/NangateOpenCellLibrary_typical.lib]
set pdk(gds)        [list $pdk(dir)/gds/NangateOpenCellLibrary.gds]
set pdk(gds_map)    $pdk(dir)/gds.map
set pdk(rcx_rules)  $pdk(dir)/rcx.rules

set pdk(site)       FreePDK45_38x28_10R_NP_162NW_34O
set pdk(dont_use)   {TAPCELL_X1 FILLCELL_* ANTENNA_X1 AOI211_X1 OAI211_X1}
set pdk(fillers)    {FILLCELL_X32 FILLCELL_X16 FILLCELL_X8 FILLCELL_X4 FILLCELL_X2 FILLCELL_X1}
set pdk(tie_high)   LOGIC1_X1/Z
set pdk(tie_low)    LOGIC0_X1/Z
set pdk(diode)      ANTENNA_X1

set pdk(io_hor)     metal5
set pdk(io_ver)     metal6
set pdk(signal)     metal2-metal10
set pdk(clock)      metal4-metal10
set pdk(core_space) 1.0
set pdk(utilization) 60

proc pdk_tracks {} {
  make_tracks metal1 -x_offset 0.095 -x_pitch 0.19 -y_offset 0.07 -y_pitch 0.14
  make_tracks metal2 -x_offset 0.095 -x_pitch 0.19 -y_offset 0.07 -y_pitch 0.14
  make_tracks metal3 -x_offset 0.095 -x_pitch 0.19 -y_offset 0.07 -y_pitch 0.14
  foreach m {metal4 metal5 metal6} { make_tracks $m -x_offset 0.095 -x_pitch 0.28 -y_offset 0.07 -y_pitch 0.28 }
  foreach m {metal7 metal8}        { make_tracks $m -x_offset 0.095 -x_pitch 0.8  -y_offset 0.07 -y_pitch 0.8 }
  foreach m {metal9 metal10}       { make_tracks $m -x_offset 0.095 -x_pitch 1.6  -y_offset 0.07 -y_pitch 1.6 }
}

proc pdk_tapcells {} {
  tapcell -distance 120 -tapcell_master TAPCELL_X1 -endcap_master TAPCELL_X1
}

proc pdk_floorplan {} {
  pdk_tracks
  pdk_tapcells
}

# Rails on metal1, vertical straps on metal4, horizontal straps on metal7.
# The strap pitch shrinks on small cores so that every rail still meets both nets.
# Two straps of each net at least, on a grid of 0.02 um.
proc pitch_for {core pitch} {
  if {$pitch > $core / 2.0} { return [expr {floor($core / 2.0 / 0.02) * 0.02}] }
  return $pitch
}

proc pdk_power_grid {core_w core_h} {
  add_global_connection -net VDD -pin_pattern {^VDD$} -power
  add_global_connection -net VSS -pin_pattern {^VSS$} -ground
  global_connect
  set_voltage_domain -name CORE -power VDD -ground VSS
  define_pdn_grid -name grid -voltage_domains CORE -pins metal7
  add_pdn_stripe  -grid grid -layer metal1 -width 0.17 -followpins
  add_pdn_stripe  -grid grid -layer metal4 -width 0.48 -pitch [pitch_for $core_w 56.0] -offset 2
  add_pdn_stripe  -grid grid -layer metal7 -width 1.40 -pitch [pitch_for $core_h 30.0] -offset 2
  add_pdn_connect -grid grid -layers {metal1 metal4}
  add_pdn_connect -grid grid -layers {metal4 metal7}
  pdngen
}

proc pdk_wire_rc {} {
  set_layer_rc -layer metal1  -resistance 5.4286e-03  -capacitance 7.41819e-02
  set_layer_rc -layer metal2  -resistance 3.57167e-03 -capacitance 8.33611e-02
  set_layer_rc -layer metal3  -resistance 3.57147e-03 -capacitance 1.03981e-01
  set_layer_rc -layer metal4  -resistance 1.50001e-03 -capacitance 1.19150e-01
  set_layer_rc -layer metal5  -resistance 1.50000e-03 -capacitance 1.09256e-01
  set_layer_rc -layer metal6  -resistance 1.50000e-03 -capacitance 1.14168e-01
  set_layer_rc -layer metal7  -resistance 1.87501e-04 -capacitance 1.17491e-01
  set_layer_rc -layer metal8  -resistance 1.87501e-04 -capacitance 9.45346e-02
  set_layer_rc -layer metal9  -resistance 3.74996e-05 -capacitance 1.06091e-01
  set_layer_rc -layer metal10 -resistance 3.75000e-05 -capacitance 7.37095e-01
  # Mix of the layers that signals use, at 30% track usage; fitted to extracted designs.
  set_wire_rc -signal -resistance 2.35e-03 -capacitance 1.17e-01
  set_wire_rc -clock  -layer metal5
}

proc pdk_routing {} {
  global pdk
  set_routing_layers -signal $pdk(signal) -clock $pdk(clock)
  set_global_routing_layer_adjustment metal2-metal3 0.5
  set_global_routing_layer_adjustment metal4-metal10 0.25
}
