/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_LOG_CONFIG_H
#define YUDI_LOG_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* Module bits for yudi-log=<level>[:<hex mask>]. */
enum {
	YUDI_LOG_SPI     = 1u << 0,
	YUDI_LOG_TOUCH   = 1u << 1,
	YUDI_LOG_DISPLAY = 1u << 2,
	YUDI_LOG_VFLUSH  = 1u << 3,
	YUDI_LOG_GPU     = 1u << 4,
	YUDI_LOG_STORAGE = 1u << 5,
	YUDI_LOG_INPUT   = 1u << 6,
	YUDI_LOG_OTHER   = 1u << 7,
};

struct yudi_log_config {
	unsigned all_level;
	unsigned selected_level;
	uint32_t mask;
};

static inline void yudi_log_config_default(struct yudi_log_config *config)
{
	config->all_level = 1;
	config->selected_level = 3;
	config->mask = 0;
}

static inline bool yudi_log_enabled(const struct yudi_log_config *config,
    unsigned module, unsigned level)
{
	const unsigned active = (config->mask & module) ?
	    config->selected_level : config->all_level;
	return level <= active;
}

static inline bool yudi_log_parse_u32(const char **text, uint32_t *value)
{
	const char *p = *text;
	uint32_t result = 0;
	unsigned digits = 0;

	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		p += 2;
	}
	for (;;) {
		unsigned digit;
		if (*p >= '0' && *p <= '9') {
			digit = (unsigned)(*p - '0');
		} else if (*p >= 'a' && *p <= 'f') {
			digit = (unsigned)(*p - 'a') + 10;
		} else if (*p >= 'A' && *p <= 'F') {
			digit = (unsigned)(*p - 'A') + 10;
		} else {
			break;
		}
		if (result > (0xffffffffu - digit) / 16u) {
			return false;
		}
		result = result * 16u + digit;
		++p;
		++digits;
	}
	if (!digits) {
		return false;
	}
	*text = p;
	*value = result;
	return true;
}

/* Accept exactly "level" or "level:mask"; invalid input leaves config intact. */
static inline bool yudi_log_parse(const char *text, struct yudi_log_config *config)
{
	struct yudi_log_config parsed;
	const char *p = text;
	uint32_t value = 0;

	yudi_log_config_default(&parsed);
	if (!yudi_log_parse_u32(&p, &value) || value > 3) {
		return false;
	}
	parsed.all_level = (unsigned)value;
	if (*p == ':') {
		++p;
		if (!yudi_log_parse_u32(&p, &value)) {
			return false;
		}
		parsed.mask = value;
		parsed.selected_level = parsed.all_level;
		parsed.all_level = 1;
	} else if (*p != '\0') {
		return false;
	}
	if (*p != '\0') {
		return false;
	}
	*config = parsed;
	return true;
}

#endif
