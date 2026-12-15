/* Switchable subsystem log domains (CPHOTO_LOG, CPHOTO_LOG_FILE) and config dump.
 * L0 (no platform headers). Off cost is one global load and branch. */
#ifndef PC_LOG_H
#define PC_LOG_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

typedef enum {
	PC_LOG_TILES      = 1u << 0,
	PC_LOG_CACHE      = 1u << 1,
	PC_LOG_SPILL      = 1u << 2,
	PC_LOG_PROJECTION = 1u << 3,
	PC_LOG_GPU        = 1u << 4,
	PC_LOG_GRAPH      = 1u << 5,
	PC_LOG_PCC        = 1u << 6,
	PC_LOG_HISTORY    = 1u << 7,
	PC_LOG_PAINT      = 1u << 8,
	PC_LOG_SELECT     = 1u << 9,
	PC_LOG_FILTER     = 1u << 10,
	PC_LOG_BENCH      = 1u << 11,
	PC_LOG_LEAKS      = 1u << 12,
	PC_LOG_ALL        = 0x1FFFu
} PcLogDomain;

extern uint32_t g_pc_log_flags;

void pc_log_init(void);
uint32_t pc_log_parse(const char *spec);
void pc_log_write(uint32_t domain, const char *func, int line, const char *fmt, ...);
void pc_log_dump_config(FILE *out);
void pc_log_write_provenance_json(FILE *out);
void pc_log_write_digest(FILE *out, const double *frame_ms, int nframes);
void pc_log_print_help(FILE *out);

#define PC_LOG(dom, ...) do { \
	if (g_pc_log_flags & (uint32_t)(dom)) \
		pc_log_write((uint32_t)(dom), __func__, __LINE__, __VA_ARGS__); \
} while (0)

#endif
