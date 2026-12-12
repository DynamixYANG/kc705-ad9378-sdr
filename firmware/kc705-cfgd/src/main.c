/* kc705-cfgd: MicroBlaze configuration firmware for KC705 + AD9378-2.
 *
 * Serves the host RPC mailbox (regmap MBOX, polled) with rpc_server.c on top of the Talise backend
 * (radio_talise.c), starts a full INIT at power-up, publishes SYS.FW_HEARTBEAT, and offers a UART console
 * (115200 8N1) whose commands go through the same RPC dispatcher as the host.
 *
 * MicroBlaze only: links the Talise API (ADI AD9378-AD9379 API license). Build: scripts/build_fw.tcl.
 */
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc.h"
#include "radio_talise.h"
#include "rpc_server.h"
#include "spi.h"

extern int hal_log_spi;
extern void (*hal_idle_hook)(void);

static kc705_rpc_server_t srv;
static kc705_radio_talise_t radio;
static uint32_t last_idle, last_beat;

/* register offsets as seen from PCIe / UDP; the MicroBlaze sees the same window at 0x7C000000 */
static uint32_t bus_rd(void *ctx, uint32_t addr)
{
    (void)ctx;
    return reg_rd(KC705_MICROBLAZE_REG_BASE + addr);
}

static void bus_wr(void *ctx, uint32_t addr, uint32_t v)
{
    (void)ctx;
    reg_wr(KC705_MICROBLAZE_REG_BASE + addr, v);
}

/* from inside long Talise calls and step waits: answer the mailbox at most once per 0.5 ms */
static void idle_poll(void)
{
    uint32_t t = ticks();
    if ((uint32_t)(t - last_idle) < 500u * TICKS_PER_US) return;
    if ((uint32_t)(t - last_beat) >= 100000u * TICKS_PER_US) { /* keep FW_HEARTBEAT moving: ~10 Hz */
        last_beat = t;
        kc705_rpc_heartbeat(&srv);
    }
    last_idle = t;
    kc705_rpc_service(&srv);
}

static void radio_idle(void *arg)
{
    (void)arg;
    idle_poll();
}

/* ---- console: commands become RPC requests ---------------------------------------------------------- */

static const char *st_name(uint32_t st)
{
    switch (st) {
    case KC705_RPC_ST_OK: return "OK";
    case KC705_RPC_ST_JOB_STARTED: return "JOB_STARTED";
    case KC705_RPC_ST_BUSY: return "BUSY";
    case KC705_RPC_ST_BAD_OPCODE: return "BAD_OPCODE";
    case KC705_RPC_ST_BAD_ARG: return "BAD_ARG";
    case KC705_RPC_ST_NOT_READY: return "NOT_READY";
    case KC705_RPC_ST_HW_ERROR: return "HW_ERROR";
    case KC705_RPC_ST_NOT_SUPPORTED: return "NOT_SUPPORTED";
    case KC705_RPC_ST_TIMEOUT: return "TIMEOUT";
    case KC705_RPC_ST_NOT_FOUND: return "NOT_FOUND";
    default: return "?";
    }
}

static uint32_t creq[2 + KC705_RPC_MAX_ARGS], cresp[2 + KC705_RPC_MAX_REPLY];

/* returns the status; reply words in cresp[2..] */
static uint32_t call(uint16_t op, const uint32_t *args, uint32_t n)
{
    uint32_t nr = 0, st;
    creq[0] = kc705_rpc_hdr(0, op);
    creq[1] = n;
    if (n) memcpy(&creq[2], args, n * sizeof(uint32_t));
    srv.depth++;
    kc705_rpc_handle(&srv, creq, 2 + n, cresp, &nr);
    srv.depth--;
    st = kc705_rpc_hdr_code(cresp[0]);
    if (st != KC705_RPC_ST_OK && st != KC705_RPC_ST_JOB_STARTED)
        cprintf("-> %s%s\r\n", st_name(st), st == KC705_RPC_ST_HW_ERROR ? "" : "");
    if (st == KC705_RPC_ST_HW_ERROR) cprintf("   code 0x%x\r\n", (unsigned)cresp[2]);
    if (st == KC705_RPC_ST_JOB_STARTED) cprintf("-> job %u started\r\n", (unsigned)cresp[2]);
    return st;
}

static uint32_t call_str(uint16_t op, const char *s)
{
    uint32_t a[8];
    kc705_rpc_put_str32(a, s ? s : "");
    return call(op, a, 8);
}

static const char *step_name(uint32_t s)
{
    static const char *n[] = {"NONE", "CLOCKS", "TALISE_INIT", "ARM_LOAD", "RF_PLL", "INIT_CALS",
                              "JESD_LINK", "LINK_CHECK", "TRACK_CALS", "READY"};
    return s < 10 ? n[s] : "?";
}

