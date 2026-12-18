/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding stage40 read-only census board archive entry adapter.
 * No libc, no IOKit, no direct MMIO and no stage31/stage32 reference. */
#include "yudi_stage40_board_archive.h"

#if defined(__APPLE__)
#define YUDI_STAGE40_WEAK_IMPORT __attribute__((weak_import))
#elif defined(__GNUC__) || defined(__clang__)
#define YUDI_STAGE40_WEAK_IMPORT __attribute__((weak))
#else
#define YUDI_STAGE40_WEAK_IMPORT
#endif

/* XNU glue provider. Absent in host/standalone probes, where the entry must
 * fail closed with ERR_UNSUPPORTED and perform no MMIO. */
extern int yudi_stage40_xnu_platform_backend(
    const YudiStage40BoardBackend **out) YUDI_STAGE40_WEAK_IMPORT;

typedef enum {
    BOARD_PHASE_IDLE = 0,
    BOARD_PHASE_ENTRY_BUSY = 1,
    BOARD_PHASE_ACQUIRING = 2,
    BOARD_PHASE_RUNNING = 3,
    BOARD_PHASE_DISABLED = 4,
    BOARD_PHASE_DONE = 5,
    BOARD_PHASE_RETAINED = 6
} BoardPhase;

typedef struct {
    unsigned phase;
} BoardState;

static BoardState g_board_state;
static unsigned g_board_has_backend;
static YudiStage40BoardBackend g_board_backend;

static void board_zero(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void board_copy(void *destination, const void *source, size_t bytes)
{
    unsigned char *d = (unsigned char *)destination;
    const unsigned char *s = (const unsigned char *)source;

    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

static int backend_valid(const YudiStage40BoardBackend *backend)
{
    if (!backend) return 0;
    if (backend->struct_version != YUDI_STAGE40_BOARD_BACKEND_VERSION ||
        backend->struct_size != (uint32_t)sizeof(*backend))
        return 0;
    return backend->boot_arg_enabled && backend->platform_acquire &&
           backend->platform_release && backend->census_run;
}

/* Resolve the backend once. Host tests install through the test seam;
 * production resolves the XNU glue weak provider on first entry. No provider
 * resolution failure changes the one-shot state, so a later explicit host
 * registration can still be observed in order tests. */
static int board_get_backend(const YudiStage40BoardBackend **out)
{
    if (!out) return YUDI_STAGE40_BOARD_ERR_BACKEND;
    if (!g_board_has_backend) {
        const YudiStage40BoardBackend *provided = NULL;
        if (!yudi_stage40_xnu_platform_backend) {
            return YUDI_STAGE40_BOARD_ERR_UNSUPPORTED;
        }
        if (yudi_stage40_xnu_platform_backend(&provided) != 0 || !provided)
            return YUDI_STAGE40_BOARD_ERR_BACKEND;
        if (!backend_valid(provided))
            return YUDI_STAGE40_BOARD_ERR_BACKEND;
        board_copy(&g_board_backend, provided, sizeof(g_board_backend));
        g_board_has_backend = 1u;
    }
    if (!backend_valid(&g_board_backend))
        return YUDI_STAGE40_BOARD_ERR_BACKEND;
    *out = &g_board_backend;
    return YUDI_STAGE40_BOARD_OK;
}

YUDI_STAGE40_BOARD_ABI int yudi_stage40_xnu_census(void)
{
    const YudiStage40BoardBackend *backend = NULL;
    YudiStage40Geometry geometry;
    YudiStage40PlatformMap map;
    YudiStage40Mmio mmio;
    YudiStage40ReadOps read_ops;
    int rc;

    rc = board_get_backend(&backend);
    if (rc != YUDI_STAGE40_BOARD_OK) return rc;

    if (g_board_state.phase == BOARD_PHASE_IDLE) {
        g_board_state.phase = BOARD_PHASE_ENTRY_BUSY;
        if (backend->boot_arg_enabled(backend->cookie) != 1) {
            g_board_state.phase = BOARD_PHASE_DISABLED;
            return YUDI_STAGE40_BOARD_ERR_DISABLED;
        }
        g_board_state.phase = BOARD_PHASE_ACQUIRING;
    } else if (g_board_state.phase == BOARD_PHASE_DISABLED) {
        return YUDI_STAGE40_BOARD_ERR_DISABLED;
    } else if (g_board_state.phase == BOARD_PHASE_DONE) {
        return YUDI_STAGE40_BOARD_ERR_REPEAT;
    } else {
        return YUDI_STAGE40_BOARD_ERR_RETAINED;
    }

    board_zero(&geometry, sizeof(geometry));
    board_zero(&map, sizeof(map));
    board_zero(&mmio, sizeof(mmio));
    board_zero(&read_ops, sizeof(read_ops));

    if (backend->platform_acquire(backend->cookie, &geometry, &map) != 0) {
        g_board_state.phase = BOARD_PHASE_RETAINED;
        backend->platform_release(backend->cookie);
        return YUDI_STAGE40_BOARD_ERR_BACKEND;
    }
    if (yudi_stage40_geometry_validate(&geometry) != YUDI_STAGE40_OK) {
        g_board_state.phase = BOARD_PHASE_RETAINED;
        backend->platform_release(backend->cookie);
        return YUDI_STAGE40_BOARD_ERR_GEOMETRY;
    }
    rc = yudi_stage40_mmio_open(&mmio, &geometry, &map);
    if (rc != YUDI_STAGE40_OK) {
        g_board_state.phase = BOARD_PHASE_RETAINED;
        backend->platform_release(backend->cookie);
        return rc == YUDI_STAGE40_ERR_GEOMETRY
            ? YUDI_STAGE40_BOARD_ERR_GEOMETRY
            : YUDI_STAGE40_BOARD_ERR_MMIO;
    }
    rc = yudi_stage40_mmio_read_ops(&mmio, &read_ops);
    if (rc != YUDI_STAGE40_OK) {
        yudi_stage40_mmio_close(&mmio);
        g_board_state.phase = BOARD_PHASE_RETAINED;
        backend->platform_release(backend->cookie);
        return YUDI_STAGE40_BOARD_ERR_MMIO;
    }

    g_board_state.phase = BOARD_PHASE_RUNNING;
    rc = backend->census_run(backend->cookie, &geometry, &read_ops);
    yudi_stage40_mmio_close(&mmio);
    if (rc != 0) {
        g_board_state.phase = BOARD_PHASE_RETAINED;
        backend->platform_release(backend->cookie);
        return YUDI_STAGE40_BOARD_ERR_CENSUS;
    }
    g_board_state.phase = BOARD_PHASE_DONE;
    backend->platform_release(backend->cookie);
    return YUDI_STAGE40_BOARD_OK;
}

#if defined(YUDI_STAGE40_BOARD_HOST_TEST)
int yudi_stage40_board_test_register(const YudiStage40BoardBackend *backend)
{
    if (!backend_valid(backend)) return YUDI_STAGE40_BOARD_ERR_BACKEND;
    if (g_board_has_backend || g_board_state.phase != BOARD_PHASE_IDLE)
        return YUDI_STAGE40_BOARD_ERR_ORDER;
    board_zero(&g_board_backend, sizeof(g_board_backend));
    board_copy(&g_board_backend, backend, sizeof(g_board_backend));
    g_board_has_backend = 1u;
    return YUDI_STAGE40_BOARD_OK;
}

void yudi_stage40_board_test_reset(void)
{
    board_zero(&g_board_state, sizeof(g_board_state));
    board_zero(&g_board_backend, sizeof(g_board_backend));
    g_board_has_backend = 0u;
}
#endif
