#include "settings.h"

#include "launchcore/persist.h"
#include "launchcore/storage.h"

#define KEY_CONFIG 0x54430001u

extern const launchcore_storage_driver_t launchcore_board_storage_driver;
static bool s_storage_ok, s_stored;

void settings_init(tc_config_t *cfg)
{
    tc_config_defaults(cfg);
    launchcore_storage_set_driver(&launchcore_board_storage_driver);
    if (launchcore_storage_init() != LAUNCHCORE_STORAGE_OK) return;
    launchcore_persist_strict_info_t info = {0};
    bool repaired;
    const launchcore_persist_status_t st = launchcore_persist_repair_interrupted_strict(&info, &repaired);
    s_storage_ok = info.health == LAUNCHCORE_PERSIST_HEALTH_HEALTHY || info.health == LAUNCHCORE_PERSIST_HEALTH_VIRGIN;
    (void)st;
    uint8_t wire[TC_CONFIG_WIRE_SIZE];
    size_t size = sizeof(wire);
    s_stored = launchcore_persist_get_strict(KEY_CONFIG, wire, &size, &info) == LAUNCHCORE_PERSIST_OK &&
               tc_config_decode(wire, size, cfg) == TC_CONFIG_OK;
}

bool settings_save(const tc_config_t *cfg)
{
    uint8_t wire[TC_CONFIG_WIRE_SIZE];
    tc_config_encode(cfg, wire);
    launchcore_persist_strict_info_t info = {0};
    launchcore_persist_status_t st = launchcore_persist_set_strict(KEY_CONFIG, wire, sizeof(wire), &info);
    if (st != LAUNCHCORE_PERSIST_OK && info.health == LAUNCHCORE_PERSIST_HEALTH_VIRGIN)
        st = launchcore_persist_provision_virgin_strict(KEY_CONFIG, wire, sizeof(wire), &info);
    s_stored = st == LAUNCHCORE_PERSIST_OK;
    return s_stored;
}

bool settings_storage_ok(void) { return s_storage_ok; }
bool settings_stored(void) { return s_stored; }
