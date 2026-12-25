# Commands

Made with `build/huepnr -exit tools/commands.tcl` from the built-in help. In the shell, `help` lists the
commands and `help <pattern>` shows the options of the commands that match.

Options can be shortened as long as they stay unique. Options in square brackets are optional, and
`value` stands for the argument of an option. Lengths are in um; times, capacitances and resistances
are in the units of the first Liberty file. Objects can be given by name or as the result of
`get_cells`, `get_pins`, `get_ports`, `get_nets` and `get_clocks`.

Many commands and options have the names that OpenROAD and OpenSTA use, so that scripts look familiar.
Options that are accepted only to keep such scripts running are listed under *without effect*; the
shell prints a warning when a script uses one.

## Clock tree

### `balance_clock_tree`

Resize the leaf buffers of existing clock trees to reduce skew.

```
balance_clock_tree [-buf_list value] [-max_slew value]
```

### `clock_tree_synthesis`

Build balanced buffer trees for the clock nets.

```
clock_tree_synthesis [-sink_clustering_enable] [-balance_leaves] [-skip_tuning] [-buf_list value] [-root_buf value] [-clk_nets value] [-sink_clustering_size value] [-sink_clustering_max_diameter value] [-max_slew value]
```

Without effect: `-apply_ndr`, `-branching_point_buffers_distance`, `-clustering_exponent`, `-clustering_unbalance_ratio`, `-distance_between_buffers`, `-insertion_delay`, `-num_static_layers`, `-obstruction_aware`, `-post_cts_disable`, `-wire_unit`

## Constraints

### `create_clock`

Define a clock.

```
create_clock [-add] [-name value] [-period value] [-waveform value] [-comment value] [args]
```

### `create_generated_clock`

Define a clock derived from another clock.

```
create_generated_clock [-invert] [-add] [-name value] [-source value] [-master_clock value] [-divide_by value] [-multiply_by value] [-edges value] [-duty_cycle value] [-comment value] args
```

Without effect: `-combinational`

### `current_design`

Name of the design.

```
current_design [args]
```

### `group_path`

Put paths into a named group.

```
group_path [-default] [-name value] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value]
```

Without effect: `-critical_range`, `-weight`

### `read_sdc`

Read timing constraints.

```
read_sdc [-echo] args
```

### `reset_constraints`

Forget every constraint.

```
reset_constraints
```

### `reset_path`

Remove all path exceptions.

```
reset_path [-setup] [-hold] [-rise] [-fall] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value]
```

### `set_case_analysis`

Constant logic value at pins.

```
set_case_analysis args
```

### `set_clock_gating_check`

Not supported, a warning says what happens instead.

```
set_clock_gating_check [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_clock_groups`

Clocks without timing between them.

```
set_clock_groups [-asynchronous] [-logically_exclusive] [-physically_exclusive] [-group value] [-name value] [-comment value]
```

Without effect: `-allow_paths`

### `set_clock_latency`

Ideal network or source latency.

```
set_clock_latency [-source] [-rise] [-fall] [-min] [-max] [-early] [-late] [-clock value] args
```

### `set_clock_sense`

End clocks at pins with -stop_propagation.

```
set_clock_sense [-stop_propagation] [-positive] [-negative] [-non_unate] [-clock_leaf] [-type value] [-clocks value] [-pulse value] args
```

### `set_clock_transition`

Transition time of ideal clocks.

```
set_clock_transition [-rise] [-fall] [-min] [-max] args
```

### `set_clock_uncertainty`

Clock uncertainty.

```
set_clock_uncertainty [-setup] [-hold] [-rise] [-fall] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] args
```

### `set_data_check`

Not supported, a warning says what happens instead.

```
set_data_check [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_disable_timing`

Disable timing arcs.

```
set_disable_timing [-from value] [-to value] args
```

### `set_dont_touch`

Keep cells or nets unchanged.

```
set_dont_touch args
```

