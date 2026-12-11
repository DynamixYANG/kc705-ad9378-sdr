## impl_1 hook, after post-route phys_opt: re-route the 7-series PCIe hard block <-> MIM BRAM nets
## (XDMA userclk1, 500 MHz, 0 logic levels) in delay-driven mode when they miss timing.
## The PCIE_2_1 site and its BRAMs are LOC'ed by the IP, so routing is the only freedom on these paths;
## the timing-driven router sometimes leaves one of them a few tens of ps short (-0.048 ns in round 5).
## Each pass unroutes the failing nets (slack < MARGIN), routes them first with -delay, then lets the
## router finish and re-check hold. Up to MAX_PASSES passes, stopping early once every userclk1 path
## clears MARGIN; never fails the run by itself. Board build of 2829c98: 3 passes at 0.030 left -0.005 ns,
## 0.050 with 3 more passes met timing, so these are the defaults. Override with the environment
## variables KC705_REROUTE_MARGIN / KC705_REROUTE_PASSES.

set MARGIN 0.050
set MAX_PASSES 6
if {[info exists ::env(KC705_REROUTE_MARGIN)]} { set MARGIN $::env(KC705_REROUTE_MARGIN) }
if {[info exists ::env(KC705_REROUTE_PASSES)]} { set MAX_PASSES $::env(KC705_REROUTE_PASSES) }
set clk [get_clocks -quiet userclk1]
if {[llength $clk] == 0} {
  puts "post_route_pcie: no userclk1 clock, nothing to do"
  return
}
for {set pass 1} {$pass <= $MAX_PASSES} {incr pass} {
  set paths [get_timing_paths -quiet -setup -from $clk -to $clk -slack_lesser_than $MARGIN -max_paths 64 -nworst 1]
  if {[llength $paths] == 0} {
    puts "post_route_pcie: pass $pass: userclk1 setup slack >= $MARGIN ns"
    break
  }
  set nets {}
  foreach p $paths {
    puts "post_route_pcie: pass $pass: [get_property SLACK $p] ns  [get_property STARTPOINT_PIN $p] -> [get_property ENDPOINT_PIN $p]"
    foreach n [get_nets -quiet -of_objects $p] {
      if {[get_property TYPE $n] ne "GLOBAL_CLOCK"} { lappend nets $n }
    }
  }
  set nets [lsort -unique $nets]
  if {[llength $nets] == 0} { break }
  puts "post_route_pcie: pass $pass: re-routing [llength $nets] nets delay-driven"
  route_design -unroute -nets [get_nets $nets]
  route_design -delay -nets [get_nets $nets]
  route_design
}
set wns [get_property SLACK [get_timing_paths -setup -from $clk -to $clk]]
set whs [get_property SLACK [get_timing_paths -hold]]
puts "post_route_pcie: userclk1 WNS $wns ns, design WHS $whs ns"
if {$wns < 0} {
  puts "CRITICAL WARNING: post_route_pcie: userclk1 still fails after re-routing ($wns ns)"
}
