/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_SESSION_ID_H
#define YUDI_SESSION_ID_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_SESSION_ID_BYTES = 16,
    YUDI_SESSION_OK = 0,
    YUDI_SESSION_ERR_INPUT = -1,
    YUDI_SESSION_ERR_FORMAT = -2
};

int yudi_session_id_parse(const char *text,
                          uint8_t out[YUDI_SESSION_ID_BYTES]);

#ifdef __cplusplus
}
#endif
#endif
