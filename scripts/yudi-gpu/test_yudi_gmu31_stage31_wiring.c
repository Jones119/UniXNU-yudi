/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host behavior test for the stage31-only wiring block inserted by
 * scripts/yudi-gpu/apply-stage31-wiring.py.
 *
 * The generated stage31_block.inc is the exact text the script inserts, so
 * this test exercises the shipped block rather than a copy. Scenarios cover
 * the boot-arg negatives (absent/0/2/-1), the single attempt, retained failure
 * without retry, the weak entry-absent path and the guarantee that stage32 is
 * never reached. No device, MMIO, CM3/HFI register write or kernel build.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Declared by the test stub; mirrors the XNU PE_parse_boot_argn prototype in
 * the host compile stub (test-xnu-stubs/include/pexpert/pexpert.h). */
bool PE_parse_boot_argn(const char *name, void *out, int size);

extern int g_boot_present;
extern int g_boot_value;
extern int g_stage31_rc;
extern unsigned g_stage31_calls;
extern unsigned g_stage32_calls;

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* The block is inserted immediately before load_init_program(p); inside
 * bsd_init(), so probe() stands in for that function body. */
static void probe(void)
{
#include "stage31_block.inc"
}

static int scenario_disabled(const char *scenario)
{
    return strcmp(scenario, "absent") == 0 || strcmp(scenario, "zero") == 0 ||
           strcmp(scenario, "two") == 0 || strcmp(scenario, "negative") == 0;
}

static void configure(const char *scenario)
{
    if (strcmp(scenario, "absent") == 0)
        return;
    g_boot_present = 1;
    if (strcmp(scenario, "zero") == 0) {
        g_boot_value = 0;
        return;
    }
    if (strcmp(scenario, "two") == 0) {
        g_boot_value = 2;
        return;
    }
    if (strcmp(scenario, "negative") == 0) {
        g_boot_value = -1;
        return;
    }
    g_boot_value = 1;
    if (strcmp(scenario, "once-ok") == 0) {
        g_stage31_rc = 0;
        return;
    }
    if (strcmp(scenario, "once-fail") == 0) {
        /* Fixed archive code for GATE_ERR_ICC_NOT_READY (-23). */
        g_stage31_rc = -23;
        return;
    }
    if (strcmp(scenario, "entry-absent") == 0)
        return;
    fprintf(stderr, "unknown scenario: %s\n", scenario);
    exit(2);
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "";

    configure(scenario);
    probe();
    probe();

    /* stage32 is not part of this candidate path and must stay unreachable. */
    CHECK(g_stage32_calls == 0u);
    if (scenario_disabled(scenario) || strcmp(scenario, "entry-absent") == 0)
        CHECK(g_stage31_calls == 0u);
    else
        CHECK(g_stage31_calls == 1u);

    printf("RESULT scenario=%s stage31_calls=%u stage32_calls=%u\n",
           scenario, g_stage31_calls, g_stage32_calls);
    return 0;
}
