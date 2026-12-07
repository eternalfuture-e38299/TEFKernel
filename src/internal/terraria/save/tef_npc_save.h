#ifndef TEF_NPC_SAVE_H
#define TEF_NPC_SAVE_H

#include "internal/terraria/save/tef_save_format.h"
#include "patchlib/type.h"

void tef_npc_save_init(patch_handle_t worldfile);
void tef_npc_save_write_seg(tef_save_wbuf_t *seg);

#endif
