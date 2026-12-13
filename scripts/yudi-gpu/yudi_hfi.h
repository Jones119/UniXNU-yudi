#ifndef YUDI_HFI_H
#define YUDI_HFI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* gen7 HFI queue table layout from yudi-t-oss adreno_hfi.h. The table always
 * reserves 17 headers (3 default plus 14 dispatch), even though only the CMD,
 * MSG and DBG queues are initialized. */
enum {
    YUDI_HFI_QUEUE_COUNT = 3,
    YUDI_HFI_QUEUE_HDR_MAX = 17,
    YUDI_HFI_QUEUE_SIZE = 4096,
    YUDI_HFI_QUEUE_HDR_DWORDS = 12,
    YUDI_HFI_TABLE_DWORDS = 210,
    YUDI_HFI_TABLE_BYTES = YUDI_HFI_TABLE_DWORDS * 4,
    YUDI_HFI_QUEUE0_OFFSET = 848,
    YUDI_HFI_MEM_BYTES = YUDI_HFI_QUEUE0_OFFSET +
                         YUDI_HFI_QUEUE_COUNT * YUDI_HFI_QUEUE_SIZE
};

typedef struct {
    uint32_t status;
    uint32_t start_addr;
    uint32_t type;
    uint32_t queue_size;
    uint32_t msg_size;
    uint32_t unused0;
    uint32_t unused1;
    uint32_t unused2;
    uint32_t unused3;
    uint32_t unused4;
    uint32_t read_index;
    uint32_t write_index;
} YudiHfiQueueHeader;

typedef struct {
    uint32_t version;
    uint32_t size;
    uint32_t qhdr0_offset;
    uint32_t qhdr_size;
    uint32_t num_q;
    uint32_t num_active_q;
    YudiHfiQueueHeader qhdr[YUDI_HFI_QUEUE_HDR_MAX];
} YudiHfiTable;

typedef struct {
    unsigned id;
    unsigned size_bytes;
    unsigned type;
    unsigned sequence;
} YudiHfiMessage;

/* Build the stock CMD/MSG/DBG table in caller-owned memory. table_iova is the
 * GMU VA of the table; queue start addresses are derived from it. */
int yudi_hfi_table_init(YudiHfiTable *table, uint32_t table_iova);

/* Validate every initialized field of the three default queues. */
int yudi_hfi_table_validate(const YudiHfiTable *table, uint32_t table_iova);

uint32_t yudi_hfi_queue_start(uint32_t table_iova, unsigned index);

/* Encode a message header: id bits 0-7, dword size bits 8-15, type bits
 * 16-19 and sequence bits 20-31. The 8-bit dword count limits a message to
 * 255 dwords (1020 bytes); size_bytes must be a non-zero multiple of 4. */
int yudi_hfi_msg_header(unsigned id, unsigned size_bytes, unsigned type,
                        unsigned sequence, uint32_t *header);

int yudi_hfi_msg_parse(uint32_t header, YudiHfiMessage *out);

/* A response matches when its id and sequence equal the request and its type
 * is the expected ACK (V2=1, V1=2). */
int yudi_hfi_ack_matches(uint32_t request, uint32_t response, unsigned ack_type);

enum {
    YUDI_HFI_GEN7_ACK_OK = 0,
    YUDI_HFI_GEN7_ACK_INVALID = -1,
    YUDI_HFI_GEN7_ACK_TRUNCATED = -2,
    YUDI_HFI_GEN7_ACK_NOT_ACK = -3,
    YUDI_HFI_GEN7_ACK_BAD_HEADER = -4,
    YUDI_HFI_GEN7_ACK_SEQ_MISMATCH = -5,
    YUDI_HFI_GEN7_ACK_REQUEST_MISMATCH = -6
};

typedef struct {
    uint32_t response_header;
    uint32_t request_header;
    uint32_t result;
    uint32_t gmu_status;
    unsigned response_dwords;
    unsigned has_gmu_status;
} YudiHfiGen7Ack;

/* gen7 generic ACK: ack[0] is the outer ACK, ack[1] echoes the complete
 * request header and ack[2] is the request result. HFI API > 4 appends a
 * GMU status in ack[3]. This validates one already-read message; it performs
 * no queue access, MMIO, polling or command submission. */
