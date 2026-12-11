connect -url tcp:127.0.0.1:3121
puts [targets]
targets -set -filter {name =~ "xc7k325t*"}
fpga -f /home/yang/work/jesd/firmware/jesd-bringup/run/system_top_remap.bit
after 1000
puts [targets]
targets -set -filter {name =~ "MicroBlaze #0*"}
rst -processor
after 200
dow /home/yang/work/jesd/firmware/jesd-bringup/build/jesd_bringup.elf
con
puts LOADED