static void cmd_status(void)
{
    if (call(KC705_OP_STATUS, NULL, 0) == KC705_RPC_ST_OK)
        cprintf("step %s, ready %u, error step %s code 0x%x, LO locked 0x%x, JESD 0x%x, %d mdegC; job %u %s\r\n",
                step_name(cresp[2]), (unsigned)cresp[3], step_name(cresp[4]), (unsigned)cresp[5], (unsigned)cresp[6],
                (unsigned)cresp[7], (int)cresp[8], (unsigned)srv.job.id,
                srv.job.state == KC705_JOB_RUNNING ? "running" : srv.job.state == KC705_JOB_DONE ? "done" : "failed");
    kc705_radio_talise_print_status(&radio);
}

static void help(void)
{
    cprintf("kc705-cfgd commands:\r\n"
            "  s | status            state machine, links, LOs, gains\r\n"
            "  init [profile]        full bring-up (job)\r\n"
            "  relink                redo both JESD links (job)\r\n"
            "  reset                 hold the AD9378 in reset\r\n"
            "  lo <MHz> [aux]        set the RF (or AUX) LO now, radio paused while it relocks\r\n"
            "  txatt <ch> <mdB>      Tx attenuation, ch 0/1\r\n"
            "  orxgain <in> <index>  ORx manual gain index, in 0/1\r\n"
            "  orx <0|1>             ORx input (job)\r\n"
            "  usecase [name]        list use cases / apply one (job)\r\n"
            "  initcal <hex>         init cal mask for the next init (ffffffff = default)\r\n"
            "  cal <hex>             run init cals now (job)\r\n"
            "  track <hex>           tracking cal mask\r\n"
            "  calstat               init / tracking calibration status\r\n"
            "  window <ms>           ORx-off window for Tx tracking cals (job)\r\n"
            "  temp                  AD9378 temperature\r\n"
            "  dcoff <hex>           ORx digital DC offset enable (4 = ORx1, 8 = ORx2, 0 = off)\r\n"
            "  spilog 0|1            print every AD9378 SPI access\r\n"
            "  r <addr> | w <addr> <v>  AD9378 register read / write (hex)\r\n");
}

static void console(char *line)
{
    char *arg = strchr(line, ' ');
    uint32_t a[3];
    if (arg) *arg++ = 0;
    if (!strcmp(line, "s") || !strcmp(line, "status")) {
        cmd_status();
    } else if (!strcmp(line, "init")) {
        call_str(KC705_OP_INIT, arg);
    } else if (!strcmp(line, "relink")) {
        call(KC705_OP_JESD_RELINK, NULL, 0);
    } else if (!strcmp(line, "reset")) {
        call(KC705_OP_RESET, NULL, 0);
    } else if (!strcmp(line, "lo") && arg) {
        uint64_t hz = (uint64_t)strtoul(arg, &arg, 10) * 1000000ull;
        a[0] = (arg && strstr(arg, "aux")) ? KC705_LO_AUX_LO : KC705_LO_RF_PLL;
        a[1] = (uint32_t)hz;
        a[2] = (uint32_t)(hz >> 32);
        if (call(KC705_OP_SET_LO, a, 3) == KC705_RPC_ST_OK) cprintf("LO %u MHz\r\n", (unsigned)(hz / 1000000u));
    } else if (!strcmp(line, "txatt") && arg) {
        a[0] = strtoul(arg, &arg, 0);
        a[1] = strtoul(arg, NULL, 0);
        call(KC705_OP_SET_TX_ATTEN, a, 2);
    } else if (!strcmp(line, "orxgain") && arg) {
        a[0] = strtoul(arg, &arg, 0);
        a[1] = strtoul(arg, NULL, 0);
        call(KC705_OP_SET_ORX_GAIN, a, 2);
    } else if (!strcmp(line, "orx") && arg) {
        a[0] = strtoul(arg, NULL, 0);
        call(KC705_OP_ORX_SELECT, a, 1);
    } else if (!strcmp(line, "usecase")) {
        if (arg) {
            uint32_t w[16];
            kc705_rpc_put_str32(w, arg);
            kc705_rpc_put_str32(w + 8, "");
            call(KC705_OP_USE_CASE_SET, w, 16);
        } else {
            unsigned i;
            for (i = 0; i < kc705_use_case_count; i++)
                cprintf("  %s%-16s %s\r\n", i == srv.use_case ? "*" : " ", kc705_use_cases[i].name, kc705_use_cases[i].desc);
        }
    } else if (!strcmp(line, "initcal") && arg) {
        a[0] = strtoul(arg, NULL, 16);
        if (call(KC705_OP_CAL_INIT_MASK_SET, a, 1) == KC705_RPC_ST_OK) cprintf("init cal mask 0x%05x\r\n", (unsigned)cresp[2]);
    } else if (!strcmp(line, "cal") && arg) {
        a[0] = strtoul(arg, NULL, 16);
        call(KC705_OP_CAL_RUN, a, 1);
    } else if (!strcmp(line, "track") && arg) {
        a[0] = strtoul(arg, NULL, 16);
        if (call(KC705_OP_TRACK_CAL_ENABLE, a, 1) == KC705_RPC_ST_OK) cprintf("tracking 0x%02x\r\n", (unsigned)radio.track_mask);
    } else if (!strcmp(line, "calstat")) {
        kc705_radio_talise_print_cals(&radio);
    } else if (!strcmp(line, "window") && arg) {
        a[0] = strtoul(arg, NULL, 0);
        call(KC705_OP_TRACK_CAL_RUN_WINDOW, a, 1);
    } else if (!strcmp(line, "temp")) {
        if (call(KC705_OP_TEMPERATURE, NULL, 0) == KC705_RPC_ST_OK) cprintf("%d mdegC\r\n", (int)cresp[2]);
    } else if (!strcmp(line, "dcoff") && arg) {
        if (srv.job.state == KC705_JOB_RUNNING) cprintf("-> BUSY\r\n");
        else if (kc705_radio_talise_set_dc_offset(&radio, (uint8_t)strtoul(arg, NULL, 16))) cprintf("-> HW_ERROR\r\n");
    } else if (!strcmp(line, "spilog") && arg) {
        hal_log_spi = arg[0] == '1';
    } else if (!strcmp(line, "r") && arg) {
        uint8_t v = 0;
        unsigned ad = strtoul(arg, NULL, 16);
        spi_reg_read(SPI_CS_AD9378, ad, &v);
        cprintf("0x%04x = 0x%02x\r\n", ad, v);
    } else if (!strcmp(line, "w") && arg) {
        unsigned ad = strtoul(arg, &arg, 16), v = strtoul(arg, NULL, 16);
        spi_reg_write(SPI_CS_AD9378, ad, v);
        cprintf("0x%04x <- 0x%02x\r\n", ad, v);
    } else if (line[0]) {
        help();
    }
}