int yudi_hfi_gen7_ack_parse(const uint32_t *ack, unsigned dwords,
                            uint32_t request, YudiHfiGen7Ack *out);

/* GET_VALUE reply layout from yudi-t-oss 202c7eaa drivers/gpu/msm/
 * adreno_hfi.h:553-570: hfi_get_value_cmd is hdr/type/subtype and the F2H
 * reply is hdr/req_hdr/data[16]. There is no separate result or GMU status:
 * data[0] is the property value (gen7_hwsched_hfi_get_value(), lines
 * 1299-1302, returns pending_ack.results[2], or 0 when it is UINT_MAX).
 *
 * Length: gen7_receive_ack_cmd() (adreno_gen7_hfi.c:233-235) copies exactly
 * the outer header's size and enforces no fixed 18-dword or per-property
 * length. Thus 1..16 data dwords are accepted by this parser; zero data is
 * rejected because results[2] would be outside the received property value.
 * The fixed structure's data[16] is the maximum, not a required wire length.
 * The request's type/subtype are not echoed, so property identity is
 * established by the caller keeping one outstanding request; req_hdr must
 * match the complete request header exactly. */
enum {
    YUDI_HFI_GET_VALUE_MAX_DWORDS = 16,
    YUDI_HFI_GET_VALUE_OK = 0,
    YUDI_HFI_GET_VALUE_INVALID = -1,
    YUDI_HFI_GET_VALUE_TRUNCATED = -2,
    YUDI_HFI_GET_VALUE_NOT_ACK = -3,
    YUDI_HFI_GET_VALUE_BAD_HEADER = -4,
    YUDI_HFI_GET_VALUE_SEQ_MISMATCH = -5,
    YUDI_HFI_GET_VALUE_REQUEST_MISMATCH = -6,
    YUDI_HFI_GET_VALUE_UNSUPPORTED = -7,
    YUDI_HFI_GET_VALUE_EXTRA = -8,
    YUDI_HFI_GET_VALUE_NO_SPACE = -9
};

typedef struct {
    uint32_t response_header;
    uint32_t request_header;
    uint32_t value;
    unsigned payload_dwords;
    unsigned has_value;
} YudiHfiGetValueReply;

/* Validate one already-read GET_VALUE reply and copy its 1..16 data words.
 * dwords is the number of valid words at reply; the outer size field must
 * describe exactly 2 + payload_dwords. Zero payload is BAD_HEADER. Malformed
 * framing, truncation, mismatch, unsupported size and caller-capacity errors
 * are distinct from GMU execution results. payload must have capacity_dwords
 * and capacity must be at least the declared payload length. On any error
 * neither payload nor out is modified. Performs no queue access, MMIO or
 * polling. */
int yudi_hfi_get_value_reply_parse(const uint32_t *reply, unsigned dwords,
                                   uint32_t request, uint32_t *payload,
                                   unsigned capacity_dwords,
                                   YudiHfiGetValueReply *out);

enum {
    YUDI_HFI_GMU_SUCCESS = 0,
    YUDI_HFI_GMU_ERROR_FATAL = 1,
    YUDI_HFI_GMU_ERROR_MEM_FAIL = 2,
    YUDI_HFI_GMU_ERROR_INVAL_PARAM = 3,
    YUDI_HFI_GMU_ERROR_NULL_PTR = 4,
    YUDI_HFI_GMU_ERROR_OUT_OF_BOUNDS = 5,
    YUDI_HFI_GMU_ERROR_TIMEOUT = 6,
    YUDI_HFI_GMU_ERROR_NOT_SUPPORTED = 7,
    YUDI_HFI_GMU_ERROR_NO_ENTRY = 8
};

enum {
    YUDI_HFI_RING_OK = 0,
    YUDI_HFI_RING_INVALID = -1,
    YUDI_HFI_RING_EMPTY = -2,
    YUDI_HFI_RING_FULL = -3,
    YUDI_HFI_RING_TOO_BIG = -4
};

/* HFI message types from the pinned yudi-t-oss adreno_hfi.h. */
enum {
    YUDI_HFI_MSG_TYPE_CMD = 0,
    YUDI_HFI_MSG_TYPE_ACK = 1,
    YUDI_HFI_MSG_TYPE_V1_POST = 1,
    YUDI_HFI_MSG_TYPE_V1_ACK = 2
};

