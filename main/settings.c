#include "settings.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"

esp_err_t settings_load(Settings *s)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    if (!p || p->address != 0x3e0000 || p->size != 0x10000 || p->readonly)
        return ESP_ERR_INVALID_SIZE;
    esp_err_t err = nvs_flash_init_partition_ptr(p);
    if (err != ESP_OK) return err; // Never erase the partition to recover from an error.

    *s = EMPTY_SETTINGS;
    nvs_handle_t h;
    err = nvs_open("intercom", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t size = sizeof *s;
    Settings saved;
    err = nvs_get_blob(h, "slots", &saved, &size);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    if (size != sizeof saved || saved.resetting > 1 ||
        (present(saved.addr[0]) && same(saved.addr[0], saved.addr[1])))
        return ESP_ERR_INVALID_SIZE;
    for (int i = 0; i < 2; ++i) {
        if (saved.name[i][NAME_LEN] || saved.volume[i] > MAX_VOLUME ||
            (present(saved.addr[i]) && (!saved.name[i][0] || saved.resetting ||
                                        same(saved.addr[i], saved.pending))))
            return ESP_ERR_INVALID_SIZE;
    }
    *s = saved;
    return ESP_OK;
}

esp_err_t settings_save(const Settings *s)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("intercom", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "slots", s, sizeof *s);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
