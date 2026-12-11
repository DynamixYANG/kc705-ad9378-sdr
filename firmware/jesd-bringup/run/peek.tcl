connect -url tcp:127.0.0.1:3121
targets -set -filter {name =~ "MicroBlaze #0*"}
puts [state]
stop
foreach a {0x7C010000 0x7C011000 0x7C012000 0x7C013000 0x7C014000 0x7C015000 0x7C000000 0x45000000} {
  puts "$a: [mrd -value $a 4]"
}
con
