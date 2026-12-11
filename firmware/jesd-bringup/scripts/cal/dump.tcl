# usage: xsct dump.tcl <bytes> <outfile>
connect -url tcp:127.0.0.1:3121
targets -set -filter {name =~ "MicroBlaze #0*"}
stop
mrd -bin -file [lindex $argv 1] 0x84000000 [expr {[lindex $argv 0] / 4}]
con
puts DUMPED
