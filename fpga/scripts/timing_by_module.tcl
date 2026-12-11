# Summarise failing setup paths by (source module -> endpoint module), for an opened routed design:
#   vivado -mode batch -source fpga/scripts/timing_by_module.tcl -tclargs <routed.dcp> [out.txt]
# Prints, per clock group, how many endpoints fail and the worst slack / logic levels per module pair,
# so each timing iteration needs one short text file instead of full path reports.
set dcp [lindex $argv 0]
set out [expr {[llength $argv] > 1 ? [lindex $argv 1] : "timing_by_module.txt"}]
if {$dcp ne ""} { open_checkpoint $dcp }
proc mod {cell} {
  # dp_core/inst/u_core/u_pz/u_pack/x_reg -> u_core/u_pz/u_pack (drop the leaf cell and the BD prefix)
  set p [split [get_property NAME $cell] /]
  set p [lrange $p 0 end-1]
  set i [lsearch $p inst]
  if {$i >= 0} { set p [lrange $p [expr {$i + 1}] end] }
  return [join [lrange $p 0 3] /]
}
set fh [open $out w]
foreach g [get_path_groups] {
  set paths [get_timing_paths -group $g -setup -max_paths 5000 -nworst 1 -unique_pins -slack_lesser_than 0]
  if {[llength $paths] == 0} continue
  array unset agg
  foreach p $paths {
    set s [get_property STARTPOINT_PIN $p]; set e [get_property ENDPOINT_PIN $p]
    set k "[mod [get_cells -of $s]] -> [mod [get_cells -of $e]]"
    set sl [get_property SLACK $p]; set lv [get_property LOGIC_LEVELS $p]
    if {![info exists agg($k)]} { set agg($k) [list 0 $sl $lv [get_property NAME $s] [get_property NAME $e]] }
    lassign $agg($k) n w l sp ep
    if {$sl < $w} { set w $sl; set l $lv; set sp [get_property NAME $s]; set ep [get_property NAME $e] }
    set agg($k) [list [expr {$n + 1}] $w $l $sp $ep]
  }
  puts $fh "== $g: [llength $paths] failing endpoints"
  foreach k [lsort -command {apply {{a b} {upvar agg agg; expr {[lindex $agg($a) 1] < [lindex $agg($b) 1] ? -1 : 1}}}} [array names agg]] {
    lassign $agg($k) n w l sp ep
    puts $fh [format "  %5d  %7.3f ns  %2d lvl  %s\n                          worst: %s -> %s" $n $w $l $k $sp $ep]
  }
}
close $fh
puts "wrote $out"
