/* Runtime environment switches, read once at start into a plain bool struct (D2).
 * Call cphoto_switches_reload() after changing an environment variable at runtime. */
#ifndef PC_SWITCHES_H
#define PC_SWITCHES_H

#include <stdbool.h>

#define PC_SWITCH_LIST(X) \
	X(CPHOTO_GPU_RESIDENT, true) \
	X(CPHOTO_LIVE_MOVE, true) \
	X(CPHOTO_LIVE_XF, true) \
	X(CPHOTO_NO_GPU_PRESENT, false) \
	X(CPHOTO_NO_SIMD, false)

typedef struct {
#define PC_SW_FIELD(name, def) bool name;
	PC_SWITCH_LIST(PC_SW_FIELD)
#undef PC_SW_FIELD
} CphotoSwitches;

extern CphotoSwitches g_pc_sw;
extern volatile long g_pc_sw_loaded;
void cphoto_switches_reload(void);

static inline const CphotoSwitches *cphoto_switches(void) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
	return &g_pc_sw;
}

/* CPHOTO_SW(CPHOTO_LIVE_XF): the switch's value. A name missing from the list does not compile. */
#define CPHOTO_SW(name) (cphoto_switches()->name)

#endif
