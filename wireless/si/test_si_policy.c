#include "si_controller.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct mock { struct si_native_status s; unsigned adds, removes, starts, stops; };
static int snap(void *v, struct si_native_status *s) { *s = ((struct mock *)v)->s; return 1; }
static int upsert(void *v, uint32_t *id, const char *k, const char *n) {
    struct mock *m = v; (void)k; (void)n; ++m->adds;
    if (!*id) *id = 100 + m->adds;
    return SI_OK;
}
static int remove_p(void *v, uint32_t id) { (void)id; ++((struct mock *)v)->removes; return SI_OK; }
static int start_p(void *v, uint32_t id, uint32_t app) {
    struct mock *m = v; m->s.app = (int32_t)app; m->s.state = 16; m->s.device = id; ++m->starts; return SI_OK;
}
static int stop_p(void *v, uint32_t id) {
    struct mock *m = v; assert(m->s.device == id); ++m->stops;
    m->s.app = -1; m->s.state = 0; m->s.device = 0; return SI_OK;
}
static int alive_p(void *v, uint32_t pid) { (void)v; (void)pid; return 1; }
static const struct si_native_ops ops = {snap, upsert, remove_p, start_p, stop_p, alive_p, NULL};
static uint32_t seq;
static struct si_request req(unsigned op, const char *key) {
    struct si_request r; memset(&r, 0, sizeof(r));
    r.operation = (uint8_t)op; r.request_id = ++seq; r.si_epoch = 42;
    r.daemon_epoch = 1; r.link_generation = 1;
    strcpy(r.phone_key, key); strcpy(r.name, "Phone");
    return r;
}
static struct si_reply run_req(struct mock *m, struct si_request *r) {
    struct si_reply rep; unsigned slot;
    if (si_control_submit(r, &slot, &rep)) { si_control_execute(slot, m); si_control_result(slot, &rep); }
    return rep;
}

int main(void)
{
    struct mock m; memset(&m, 0, sizeof(m)); m.s.app = -1;
    si_control_init(42, &ops);
    struct si_request h = req(SI_HELLO, "bt:01"); h.si_epoch = 0;
    assert(run_req(&m, &h).result == SI_OK);

    /* 1. Refusal survives rediscovery (UPSERT), blocks ACTIVATE until explicit clear */
    struct si_request u1 = req(SI_UPSERT_PHONE, "bt:aa:bb");
    assert(run_req(&m, &u1).result == SI_OK);
    si_control_record_refusal("bt:aa:bb", 1);
    assert(si_control_is_refused("bt:aa:bb") == 1);
    struct si_request u1b = req(SI_UPSERT_PHONE, "bt:aa:bb");
    assert(run_req(&m, &u1b).result == SI_OK);
    assert(si_control_is_refused("bt:aa:bb") == 1);
    struct si_request a1 = req(SI_ACTIVATE, "bt:aa:bb");
    assert(run_req(&m, &a1).result == SI_DENIED);
    si_control_clear_refusal("bt:aa:bb");
    struct si_request a1b = req(SI_ACTIVATE, "bt:aa:bb");
    assert(run_req(&m, &a1b).result == SI_OK);

    /* Preferred phone tracks last activated phone */
    char pref[SI_PHONE_KEY_SIZE];
    assert(si_control_preferred_phone(pref) == 1 && strcmp(pref, "bt:aa:bb") == 0);

    /* 2. Disallowed USB (charging cable) must NOT preempt active wireless */
    struct si_transport_policy pol = {0, 1, 1, 0};
    si_control_set_policy(&pol);
    assert(si_control_before_connect(&m, 999, 0) == 0);
    assert(m.stops == 0);

    /* 3. Active call blocks USB preemption even when USB is allowed */
    pol.usb_allowed = 1; pol.call_active = 1;
    si_control_set_policy(&pol);
    assert(si_control_before_connect(&m, 999, 0) == 0);
    assert(m.stops == 0);

    /* 4. Two phones: second phone gets SI_BUSY while first is active */
    struct si_request u2 = req(SI_UPSERT_PHONE, "bt:cc:dd");
    assert(run_req(&m, &u2).result == SI_OK);
    struct si_request a2 = req(SI_ACTIVATE, "bt:cc:dd");
    assert(run_req(&m, &a2).result == SI_BUSY);

    /* 5. Reaping non-existent lock path returns 0 cleanly */
    assert(si_control_reap_orphan_dio("/tmp/nonexistent_dio_lock_xyz") == 0);

    puts("test_si_policy: ALL PASS");
    return 0;
}
