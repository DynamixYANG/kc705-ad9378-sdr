# load the MicroBlaze firmware only (FPGA already configured from flash; keeps the PCIe link)
connect -url tcp:127.0.0.1:3121
targets -set -filter {name =~ "MicroBlaze #0*"}
rst -processor
after 200
dow ${::env(ELF)}
con
puts LOADED
