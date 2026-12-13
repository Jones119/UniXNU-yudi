/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* JSON-lines fixture adapter for the non-sendable offline voter model.
 * Input is test-only topology/request data on stdin; output is observational
 * JSON for the Python oracle. No device, MMIO, RPMh or transport is used. */
#include "yudi_voter_model.h"
#include "yudi_provider_ledger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE (1u << 20)

static void fail(const char *message)
{
    fprintf(stderr, "fixture: %s\n", message);
    exit(2);
}

static char *read_line(void)
{
    char *line = malloc(MAX_LINE);
    size_t used = 0;
    if (!line) fail("malloc line");
    while (fgets(line + used, (int)(MAX_LINE - used), stdin)) {
        used += strlen(line + used);
        if (used && line[used - 1] == '\n') return line;
        if (used + 1 >= MAX_LINE) fail("input line too long");
    }
    free(line);
    return NULL;
}

static const char *field(const char *json, const char *name)
{
    char pattern[96];
    snprintf(pattern, sizeof(pattern), "\"%s\"", name);
    const char *p = strstr(json, pattern);
    if (!p) return NULL;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return NULL;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

static uint64_t number(const char *json, const char *name)
{
    const char *p = field(json, name);
    char *end = NULL;
    unsigned long long value;
    if (!p) fail("missing numeric field");
    value = strtoull(p, &end, 0);
    if (end == p) fail("invalid numeric field");
    return (uint64_t)value;
}

static void string(const char *json, const char *name, char *out, size_t cap)
{
    const char *p = field(json, name);
    const char *end;
    size_t length;
    if (!p || *p != '"') fail("missing string field");
    ++p;
    end = strchr(p, '"');
    if (!end) fail("unterminated string");
    length = (size_t)(end - p);
    if (length >= cap) fail("string too long");
    memcpy(out, p, length);
    out[length] = 0;
}

static unsigned node_ids(const char *json, uint32_t *ids, unsigned capacity)
{
    const char *p = field(json, "node_ids");
    unsigned count = 0;
    if (!p || *p != '[') fail("missing node_ids");
    ++p;
    while (*p && *p != ']') {
        char *end = NULL;
        unsigned long value;
        while (*p == ' ' || *p == ',') ++p;
        if (*p == ']') break;
        value = strtoul(p, &end, 0);
        if (end == p || count >= capacity) fail("invalid node_ids");
        ids[count++] = (uint32_t)value;
        p = end;
    }
    return count;
}

int main(int argc, char **argv)
{
    YudiVmModel *model = calloc(1, sizeof(*model));
    YudiProviderLedger *ledger = NULL;
    char *line;
    int provider = argc == 2 && !strcmp(argv[1], "provider");
    if (!model) fail("calloc model");
    if (provider) {
        ledger = calloc(1, sizeof(*ledger));
        if (!ledger || yudi_pl_init(ledger) != 0) fail("provider init");
    }
    if (yudi_vm_init(model) != 0) fail("init");

    while ((line = read_line()) != NULL) {
        static char names[YUDI_VM_MAX_BCMS][64];
        static unsigned name_count;
        char op[32];
        string(line, "op", op, sizeof(op));
        if (!strcmp(op, "node")) {
            if (provider) {
                if (yudi_pl_add_node(ledger, (uint32_t)number(line, "node_id"),
                                     (uint32_t)number(line, "channels"),
                                     (uint32_t)number(line, "buswidth"),
                                     YUDI_PL_FLOOR_EXPLICIT_ZERO) != 0)
                    fail("provider add_node");
            }
            if (yudi_vm_add_node(model, (uint32_t)number(line, "node_id"),
                                 (uint32_t)number(line, "channels"),
                                 (uint32_t)number(line, "buswidth"),
                                 number(line, "init_avg"),
                                 number(line, "init_peak")) != 0)
                fail("add_node");
        } else if (!strcmp(op, "bcm")) {
            uint32_t ids[YUDI_VM_MAX_NODES_PER_BCM];
            char name[64];
            unsigned count = node_ids(line, ids, YUDI_VM_MAX_NODES_PER_BCM);
            string(line, "name", name, sizeof(name));
            if (name_count >= YUDI_VM_MAX_BCMS) fail("name capacity");
            snprintf(names[name_count], sizeof(names[name_count]), "%s", name);
            if (provider && yudi_pl_add_bcm_scaled(
                    ledger, names[name_count], (uint32_t)number(line, "address"),
                    (uint32_t)number(line, "unit"),
                    (uint32_t)number(line, "width"),
                    (uint32_t)number(line, "vcd"),
                    (uint32_t)number(line, "vote_scale"),
                    (uint32_t)number(line, "enable_mask"),
                    (uint32_t)number(line, "perf_mode_mask"),
                    (int)number(line, "keepalive"),
                    (int)number(line, "keepalive_early"), ids, count) != 0)
                fail("provider add_bcm");
            if (yudi_vm_add_bcm_scaled(
                    model, names[name_count], (uint32_t)number(line, "address"),
                    (uint32_t)number(line, "unit"),
                    (uint32_t)number(line, "width"),
                    (uint32_t)number(line, "vcd"),
                    (uint32_t)number(line, "vote_scale"),
                    (uint32_t)number(line, "enable_mask"),
                    (uint32_t)number(line, "perf_mode_mask"),
                    (int)number(line, "keepalive"),
                    (int)number(line, "keepalive_early"),
                    ids, count) != 0)
                fail("add_bcm");
            ++name_count;
        } else if (!strcmp(op, "request")) {
            if (yudi_vm_request(model, (uint32_t)number(line, "client_id"),
                                (uint32_t)number(line, "node_id"),
                                (uint32_t)number(line, "generation"),
                                (uint32_t)number(line, "tag"),
                                (uint32_t)number(line, "avg_kbps"),
                                (uint32_t)number(line, "peak_kbps")) != 0)
                fail("request");
        } else if (!strcmp(op, "sync_state")) {
            if (yudi_vm_sync_state(model) != 0) fail("sync_state");
        } else if (!strcmp(op, "touch")) {
            if (yudi_vm_touch_node(model, (uint32_t)number(line, "node_id")) != 0)
                fail("touch");
        } else if (!strcmp(op, "recompute")) {
            int rc = yudi_vm_recompute(model, (int)number(line, "init"));
            if (rc != 0) {
                printf("{\"recompute_rc\":%d}\n", rc);
                fflush(stdout);
                free(line);
                continue;
            }
        } else if (!strcmp(op, "dump")) {
            unsigned i;
            if (provider) {
                printf("{\"provider_nodes\":%u,\"provider_bcms\":%u,"
                       "\"provider_clients\":%u,\"recompute_generation\":%u,"
                       "\"synced_generation\":%u}\n",
                       ledger->num_nodes, ledger->model.num_bcms,
                       ledger->num_clients, ledger->recompute_generation,
                       ledger->synced_generation);
                fflush(stdout);
                free(line);
                continue;
            }
            printf("{\"nodes\":[");
            for (i = 0; i < model->num_nodes; ++i) {
                if (i) putchar(',');
                printf("{\"node_id\":%u,\"sum_avg\":[%llu,%llu,%llu],"
                       "\"max_peak\":[%llu,%llu,%llu],\"perf\":[%u,%u,%u]}",
                       model->nodes[i].node_id,
                       (unsigned long long)model->nodes[i].sum_avg[0],
                       (unsigned long long)model->nodes[i].sum_avg[1],
                       (unsigned long long)model->nodes[i].sum_avg[2],
                       (unsigned long long)model->nodes[i].max_peak[0],
                       (unsigned long long)model->nodes[i].max_peak[1],
                       (unsigned long long)model->nodes[i].max_peak[2],
                       model->nodes[i].perf_mode[0], model->nodes[i].perf_mode[1],
                       model->nodes[i].perf_mode[2]);
            }
            printf("],\"bcms\":[");
            for (i = 0; i < model->num_bcms; ++i) {
                if (i) putchar(',');
                printf("{\"name\":\"%s\",\"address\":%u,\"vote_x\":[%u,%u,%u],"
                       "\"vote_y\":[%u,%u,%u]}",
                       model->bcms[i].name, model->bcms[i].address,
                       model->bcms[i].vote_x[0], model->bcms[i].vote_x[1],
                       model->bcms[i].vote_x[2], model->bcms[i].vote_y[0],
                       model->bcms[i].vote_y[1], model->bcms[i].vote_y[2]);
            }
            printf("],\"recompute_count\":%llu,\"failed_generation\":%u}\n",
                   (unsigned long long)model->recompute_count,
                   model->failed_generation);
            fflush(stdout);
        } else if (!strcmp(op, "batch")) {
            YudiVmCmd cmds[YUDI_VM_MAX_BCMS];
            unsigned count = 0;
            int rc = yudi_vm_batch(model, (unsigned)number(line, "bucket"),
                                   (uint32_t)number(line, "wait_mask"),
                                   cmds, YUDI_VM_MAX_BCMS, &count);
            if (rc != 0) fail("batch");
            printf("{\"batch\":[");
            for (unsigned i = 0; i < count; ++i) {
                if (i) putchar(',');
                printf("{\"address\":%u,\"vcd\":%u,\"x\":%u,\"y\":%u,"
                       "\"valid\":%u,\"commit\":%u,\"wait\":%u,\"data\":%u}",
                       cmds[i].address, cmds[i].vcd, cmds[i].x, cmds[i].y,
                       cmds[i].valid, cmds[i].commit, cmds[i].wait, cmds[i].data);
            }
            printf("]}\n");
            fflush(stdout);
        } else {
            fail("unknown op");
        }
        free(line);
    }
    free(ledger);
    free(model);
    return 0;
}
