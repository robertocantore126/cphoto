/* Persistent user Custom Profiles for ADJ_PHOTO_LOOK (L0).
 * Captures all 8 Edit sections (Light, Color, Effects, Detail, Optics, Lens Blur,
 * Channel Mixer, Calibration) and persists across sessions. */
#ifndef PC_ADJUST_LOOK_PROFILES_H
#define PC_ADJUST_LOOK_PROFILES_H

#include "adjust.h"

#define LOOK_CUSTOM_MAX 64

void adj_look_custom_set_path(const char *path);
int adj_look_custom_count(void);
const char *adj_look_custom_name(int idx);
int adj_look_custom_save(const char *name, const Adjust *a);
bool adj_look_custom_rename(int idx, const char *new_name);
bool adj_look_custom_delete(int idx);
bool adj_look_custom_apply(Adjust *dst, int idx);

#endif
