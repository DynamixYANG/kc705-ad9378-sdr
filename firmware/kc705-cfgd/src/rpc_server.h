/* kc705-cfgd RPC server core: mailbox handling, job state machine, bring-up sequence.
 * Portable C99, single threaded. On MicroBlaze the main loop calls kc705_rpc_poll() forever;
 * in the host simulator it is called from register accesses. */
#ifndef KC705_RPC_SERVER_H
#define KC705_RPC_SERVER_H

#include <stdint.h>

#include "radio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KC705_FW_VERSION 0x00010000u /* [31:24] major [23:16] minor [15:0] patch */

typedef struct {
    uint32_t (*rd)(void *ctx, uint32_t addr); /* AXI-Lite read (absolute address from kc705_regmap.h) */
    void (*wr)(void *ctx, uint32_t addr, uint32_t v);
    void *ctx;
} kc705_bus_t;

typedef enum { KC705_JOBKIND_NONE = 0, KC705_JOBKIND_SEQUENCE, KC705_JOBKIND_CAL, KC705_JOBKIND_PRBS, KC705_JOBKIND_EYESCAN, KC705_JOBKIND_ORX_SELECT, KC705_JOBKIND_TRACK_WINDOW, KC705_JOBKIND_NOP } kc705_jobkind_t;

typedef struct {
    kc705_bus_t bus;
    const kc705_radio_ops_t *ops;
    void *radio;

    uint16_t last_seq;
    int have_seq;
    uint32_t heartbeat;
    int in_step; /* a job step is running: requests are being served from inside it (kc705_rpc_service) */
    int depth;   /* requests being handled; > 1 when one is served from inside another */

    /* radio state */
    uint32_t step;      /* last completed step */
    uint32_t ready;
    uint32_t err_step;
    uint32_t err_code;
    int profile;        /* index of active profile, -1 none */
    uint64_t lo_hz;     /* LO to apply at RF_PLL step */
    uint32_t init_cal_mask;
    uint32_t track_mask;
    uint32_t orx_input; /* KC705_ORX1 / KC705_ORX2, applied at TALISE_INIT and by ORX_SELECT */
    uint32_t use_case;  /* index into kc705_use_cases, applied at TALISE_INIT */
    uint64_t aux_lo_hz; /* ORx LO applied at RF_PLL step when the use case puts the ORx on the AUX PLL */

    /* single job slot */
    struct {
        uint32_t id;
        kc705_jobkind_t kind;
        uint32_t state;     /* KC705_JOB_* */
        uint32_t step;      /* next step for sequences */
        uint32_t last_step; /* final step for sequences */
        uint32_t err_code;
        uint32_t args[4];
        int profile;
    } job;
    uint32_t next_job_id;
    struct { uint32_t id, state, step, err_code; } history[4]; /* finished jobs, newest first */
    uint32_t prbs_errs[4];
    uint32_t req[512];  /* KC705_MBOX_REQ_BUF_COUNT */
    uint32_t resp[508]; /* KC705_MBOX_RESP_BUF_COUNT */
} kc705_rpc_server_t;

void kc705_rpc_init(kc705_rpc_server_t *s, kc705_bus_t bus, const kc705_radio_ops_t *ops, void *radio);

/* Service one doorbell if pending, otherwise advance a running job by one step. Returns 1 if work was done. */
int kc705_rpc_poll(kc705_rpc_server_t *s);

/* Serve one pending doorbell without advancing any job. The radio backend calls this (through main.c)
 * while a long step waits, so JOB_STATUS / STATUS keep answering; everything else answers BUSY then.
 * Returns 1 if a request was served. */
int kc705_rpc_service(kc705_rpc_server_t *s);

/* Advance and publish SYS.FW_HEARTBEAT now (main.c calls it from inside long Talise calls, where the
 * normal every-1024-polls update would stall). */
void kc705_rpc_heartbeat(kc705_rpc_server_t *s);

/* Run a request directly (used by poll and by unit tests). req/resp are word arrays as in the mailbox. */
void kc705_rpc_handle(kc705_rpc_server_t *s, const uint32_t *req, uint32_t req_words, uint32_t *resp, uint32_t *resp_words);

#ifdef __cplusplus
}
#endif

#endif
