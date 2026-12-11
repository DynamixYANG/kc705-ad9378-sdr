connect -url tcp:127.0.0.1:3121
targets -set -filter {name =~ "MicroBlaze #0*"}
stop
puts "XPORT.STATUS [format 0x%08x [mrd -value 0x7C001008]]"
con
