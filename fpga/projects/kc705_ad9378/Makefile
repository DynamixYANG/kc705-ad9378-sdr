####################################################################################
## KC705 + AD9378 (ADI hdl_2023_r2 framework, Vivado 2023.2)
##   make            build ADI IP libraries, then the project, bitstream and .xsa
##   make lib        only the ADI IP libraries
##   make clean
####################################################################################

PROJECT_NAME := ad9378_kc705

# parallel out-of-context IP synthesis. Override from the environment (ADI_MAX_OOC_JOBS=4 make), not as a
# make argument: ADI project-xilinx.mk turns command-line variables into a project variant directory.
export ADI_MAX_OOC_JOBS ?= 8

ADI_HDL := ../../ext/adi-hdl

M_DEPS += ad9378_bd.tcl
M_DEPS += dp_core_files.tcl
M_DEPS += fmc_constr.xdc
M_DEPS += $(ADI_HDL)/projects/scripts/adi_pd.tcl
M_DEPS += $(ADI_HDL)/projects/common/kc705/kc705_system_mig.prj
M_DEPS += $(ADI_HDL)/projects/common/kc705/kc705_system_constr.xdc
M_DEPS += $(ADI_HDL)/projects/common/kc705/kc705_system_bd.tcl
M_DEPS += $(ADI_HDL)/library/jesd204/scripts/jesd204.tcl
M_DEPS += $(ADI_HDL)/library/common/ad_iobuf.v
M_DEPS += $(wildcard ../../rtl/*.v ../../rtl/*/*.v ../../rtl/common/*.vh)

LIB_DEPS += axi_clkgen
LIB_DEPS += axi_sysid
LIB_DEPS += sysid_rom
LIB_DEPS += jesd204/ad_ip_jesd204_tpl_adc
LIB_DEPS += jesd204/ad_ip_jesd204_tpl_dac
LIB_DEPS += jesd204/axi_jesd204_rx
LIB_DEPS += jesd204/axi_jesd204_tx
LIB_DEPS += jesd204/jesd204_rx
LIB_DEPS += jesd204/jesd204_tx
LIB_DEPS += xilinx/axi_adxcvr
LIB_DEPS += xilinx/util_adxcvr

# Version words read back by the host (IDENT/GIT_HASH registers)
export KC705_GIT_HASH := $(shell git rev-parse --short=8 HEAD 2>/dev/null || echo 0)

include $(ADI_HDL)/projects/scripts/project-xilinx.mk
