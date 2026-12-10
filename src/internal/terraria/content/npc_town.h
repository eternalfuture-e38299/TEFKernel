#ifndef TEFKERNEL_NPC_TOWN_H
#define TEFKERNEL_NPC_TOWN_H

#include "terraria/content/npc_manager.h"

void npc_town_init(void);
void npc_town_resize_candidates(int vanilla_count, int total);
void npc_town_sync_attack_sets(int total);
bool npc_town_attack_stats(terraria_npc_handle_t *npc,
                            terraria_npc_town_attack_t *out);
void npc_town_destroy(void);
void npc_town_forget(terraria_npc_handle_t *npc);
void npc_town_apply_defaults(terraria_npc_handle_t *npc, patch_handle_t instance);

#endif
