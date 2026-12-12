/* kc705-cfgd flash bootloader: runs from the MicroBlaze LMB BRAM (merged into the bitstream with updatemem),
 * copies the kc705-cfgd image from BPI flash (memory mapped through axi_linear_flash) into DDR3 and jumps
 * to it. No image (bad magic or CRC): prints why and waits, so JTAG loading still works.
 *
 * Image at KC705_BOOT_FLASH_OFFSET, written by scripts/mkimage.py:
 *   header (little endian 32-bit words): magic 'K705' (0x3530374B), version 1, entry, nseg, crc32 of the
 *   segment data, total data bytes, reserved[2]; then nseg x {load_addr, size, data_offset} (data_offset from
 *   the start of the image); then the segment data. size 0 data = zero fill (.bss).
 */
#include <stdint.h>

#include "xparameters.h"

#ifndef KC705_BOOT_FLASH_OFFSET
#define KC705_BOOT_FLASH_OFFSET 0x01000000u /* 16 MB: past the XC7K325T bitstream (~11.4 MB) */
#endif

#if defined(XPAR_AXI_LINEAR_FLASH_S_AXI_MEM0_BASEADDR)
#define FLASH_BASE XPAR_AXI_LINEAR_FLASH_S_AXI_MEM0_BASEADDR
#elif defined(XPAR_EMC_0_S_AXI_MEM0_BASEADDR)
#define FLASH_BASE XPAR_EMC_0_S_AXI_MEM0_BASEADDR
#else
#error "no axi_emc (linear flash) in xparameters.h"
#endif

#define UART_BASE 0x40600000u
#define UART_TX 0x04u
#define UART_STAT 0x08u
#define UART_STAT_TX_FULL (1u << 3)

#define MAGIC 0x3530374Bu
#define MAX_SEG 16u

static void putc_(char c)
{
    while (*(volatile uint32_t *)(UART_BASE + UART_STAT) & UART_STAT_TX_FULL) {}
    *(volatile uint32_t *)(UART_BASE + UART_TX) = (uint8_t)c;
}

static void puts_(const char *s)
{
    while (*s) putc_(*s++);
}

static void puthex(uint32_t v)
{
    int i;
    puts_("0x");
    for (i = 28; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 0xF]);
}

static uint32_t crc32_update(uint32_t crc, const volatile uint8_t *p, uint32_t n)
{
    while (n--) {
        int k;
        crc ^= *p++;
        for (k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

int main(void)
{
    const volatile uint32_t *h = (const volatile uint32_t *)(FLASH_BASE + KC705_BOOT_FLASH_OFFSET);
    const volatile uint8_t *img = (const volatile uint8_t *)h;
    uint32_t entry, nseg, crc_want, total, crc = 0xFFFFFFFFu, i;

    puts_("\r\nkc705 boot: image at flash ");
    puthex(FLASH_BASE + KC705_BOOT_FLASH_OFFSET);
    puts_("\r\n");
    if (h[0] != MAGIC || h[1] != 1u || h[3] == 0u || h[3] > MAX_SEG) {
        puts_("kc705 boot: no image (magic ");
        puthex(h[0]);
        puts_("), waiting for JTAG\r\n");
        for (;;) {}
    }
    entry = h[2];
    nseg = h[3];
    crc_want = h[4];
    total = h[5];
    for (i = 0; i < nseg; i++) {
        const volatile uint32_t *s = &h[8 + 3 * i];
        if (s[1] && s[2]) crc = crc32_update(crc, img + s[2], s[1]);
    }
    crc = ~crc;
    if (crc != crc_want) {
        puts_("kc705 boot: CRC mismatch ");
        puthex(crc);
        puts_(" != ");
        puthex(crc_want);
        puts_(", waiting for JTAG\r\n");
        for (;;) {}
    }
    /* MIG calibration finishes some 100 ms after configuration: wait until DDR3 holds a test pattern */
    {
        volatile uint32_t *t = (volatile uint32_t *)h[8]; /* first segment's load address */
        uint32_t n;
        for (n = 0; n < 50000000u; n++) {
            t[0] = 0xA5C3F00Fu ^ n;
            if (t[0] == (0xA5C3F00Fu ^ n)) break;
        }
    }
    puts_("kc705 boot: CRC ok, ");
    puthex(total);
    puts_(" bytes, copying to DDR3\r\n");
    for (i = 0; i < nseg; i++) {
        const volatile uint32_t *s = &h[8 + 3 * i];
        volatile uint32_t *dst = (volatile uint32_t *)s[0];
        const volatile uint32_t *src = (const volatile uint32_t *)(img + s[2]);
        uint32_t w, words = (s[1] + 3u) / 4u, zero = s[2] == 0u;
        for (w = 0; w < words; w++) dst[w] = zero ? 0u : src[w];
    }
    puts_("kc705 boot: jump to ");
    puthex(entry);
    puts_("\r\n");
    ((void (*)(void))entry)();
    for (;;) {}
}
