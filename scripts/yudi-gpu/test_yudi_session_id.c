#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "yudi_session_id.h"

int main(void)
{
    static const char text[] = "22743C62-496D-4957-84F7-9F51A1D5B200";
    static const uint8_t expected[16] = {
        0x22,0x74,0x3c,0x62,0x49,0x6d,0x49,0x57,
        0x84,0xf7,0x9f,0x51,0xa1,0xd5,0xb2,0x00
    };
    uint8_t id[16];

    memset(id, 0xa5, sizeof(id));
    assert(yudi_session_id_parse(text, id) == YUDI_SESSION_OK);
    assert(memcmp(id, expected, 16) == 0);

    assert(yudi_session_id_parse(
        "22743c62-496d-4957-84f7-9f51a1d5b200", id) == YUDI_SESSION_OK);
    assert(yudi_session_id_parse(NULL, id) == YUDI_SESSION_ERR_INPUT);
    assert(yudi_session_id_parse(text, NULL) == YUDI_SESSION_ERR_INPUT);

    const char *bad[] = {
        "00000000-0000-0000-0000-000000000000",
        "22743C62496D495784F79F51A1D5B200",
        "22743C62-496D-4957-84F7-9F51A1D5B20",
        "22743C62-496D-4957-84F7-9F51A1D5B2000",
        "22743C62-496D-4957-84F7-9F51A1D5B20G",
        "22743C62_496D_4957_84F7_9F51A1D5B200"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        memset(id, 0xa5, sizeof(id));
        assert(yudi_session_id_parse(bad[i], id) ==
               YUDI_SESSION_ERR_FORMAT);
        for (unsigned j = 0; j < sizeof(id); ++j) assert(id[j] == 0);
    }
    puts("PASS: standalone boot UUID parser");
    return 0;
}
