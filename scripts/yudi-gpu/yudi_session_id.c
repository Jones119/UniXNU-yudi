/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_session_id.h"

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int yudi_session_id_parse(const char *text,
                          uint8_t out[YUDI_SESSION_ID_BYTES])
{
    static const unsigned hyphen[4] = {8, 13, 18, 23};
    unsigned byte = 0;
    if (!text || !out) return YUDI_SESSION_ERR_INPUT;
    for (unsigned i = 0; i < YUDI_SESSION_ID_BYTES; ++i) out[i] = 0;
    for (unsigned i = 0; i < 36; ++i) {
        for (unsigned h = 0; h < 4; ++h) {
            if (i == hyphen[h]) {
                if (text[i] != '-') goto invalid_format;
                goto next_character;
            }
        }
        {
            int high, low;
            if (!text[i] || !text[i + 1]) goto invalid_format;
            high = hex_nibble(text[i]);
            low = hex_nibble(text[i + 1]);
            if (high < 0 || low < 0) goto invalid_format;
            if (byte >= YUDI_SESSION_ID_BYTES)
                goto invalid_format;
            out[byte++] = (uint8_t)((high << 4) | low);
            ++i;
        }
next_character:
        if (!text[i]) goto invalid_format;
    }
    if (text[36] != '\0' || byte != YUDI_SESSION_ID_BYTES)
        goto invalid_format;
    for (unsigned i = 0; i < YUDI_SESSION_ID_BYTES; ++i)
        if (out[i] != 0) return YUDI_SESSION_OK;

invalid_format:
    for (unsigned i = 0; i < YUDI_SESSION_ID_BYTES; ++i) out[i] = 0;
    return YUDI_SESSION_ERR_FORMAT;
}
