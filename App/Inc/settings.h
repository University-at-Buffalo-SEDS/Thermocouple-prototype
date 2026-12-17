#pragma once
/* Settings in LaunchCore's persistent store; kept over updates. */
#include "tc_config.h"

/* Loads the stored settings, or the defaults. */
void settings_init(tc_config_t *cfg);
bool settings_save(const tc_config_t *cfg);
bool settings_storage_ok(void);
bool settings_stored(void); /* the store holds settings (not just defaults) */