/* H2F/F2H command IDs.  FEATURE_CTRL, SET_VALUE and CORE_FW_START are also
 * confirmed in the unstripped msm_kgsl.ko (headers 0x40b, 0x40d and 0x20e). */
enum {
    YUDI_HFI_MSG_INIT = 0,
    YUDI_HFI_MSG_FW_VER = 1,
    YUDI_HFI_MSG_LM_CFG = 2,
    YUDI_HFI_MSG_BW_VOTE_TBL = 3,
    YUDI_HFI_MSG_PERF_TBL = 4,
    YUDI_HFI_MSG_TEST = 5,
    YUDI_HFI_MSG_ACD_TBL = 7,
    YUDI_HFI_MSG_START = 10,
    YUDI_HFI_MSG_FEATURE_CTRL = 11,
    YUDI_HFI_MSG_GET_VALUE = 12,
    YUDI_HFI_MSG_SET_VALUE = 13,
    YUDI_HFI_MSG_CORE_FW_START = 14,
    YUDI_HFI_MSG_MEM_ALLOC = 20,
    YUDI_HFI_MSG_GX_BW_PERF_VOTE = 30,
    YUDI_HFI_MSG_FW_HALT = 32,
    YUDI_HFI_MSG_PREPARE_SLUMBER = 33,
    YUDI_HFI_MSG_ERR = 100,
    YUDI_HFI_MSG_DEBUG = 101,
    YUDI_HFI_MSG_LOG_BLOCK = 102,
    YUDI_HFI_MSG_CNTR_REGISTER = 110,
    YUDI_HFI_MSG_CNTR_RELEASE = 111,
    YUDI_HFI_MSG_ACK = 126,
    YUDI_HFI_MSG_CONTEXT_BAD = 150,
    YUDI_HFI_MSG_ISSUE_SYNCOBJ = 152
};

enum {
    YUDI_HFI_FEATURE_LM = 7,
    YUDI_HFI_FEATURE_IFPC = 9,
    YUDI_HFI_FEATURE_BCL = 11,
    YUDI_HFI_FEATURE_ACD = 12
};

enum {
    YUDI_HFI_VALUE_LOG_EVENT_ON = 112
};

/* Fixed-size payloads from adreno_hfi.h: ACD 5 + 2*16 dwords, DCVS
 * 3 + 16*3 + 4*2 dwords, BW 6 + 6 + 2*6 + 8 + 16*8 dwords. */
enum {
    YUDI_HFI_ACD_LEVELS = 16,
    YUDI_HFI_ACD_DWORDS = 5 + 2 * YUDI_HFI_ACD_LEVELS,
    YUDI_HFI_DCVS_DWORDS = 3 + 16 * 3 + 4 * 2,
    YUDI_HFI_BW_DWORDS = 6 + 6 + 2 * 6 + 8 + 16 * 8
};

/* Build the boot-time commands that precede CORE_FW_START.  dwords is the
 * caller's buffer size in dwords.  The sequence number stays zero here; the
 * ring writer may replace it when a request needs a matching ACK. */
int yudi_hfi_cmd_feature_ctrl(uint32_t *msg, unsigned dwords,
                              unsigned feature, unsigned enable,
                              unsigned data);
int yudi_hfi_cmd_core_fw_start(uint32_t *msg, unsigned dwords);
int yudi_hfi_cmd_set_value(uint32_t *msg, unsigned dwords, unsigned type,
                           unsigned subtype, unsigned data);
int yudi_hfi_cmd_get_value(uint32_t *msg, unsigned dwords, unsigned type,
                           unsigned subtype);


#define YUDI_HFI_RING_PAD 0xfafafafau

/* Stock gen7 queue semantics: dwords includes the message header; writes are
 * padded to 4-dword alignment with 0xfafafafa and one slot is always left
 * free; reads consume only the encoded size and then align to 4 dwords. The
 * caller supplies the queue backing store; the index update is ordered after
 * the payload access with a release fence. */
int yudi_hfi_ring_write(YudiHfiQueueHeader *hdr, uint32_t *queue,
                        const uint32_t *msg, unsigned dwords);
int yudi_hfi_ring_read(YudiHfiQueueHeader *hdr, const uint32_t *queue,
                       uint32_t *out, unsigned max_dwords,
                       unsigned *out_dwords);

#ifdef __cplusplus
}
#endif
#endif
