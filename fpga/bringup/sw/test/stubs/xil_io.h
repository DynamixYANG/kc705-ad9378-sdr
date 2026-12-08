/* Host-test stand-in for the Xilinx BSP xil_io.h: register accesses go to the board emulator. */
#ifndef XIL_IO_H
#define XIL_IO_H
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uintptr_t UINTPTR;
uint32_t Xil_In32(uint32_t addr);
void Xil_Out32(uint32_t addr, uint32_t val);
#endif
