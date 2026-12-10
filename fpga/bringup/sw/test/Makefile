# Host build + test of the bring-up firmware against a software model of the board.
#   make -C fpga/bringup/sw/test
CC      ?= gcc
CFLAGS  ?= -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g
SRC      = ../src/board.c ../src/spi.c ../src/iic.c ../src/board_i2c.c ../src/ad9528.c ../src/ad9378.c ../src/lcd.c
BUILD   ?= /tmp/kc705_bringup_fwtest

all: run

$(BUILD)/test_fw: test_fw.c emu.c emu.h $(SRC) ../src/main.c ../src/*.h stubs/*.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Istubs -I../src -o $@ test_fw.c emu.c $(SRC)

run: $(BUILD)/test_fw
	$(BUILD)/test_fw > $(BUILD)/test_fw.log; rc=$$?; tail -1 $(BUILD)/test_fw.log; \
	  grep "TEST FAIL" $(BUILD)/test_fw.log; exit $$rc

.PHONY: all run
