/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Nanosic 803 input frame used by Xiaomi keyboard covers.
 *
 * The Linux nanosic_driver reads 68 bytes from the 7-bit I2C address 0x4c.
 * Byte 0 is 0x57, byte 1 is a sequence and byte 2 is one of 39/4a/5b/6c.
 * A typed report begins at byte 3: report ID, two sequence bytes, then the
 * HID report payload. C191 only classifies the first report in a frame; it
 * does not assume that a frame can never contain more than one report.
 */
#ifndef YUDI_NANOSIC_FRAME_H
#define YUDI_NANOSIC_FRAME_H

#include <stdint.h>

#define NANOSIC_I2C_ADDRESS 0x4cu
#define NANOSIC_FRAME_BYTES 68u
#define NANOSIC_KEYBOARD_BYTES 9u
#define NANOSIC_CONSUMER_BYTES 3u
#define NANOSIC_MOUSE_BYTES 8u
#define NANOSIC_TOUCHPAD_BYTES 21u

struct nanosic_report {
	uint8_t kind;
	uint8_t length;
	uint16_t sequence;
};

static inline int nanosic_report_length(uint8_t kind)
{
	switch (kind) {
	case 0x05:
		return 9;  // Report ID + modifier + reserved + six key codes.
	case 0x06:
		return 5;  // nanosic_driver_v2: ID + sequence + 16-bit consumer usage.
	case 0x02:
		return 8;
	case 0x19:
		return NANOSIC_TOUCHPAD_BYTES;
	case 0x22:
		return 16;  // Vendor/state record preceding optional input reports.
	case 0x23:
		return 32;
	default:
		return 0;
	}
}

typedef void (*nanosic_report_fn)(void *context, const uint8_t *report, uint32_t length);

/* Walk the concatenated reports after the 57 sequence marker byte. The
 * reports themselves include their HID report ID and two sequence bytes.
 * Returns the number of input reports delivered, or a negative header error.
 * Unknown/null records end the walk, matching the stock parser. */
static int nanosic_walk_reports(const uint8_t *frame, uint32_t length,
				nanosic_report_fn callback, void *context)
{
	if (!frame || length < 4 || frame[0] != 0x57 || frame[2] == 0) {
		return -1;
	}
	if (frame[2] != 0x39 && frame[2] != 0x4a &&
	    frame[2] != 0x5b && frame[2] != 0x6c) {
		return -2;
	}
	uint32_t offset = 3;
	int delivered = 0;
	while (offset < length) {
		const uint8_t kind = frame[offset];
		const int report_length = nanosic_report_length(kind);
		if (!report_length || (uint32_t)report_length > length - offset) {
			break;
		}
		if (kind == 0x05 || kind == 0x06 || kind == 0x02 || kind == 0x19) {
			if (callback) {
				callback(context, frame + offset, (uint32_t)report_length);
			}
			++delivered;
		}
		offset += (uint32_t)report_length;
	}
	return delivered;
}

/* iPadOS cover orientation and palm policy, matching the verified sheng path:
 * controller Y grows toward the hinge, and a touching contact without confidence
 * is a palm. Clear tip+in-range for palms; otherwise SmartCoverServiceFilter can
 * receive a touching palm as the last child and fail. */
static inline unsigned nanosic_touchpad_report(const uint8_t in[21], uint8_t out[21])
{
	unsigned lifted = 0;
	for (unsigned i = 0; i < 21; ++i) {
		out[i] = in[i];
	}
	for (unsigned finger = 0; finger < 3; ++finger) {
		uint8_t *slot = out + 2 + 6 * finger;
		unsigned y = (unsigned)slot[4] | ((unsigned)slot[5] << 8);
		if (y > 1799) {
			y = 1799;
		}
		y = 1799 - y;
		slot[4] = (uint8_t)y;
		slot[5] = (uint8_t)(y >> 8);
		if ((slot[0] & 1u) && !(slot[0] & 4u)) {
			slot[0] &= ~3u;
			++lifted;
		}
	}
	return lifted;
}

static inline __attribute__((unused)) int nanosic_parse_frame(const uint8_t *frame, uint32_t length,
			       struct nanosic_report *out)
{
	int report_length;
	if (!frame || !out || length < 4 || frame[0] != 0x57 || frame[2] == 0) {
		return -1;
	}
	if (frame[2] != 0x39 && frame[2] != 0x4a &&
	    frame[2] != 0x5b && frame[2] != 0x6c) {
		return -2;
	}
	report_length = nanosic_report_length(frame[3]);
	if (!report_length || length < (uint32_t)(3 + report_length)) {
		return -3;
	}
	out->kind = frame[3];
	out->length = (uint8_t)report_length;
	out->sequence = frame[1];
	return 0;
}

#endif
