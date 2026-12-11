connect -url tcp:127.0.0.1:3121
targets -set -filter {name =~ "MicroBlaze #0*"}
stop
foreach {n a c} {tpl_ver 0x7C012000 1 tpl_rstn 0x7C012040 4 tpl_clk 0x7C012054 2 ch0 0x7C012400 8 ch1 0x7C012440 8 txjesd 0x7C014000 4 orxjesd 0x7C018000 4 orxtpl 0x7C01C000 1} {
  puts "$n $a: [mrd -value $a $c]"
}
con
