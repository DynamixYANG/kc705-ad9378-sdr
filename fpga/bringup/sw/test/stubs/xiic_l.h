/* Host-test stand-in for the Xilinx BSP xiic_l.h (polled low-level AXI IIC driver). */
#ifndef XIIC_L_H
#define XIIC_L_H
#include "xil_io.h"
#define XIIC_STOP 0x00
#define XIIC_REPEATED_START 0x01
#define XIIC_RESETR_OFFSET 0x40
#define XIIC_RESET_MASK 0x0000000A
unsigned XIic_Send(UINTPTR BaseAddress, u8 Address, u8 *BufferPtr, unsigned ByteCount, u8 Option);
unsigned XIic_Recv(UINTPTR BaseAddress, u8 Address, u8 *BufferPtr, unsigned ByteCount, u8 Option);
#endif
