#!/bin/bash
# con.sh "<cmd>" [timeout_s]: send a console line, wait for the next prompt, print what came back
U=/dev/serial/by-id/usb-Silicon_Labs_CP2103_USB_to_UART_Bridge_Controller_0001-if00-port0
L=~/work/txcal/run/uart.log
n=$(stat -c %s $L)
printf '%s\r' "$1" > $U
timeout ${2:-30} bash -c "until tail -c +$((n+1)) $L | grep -aq 'jesd> '; do sleep 0.3; done"
tail -c +$((n+1)) $L | tr -d '\r'
