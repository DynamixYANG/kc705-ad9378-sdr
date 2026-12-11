connect -url tcp:127.0.0.1:3121
puts [targets]
targets -set -filter {name =~ "MicroBlaze #0*"}
puts [state]
