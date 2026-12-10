## KC705 + AD9378 project, built on the ADI HDL framework (hdl_2023_r2, Vivado 2023.2).
## Run through the Makefile in this folder (make), which builds the ADI IP libraries first.

# multi-threaded synthesis / implementation (Vivado caps at 8 per process)
set_param general.maxThreads 8

set FPGA_DIR [file normalize [file join [file dirname [info script]] ../..]]
source $FPGA_DIR/ext/adi-hdl/scripts/adi_env.tcl
source $ad_hdl_dir/projects/scripts/adi_project_xilinx.tcl
source $ad_hdl_dir/projects/scripts/adi_board.tcl

adi_project ad9378_kc705

adi_project_files ad9378_kc705 [list \
  "system_top.v" \
  "fmc_constr.xdc" \
  "system_constr.xdc" \
  "$ad_hdl_dir/library/common/ad_iobuf.v" \
  "$ad_hdl_dir/projects/common/kc705/kc705_system_constr.xdc" ]

adi_project_run ad9378_kc705
