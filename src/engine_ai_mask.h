/* Selection masks from the AI models' answers (engine_ai_mask.c), for engine_ai_select.c. */
#pragma once
#include "base.h"
#include "plat.h"

typedef enum { AI_KEEP_ALL, AI_KEEP_BOX, AI_KEEP_CLICK } AiKeep; /* which separate pieces stay: all but specks, those in the box, the clicked one */

/* `box` in the masks' own pixels. Per prompt, the answer that suits the box best; their sum goes to `out` (s->w x s->h). */
void ai_pick_box(const PlatSamMasks *s, const float box[4], float *out);
int ai_pick_point(const PlatSamMasks *s, int px, int py);

/* Logits (lw x lh) to coverage in `mask` (ew x eh, zeroed by the caller) inside `region`, with the
 * edge laid on the picture's own edges. box / px, py in ew x eh pixels, as `keep` needs them. */
void ai_mask_from_logits(const float *lo, int lw, int lh, const float *rgb3, int ew, int eh, Rect region,
                         AiKeep keep, Rect box, int px, int py, float *mask);

/* Without the models: what differs in colour from the box's surroundings. */
void ai_colour_object(const float *rgb3, int w, int h, int bx0, int by0, int bx1, int by1, float *out_mask);