### `set_dont_use`

Keep library cells away from the optimizer.

```
set_dont_use args
```

### `set_drive`

Drive resistance of input ports.

```
set_drive [-rise] [-fall] [-min] [-max] args
```

### `set_driving_cell`

Library cell that drives input ports.

```
set_driving_cell [-rise] [-fall] [-min] [-max] [-dont_scale] [-lib_cell value] [-cell value] [-library value] [-pin value] [-from_pin value] [-input_transition_rise value] [-input_transition_fall value] args
```

Without effect: `-multiply_by`, `-no_design_rule`

### `set_false_path`

Paths that need no timing check.

```
set_false_path [-setup] [-hold] [-rise] [-fall] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value]
```

Without effect: `-reset_path`

### `set_fix_hold`

Accepted, has no meaning here.

```
set_fix_hold [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_hierarchy_separator`

Accepted, has no meaning here.

```
set_hierarchy_separator [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_ideal_latency`

Not supported, a warning says what happens instead.

```
set_ideal_latency [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_ideal_network`

Not supported, a warning says what happens instead.

```
set_ideal_network [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_ideal_transition`

Not supported, a warning says what happens instead.

```
set_ideal_transition [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_input_delay`

External delay before an input port.

```
set_input_delay [-clock_fall] [-rise] [-fall] [-min] [-max] [-add_delay] [-network_latency_included] [-source_latency_included] [-clock value] [-reference_pin value] args
```

### `set_input_transition`

Transition time at input ports.

```
set_input_transition [-rise] [-fall] [-min] [-max] args
```

### `set_load`

External load on ports.

```
set_load [-pin_load] [-wire_load] [-min] [-max] [-rise] [-fall] args
```

Without effect: `-subtract_pin_load`

### `set_logic_dc`

Not supported, a warning says what happens instead.

```
set_logic_dc [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_max_area`

Accepted, has no meaning here.

```
set_max_area [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_max_capacitance`

Capacitance limit of the design or of pins.

```
set_max_capacitance args
```

### `set_max_delay`

Maximum delay of paths.

```
set_max_delay [-rise] [-fall] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value] args
```

Without effect: `-datapath_only`, `-ignore_clock_latency`

### `set_max_dynamic_power`

Accepted, has no meaning here.

```
set_max_dynamic_power [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_max_fanout`

Fanout limit of the design or of input ports.

```
set_max_fanout args
```

### `set_max_leakage_power`

Accepted, has no meaning here.

```
set_max_leakage_power [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_max_time_borrow`

Not supported, a warning says what happens instead.

```
set_max_time_borrow [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_max_transition`

Transition limit of the design, clocks or pins.

```
set_max_transition [-clock_path] [-data_path] [-rise] [-fall] args
```

### `set_min_delay`

Minimum delay of paths.

```
set_min_delay [-rise] [-fall] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value] args
```

Without effect: `-ignore_clock_latency`

### `set_multicycle_path`

Paths that may take several cycles.

```
set_multicycle_path [-setup] [-hold] [-start] [-end] [-rise] [-fall] [-from value] [-rise_from value] [-fall_from value] [-to value] [-rise_to value] [-fall_to value] [-through value] [-rise_through value] [-fall_through value] [-comment value] args
```

Without effect: `-reset_path`

### `set_operating_conditions`

Accepted, has no meaning here.

```
set_operating_conditions [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_output_delay`

External delay after an output port.

```
set_output_delay [-clock_fall] [-rise] [-fall] [-min] [-max] [-add_delay] [-network_latency_included] [-source_latency_included] [-clock value] [-reference_pin value] args
```

### `set_propagated_clock`

Use the real clock network delay.

```
set_propagated_clock args
```

### `set_sense`

End clocks at pins with -stop_propagation.

```
set_sense [-stop_propagation] [-positive] [-negative] [-non_unate] [-clock_leaf] [-type value] [-clocks value] [-pulse value] args
```