/* non-blocking line input; returns 1 when a line is complete */
static int uart_line(char *buf, unsigned len, unsigned *n)
{
    int c;
    while ((c = uart_getc_nb()) >= 0) {
        if (c == '\r' || c == '\n') {
            cprintf("\r\n");
            buf[*n] = 0;
            *n = 0;
            return 1;
        }
        if ((c == 8 || c == 127) && *n > 0) {
            (*n)--;
            cprintf("\b \b");
        } else if (c >= 32 && *n < len - 1) {
            buf[(*n)++] = (char)c;
            cprintf("%c", c);
        }
    }
    return 0;
}

int main(void)
{
    kc705_bus_t bus = {bus_rd, bus_wr, NULL};
    char line[80];
    unsigned n = 0;
    uint32_t prev_state = ~0u, prev_job = 0;

    board_init();
    spi_init();
    kc705_radio_talise_init(&radio);
    radio.idle = radio_idle;
    kc705_rpc_init(&srv, bus, &kc705_radio_talise_ops, &radio);
    hal_idle_hook = idle_poll;

    cprintf("\r\n===== kc705-cfgd %u.%u.%u (Talise backend), mailbox at 0x%08x =====\r\n",
            (unsigned)(KC705_FW_VERSION >> 24), (unsigned)((KC705_FW_VERSION >> 16) & 0xFF),
            (unsigned)(KC705_FW_VERSION & 0xFFFF), (unsigned)(KC705_MICROBLAZE_REG_BASE + KC705_MBOX_BASE));
    cprintf("power-up INIT (profile %s); type 'help' for commands\r\n", radio.profiles[0].name);
    call_str(KC705_OP_INIT, "");

    for (;;) {
        kc705_rpc_poll(&srv);
        /* report the end of every job on the console */
        if (srv.job.id != prev_job || srv.job.state != prev_state) {
            if (srv.job.state != KC705_JOB_RUNNING && srv.job.id)
                cprintf("job %u %s%s", (unsigned)srv.job.id, srv.job.state == KC705_JOB_DONE ? "done" : "FAILED",
                        srv.job.state == KC705_JOB_FAILED ? "" : "\r\n");
            if (srv.job.state == KC705_JOB_FAILED)
                cprintf(" at step %s, code 0x%x\r\n", step_name(srv.job.kind == KC705_JOBKIND_SEQUENCE ? srv.job.step : 0),
                        (unsigned)srv.job.err_code);
            if (srv.job.state != KC705_JOB_RUNNING && srv.ready) cprintf("radio READY\r\n");
            prev_job = srv.job.id;
            prev_state = srv.job.state;
        }
        if (uart_line(line, sizeof(line), &n)) {
            console(line);
            cprintf("cfgd> ");
        }
    }
    return 0;
}