### `set_timing_derate`

Scale delays for on-chip variation.

```
set_timing_derate [-early] [-late] [-cell_delay] [-net_delay] [-cell_check] [-data] [-clock] [-rise] [-fall] args
```

### `set_units`

Check the units of the constraints.

```
set_units [-time value] [-capacitance value] [-resistance value] [-voltage value] [-current value] [-power value] [-distance value]
```

### `set_voltage`

Accepted, has no meaning here.

```
set_voltage [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_wire_load_mode`

Accepted, has no meaning here.

```
set_wire_load_mode [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_wire_load_model`

Accepted, has no meaning here.

```
set_wire_load_model [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `set_wire_load_selection_group`

Accepted, has no meaning here.

```
set_wire_load_selection_group [-high] [-low] [-rise] [-fall] [-no_propagate] [-max value] [-min value] [-library value] [-name value] [-from value] [-to value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-setup value] [-hold value] [-object_list value] [-analysis_type value] [args]
```

### `unset_dont_use`

Allow library cells again.

```
unset_dont_use args
```

### `unset_propagated_clock`

Return to ideal clocks.

```
unset_propagated_clock args
```

### `write_sdc`

Write the constraints that are in effect.

```
write_sdc args
```

## Design

### `connect_pin`

Connect a pin to a net.

```
connect_pin args
```

### `core_area`

Corners of the core in um.

```
core_area
```

### `delete_instance`

Delete instances.

```
delete_instance args
```

### `delete_net`

Delete nets.

```
delete_net args
```

### `design_area`

Area of all cells but the fillers in um2.

```
design_area
```

### `die_area`

Corners of the die in um.

```
die_area
```

### `disconnect_pin`

Disconnect a pin.

```
disconnect_pin args
```

### `make_instance`

Create an instance.

```
make_instance args
```

### `make_net`

Create a net.

```
make_net args
```

### `place_inst`

Place an instance: name x y ?orient?.

```
place_inst [-fixed] args
```

### `replace_cell`

Swap the library cell of an instance.

```
replace_cell args
```

### `report_cell_usage`

Number and area of cells by type.

```
report_cell_usage [-verbose]
```

### `report_design`

Summary of the loaded design.

```
report_design
```

### `report_design_area`

Cell area and utilisation of the rows.

```
report_design_area
```

### `report_layers`

Technology layers.

```
report_layers
```

### `report_wire_length`

Routed wire length and vias per layer.

```
report_wire_length
```

### `size_cell`

Same as replace_cell.

```
size_cell args
```

## Extraction

### `extract_parasitics`

Extract resistance and capacitance of the detailed routes and use them for timing.

```
extract_parasitics [-ext_model_file value]
```

Without effect: `-cc_model`, `-context_depth`, `-corner`, `-corner_cnt`, `-coupling_threshold`, `-lef_res`, `-max_res`

### `read_spef`

Read parasitics and use them for timing.

```
read_spef args
```

Without effect: `-corner`, `-coupling_reduction_factor`, `-increment`, `-keep_capacitive_coupling`, `-max`, `-min`, `-path`, `-reduce`

### `write_spef`

Write extracted parasitics.

```
write_spef args
```

## Files

### `link_design`

Build the netlist of the top module.

```
link_design args
```

### `read_def`

Read a DEF file.

```
read_def [-floorplan_initialize] [-incremental] args
```

### `read_guides`

Read routing guides.

```
read_guides args
```

### `read_lef`

Read technology and cell LEF files.

```
read_lef [-tech] [-library] args
```

### `read_lib`

Same as read_liberty.

```
read_lib [-corner value] args
```

Without effect: `-max`, `-min`

### `read_liberty`

Read Liberty timing libraries.

```
read_liberty [-infer_latches] [-corner value] args
```

Without effect: `-max`, `-min`

### `read_verilog`

Read gate-level Verilog.

```
read_verilog args
```

### `save_image`

Draw the layout into a PNG file; -area is in um, -highlight takes nets and cells.

```
save_image [-no_cells] [-no_power] [-no_routes] [-width value] [-area value] [-layers value] [-highlight value] args
```

### `write_cdl`

Write a SPICE netlist for LVS; -masters lists the CDL files of the libraries.

```
write_cdl [-include_fillers] [-masters value] args
```

### `write_def`

Write the design as DEF 5.8.

```
write_def args
```

### `write_gds`

Write the layout as GDSII; -merge lists the GDS files of the libraries.

```
write_gds [-layer_map value] [-merge value] args
```

### `write_guides`

Write the global routing guides.

```
write_guides args
```

### `write_html`

Write a layout viewer that opens in a web browser: cells, wires, timing paths, heat maps.

```
write_html [-paths value] [-title value] [-page value] args
```

### `write_verilog`

Write the netlist.

```
write_verilog [-include_pwr_gnd] [-remove_cells value] args
```

## Floorplan

### `clear_io_pin_constraints`

Forget the pin regions.

```
clear_io_pin_constraints
```

### `create_obstruction`

Keep wires out of an area of a layer.

```
create_obstruction [-region value] [-layer value]
```

### `create_placement_blockage`

Keep cells out of an area.

```
create_placement_blockage [-soft] [-region value] [-density value]
```

### `cut_rows`

Remove row parts under macros.

```
cut_rows [-halo_width_x value] [-halo_width_y value]
```

### `initialize_floorplan`

Create the die, the core and the rows.

```
initialize_floorplan [-die_area value] [-core_area value] [-utilization value] [-aspect_ratio value] [-core_space value] [-site value] [-sites value]
```

### `make_tracks`

Define routing tracks (LEF pitch by default).

```
make_tracks [-x_offset value] [-x_pitch value] [-y_offset value] [-y_pitch value] [args]
```

### `place_macro`

Fix a macro with its lower left corner at a location, moved by less than a pitch so that its pins meet the tracks.

```
place_macro [-macro_name value] [-location value] [-orientation value]
```

### `place_pin`

Place one pin at a location.

```
place_pin [-force_to_die_boundary] [-pin_name value] [-layer value] [-location value] [-pin_size value]
```

### `place_pins`

Place the IO pins on the die boundary.

```
place_pins [-random] [-min_distance_in_tracks] [-hor_layers value] [-ver_layers value] [-min_distance value] [-corner_avoidance value] [-exclude value]
```

Without effect: `-annealing`, `-random_seed`

### `set_io_pin_constraint`

Keep pins on a part of the boundary, for example -region left:10-50.

```
set_io_pin_constraint [-pin_names value] [-direction value] [-region value]
```

### `tapcell`

Place well taps and endcaps.

```
tapcell [-distance value] [-tapcell_master value] [-endcap_master value] [-halo_width_x value] [-halo_width_y value]
```

Without effect: `-endcap_cpp`, `-tap_prefix`

## Objects

### `all_clocks`

All clocks.

```
all_clocks
```

### `all_fanin`

Pins that reach the given pins.

```
all_fanin [-startpoints_only] [-only_cells] [-flat] [-to value]
```

### `all_fanout`

Pins reached from the given pins.

```
all_fanout [-endpoints_only] [-only_cells] [-flat] [-from value]
```

### `all_inputs`

All input ports.

```
all_inputs [-no_clocks]
```

### `all_outputs`

All output ports.

```
all_outputs
```

### `all_registers`

All sequential cells or their pins.

```
all_registers [-cells] [-clock_pins] [-data_pins] [-output_pins] [-clock value]
```

### `filter_collection`

Objects that satisfy a filter expression.

```
filter_collection args
```

### `get_attribute`

Same as get_property.

```
get_attribute [-quiet] args
```

### `get_cells`

Find cells.

```
get_cells [-quiet] [-hierarchical] [-regexp] [-nocase] [-of_objects value] [-filter value] [args]
```

### `get_clocks`

Find clocks.

```
get_clocks [-quiet] [-hierarchical] [-regexp] [-nocase] [-of_objects value] [-filter value] [args]
```

### `get_lib_cells`

Find library cells.

```
get_lib_cells [-quiet] [-of_objects value] [-filter value] [args]
```

### `get_lib_pins`

Find library pins (cell/pin).

```
get_lib_pins [-quiet] [-filter value] args
```

### `get_nets`

Find nets.

```
get_nets [-quiet] [-hierarchical] [-regexp] [-nocase] [-of_objects value] [-filter value] [args]
```

### `get_pins`

Find cell pins (cell/pin).

```
get_pins [-quiet] [-hierarchical] [-regexp] [-nocase] [-of_objects value] [-filter value] [args]
```

### `get_ports`

Find ports.

```
get_ports [-quiet] [-hierarchical] [-regexp] [-nocase] [-of_objects value] [-filter value] [args]
```

### `get_property`

Value of an object property.

```
get_property [-quiet] args
```

## Optimisation

### `check_incremental_timing`

Compare the incrementally updated slacks with a calculation from scratch; returns the largest difference.

```
check_incremental_timing
```

### `insert_tiecells`

Drive constant pins with tie cells, one per pin.

```
insert_tiecells args
```

Without effect: `-prefix`

### `recover_area`

Make cells with spare slack smaller.

```
recover_area [-setup_margin value] [-hold_margin value]
```

### `repair_design`

Buffer and size nets that violate slew, load, fanout or length limits.

```
repair_design [-verbose] [-max_wire_length value] [-slew_margin value] [-cap_margin value] [-max_utilization value]
```

Without effect: `-pre_placement`

### `repair_timing`

Repair setup (default) and hold violations by sizing, buffering and pin swapping.

```
repair_timing [-setup] [-hold] [-allow_setup_violations] [-skip_pin_swap] [-skip_buffering] [-skip_sizing] [-post_route] [-verbose] [-setup_margin value] [-hold_margin value] [-max_utilization value] [-repair_tns value] [-max_passes value] [-max_buffer_percent value] [-slew_margin value] [-cap_margin value] [-recover_power value]
```

Without effect: `-sequence`, `-skip_buffer_removal`, `-skip_gate_cloning`

## Placement

### `check_placement`

Check rows, sites, orientation and overlaps.

```
check_placement [-verbose]
```

### `detailed_placement`

Legalize the placement.

```
detailed_placement
```

Without effect: `-disallow_one_site_gaps`, `-max_displacement`

### `filler_placement`

Fill the gaps between cells.

```
filler_placement [-prefix value] args
```

### `global_placement`

Analytical placement of the standard cells.

```
global_placement [-timing_driven] [-routability_driven] [-skip_io] [-incremental] [-skip_initial_place] [-place_ios] [-quiet] [-density value] [-overflow value] [-bin_grid_count value] [-pad_left value] [-pad_right value] [-max_iterations value] [-init_density_penalty value] [-density_lb_addon value] [-hor_layers value] [-ver_layers value]
```

### `improve_placement`

Shorten wires by swapping, moving and reordering cells; -routability_driven keeps cells out of crowded areas.

```
improve_placement [-routability_driven] [-passes value]
```

### `legalize_placement`

Move cells to legal sites with little displacement.

```
legalize_placement
```

### `optimize_mirroring`

Mirror cells to shorten wires.

```
optimize_mirroring
```

### `remove_fillers`

Delete the filler cells.

```
remove_fillers
```

### `set_placement_padding`

Keep free sites next to cells during global placement.

```
set_placement_padding [-global] [-left value] [-right value] [-masters value] [-instances value]
```

## Power grid

### `add_global_connection`

Connect cell power pins by name.

```
add_global_connection [-power] [-ground] [-defer_connection] [-net value] [-inst_pattern value] [-pin_pattern value]
```

Without effect: `-region`

### `add_pdn_connect`

Connect two layers of the grid with vias.

```
add_pdn_connect [-grid value] [-layers value]
```

Without effect: `-cut_pitch`, `-dont_use_vias`, `-fixed_vias`, `-max_columns`, `-max_rows`, `-ongrid`, `-split_cuts`

### `add_pdn_ring`

Add core rings.

```
add_pdn_ring [-add_connect] [-grid value] [-layers value] [-widths value] [-spacings value] [-core_offsets value] [-starts_with value]
```

Without effect: `-extend_to_boundary`, `-nets`

### `add_pdn_stripe`

Add stripes or followpins.

```
add_pdn_stripe [-followpins] [-extend_to_core_ring] [-extend_to_boundary] [-snap_to_grid] [-grid value] [-layer value] [-width value] [-pitch value] [-offset value] [-spacing value] [-starts_with value] [-number_of_straps value]
```

Without effect: `-nets`

### `analyze_power_grid`

Static IR drop of a supply net; the current comes from report_power, the supply feeds both ends of the top straps or the points of -vsrc (x y ?drop? in um and V).

```
analyze_power_grid [-net value] [-voltage value] [-vsrc value] [-voltage_file value]
```

### `check_power_grid`

Look for shorts and opens in the power grid.

```
check_power_grid [-net value]
```

### `clear_global_connect`

Forget the connection rules.

```
clear_global_connect
```

### `define_pdn_grid`

Start a power grid definition.

```
define_pdn_grid [-macro] [-default] [-name value] [-voltage_domains value] [-pins value] [-starts_with value] [-halo value]
```

Without effect: `-bump`, `-cells`, `-existing`, `-grid_over_boundary`, `-grid_over_pg_pins`, `-instances`, `-orient`

### `global_connect`

Apply the connection rules to all cells.

```
global_connect [-force] [-verbose]
```

### `pdngen`

Build the power grid.

```
pdngen [-verbose] [-reset] [-ripup] [args]
```

Without effect: `-dont_add_pins`, `-skip_trim`

### `reset_pdn`

Forget all grid definitions.

```
reset_pdn
```

### `set_voltage_domain`

Name the power and ground nets.

```
set_voltage_domain [-name value] [-power value] [-ground value]
```

Without effect: `-region`, `-secondary_power`

## Routing

### `check_antennas`

Compare the metal on every gate with the antenna rules of the LEF.

```
check_antennas [-report_violating_nets] [-report_file value]
```

### `check_drc`

Check the routes against the rules of the technology LEF.

```
check_drc [-output_file value] [-max_lines value]
```

### `check_routes`

Look for nets whose pins are not connected.

```
check_routes
```

### `detailed_route`

Route the nets on tracks without rule violations.

```
detailed_route [-quiet] [-changed] [-output_drc value] [-droute_end_iter value] [-iterations value] [-verbose value] [-bottom_routing_layer value] [-top_routing_layer value] [-nets value]
```

Without effect: `-clean_patches`, `-drc_report_iter_step`, `-min_access_points`, `-no_pin_access`, `-or_k`, `-or_seed`, `-output_maze`, `-repair_pdn_vias`, `-save_guide_updates`, `-via_in_pin_bottom_layer`, `-via_in_pin_top_layer`

### `global_route`

Plan the nets on a tile grid.

```
global_route [-verbose] [-allow_congestion] [-quiet] [-guide_file value] [-congestion_iterations value] [-tile_tracks value]
```

Without effect: `-congestion_report_file`

### `repair_antennas`

Put diodes next to gates with too much metal and reroute their nets.

```
repair_antennas [-iterations value] [-ratio_margin value] args
```

### `report_congestion`

Use of the routing layers; -map_file writes demand and capacity of every tile.

```
report_congestion [-map_file value]
```

### `set_global_routing_layer_adjustment`

Share of the tracks to keep free.

```
set_global_routing_layer_adjustment args
```

### `set_routing_layers`

Layers for signal and clock nets.

```
set_routing_layers [-signal value] [-clock value]
```

## Shell

### `help`

List commands, or show the options of the commands that match a pattern.

```
help [args]
```

### `log_file`

Copy all messages to a file.

```
log_file [-append] [args]
```

### `redirect`

Send the report output of a script to a file or a variable.

```
redirect [-append] [-tee] [-file value] [-variable value] args
```

### `set_thread_count`

Threads used by the engines (0 = all cores).

```
set_thread_count args
```

### `write_metrics`

Write the collected metrics as JSON.

```
write_metrics args
```

## Timing

### `define_corners`

Declare analysis corners.

```
define_corners args
```

### `drv_violations`

Number of transition, capacitance and fanout violations as a value.

```
drv_violations [-max_slew] [-max_capacitance] [-max_fanout]
```

### `estimate_parasitics`

Wire load from placement or global routes.

```
estimate_parasitics [-placement] [-global_routing] [-none]
```

### `report_check_types`

Transition, capacitance and fanout violations.

```
report_check_types [-violators] [-max_slew] [-max_capacitance] [-max_fanout] [-max_lines value]
```

### `report_checks`

Report the worst timing paths.

```
report_checks [-nets] [-capacitance] [-transition_time] [-input_pins] [-from value] [-to value] [-through value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-rise_through value] [-fall_through value] [-class value] [-path_delay value] [-delay_type value] [-format value] [-path_type value] [-fields value] [-digits value] [-group_count value] [-endpoint_count value] [-group_path_count value] [-max_paths value] [-slack_max value] [-slack_lesser_than value] [-corner value]
```

Without effect: `-unconstrained`

### `report_clock_skew`

Latency and skew of every clock.

```
report_clock_skew
```

### `report_clocks`

List the clocks.

```
report_clocks
```

### `report_net`

Connections, load and slew of a net.

```
report_net args
```

### `report_power`

Power estimate from default activities.

```
report_power [-activity value]
```

### `report_timing`

Same as report_checks.

```
report_timing [-nets] [-capacitance] [-transition_time] [-input_pins] [-from value] [-to value] [-through value] [-rise_from value] [-fall_from value] [-rise_to value] [-fall_to value] [-rise_through value] [-fall_through value] [-class value] [-path_delay value] [-delay_type value] [-format value] [-path_type value] [-fields value] [-digits value] [-group_count value] [-endpoint_count value] [-group_path_count value] [-max_paths value] [-slack_max value] [-slack_lesser_than value] [-corner value]
```

Without effect: `-unconstrained`

### `report_timing_summary`

Slack per path class (reg2reg, in2reg, ...).

```
report_timing_summary [-max] [-min] [-setup] [-hold]
```

### `report_tns`

Total negative slack.

```
report_tns [-max] [-min] [-setup] [-hold]
```

### `report_units`

Units of the shell.

```
report_units
```

### `report_wns`

Worst negative slack.

```
report_wns [-max] [-min] [-setup] [-hold]
```

### `report_worst_slack`

Worst slack, also when positive.

```
report_worst_slack [-max] [-min] [-setup] [-hold]
```

### `set_layer_rc`

Resistance and capacitance per micron of a layer, or via resistance.

```
set_layer_rc [-layer value] [-via value] [-resistance value] [-capacitance value]
```

Without effect: `-corner`

### `set_wire_rc`

Wire resistance and capacitance used before routing.

```
set_wire_rc [-signal] [-clock] [-layer value] [-resistance value] [-capacitance value] [-layers value]
```

### `total_negative_slack`

Total negative slack as a value.

```
total_negative_slack [-max] [-min]
```

### `violating_endpoint_count`

Number of violating endpoints.

```
violating_endpoint_count [-max] [-min]
```

### `worst_slack`

Worst slack as a value.

```
worst_slack [-max] [-min]
```
