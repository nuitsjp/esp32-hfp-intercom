#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
typedef uint8_t esp_bd_addr_t[6];
#include "settings.h"

enum { ESP_OK, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_INVALID_SIZE, IO_ERROR,
       ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NVS_READONLY, NVS_READWRITE };
typedef struct { unsigned address, size; bool readonly; } esp_partition_t;
typedef int nvs_handle_t;
static esp_partition_t partition = {0x3e0000, 0x10000, false};
static int init_error, open_error, read_error, write_error, commit_error, opened, commits;
static Settings image;
static size_t length;
static const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label)
{
    assert(type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_DATA_NVS);
    assert(!strcmp(label, "nvs"));
    return &partition;
}
static esp_err_t nvs_flash_init_partition_ptr(const esp_partition_t *p)
{
    assert(p == &partition && !p->readonly);
    return init_error;
}
static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *h)
{
    assert(!strcmp(name, "intercom") && !opened);
    if (open_error) return open_error;
    *h = opened = mode;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t h) { assert(opened == h); opened = 0; }
static esp_err_t nvs_get_blob(nvs_handle_t h, const char *name, void *buf, size_t *size)
{
    assert(!strcmp(name, "slots") && h == NVS_READONLY && *size == sizeof image);
    *size = length;
    memcpy(buf, &image, length);
    return read_error;
}
static esp_err_t nvs_set_blob(nvs_handle_t h, const char *name, const void *data, size_t size)
{
    assert(!strcmp(name, "slots") && h == NVS_READWRITE && size == sizeof image);
    if (write_error) return write_error;
    memcpy(&image, data, size);
    length = size;
    return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h)
{
    assert(h == NVS_READWRITE);
    ++commits;
    return commit_error;
}

#include "../main/settings.c"

int main(void)
{
    Settings s;
    open_error = ESP_ERR_NVS_NOT_FOUND;
    assert(settings_load(&s) == ESP_OK && !present(s.addr[0]) && s.volume[0] == 8 && s.volume[1] == 8);
    open_error = ESP_OK;
    read_error = ESP_ERR_NVS_NOT_FOUND;
    assert(settings_load(&s) == ESP_OK && !opened && !commits);
    read_error = ESP_OK;
    s.addr[0][0] = 1; s.addr[1][0] = 2; s.pending[0] = 3;
    strcpy(s.name[0], "AB-CD.12345"); strcpy(s.name[1], "BT");
    s.volume[0] = 0; s.volume[1] = 15;
    assert(settings_save(&s) == ESP_OK && !opened && commits == 1);
    Settings loaded;
    assert(settings_load(&loaded) == ESP_OK && !memcmp(&loaded, &s, sizeof s));
    image.volume[0] = 16; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    image = s; image.name[0][NAME_LEN] = 'A'; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    image = s; image.addr[1][0] = 1; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    image = s; image.pending[0] = 1; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    image = s; image.resetting = 1; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    image = s; --length; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    ++length;
    read_error = IO_ERROR; assert(settings_load(&loaded) == IO_ERROR && !opened);
    write_error = IO_ERROR; assert(settings_save(&s) == IO_ERROR && !opened && commits == 1);
    write_error = ESP_OK; commit_error = IO_ERROR;
    assert(settings_save(&s) == IO_ERROR && !opened && commits == 2);
    open_error = IO_ERROR; assert(settings_save(&s) == IO_ERROR && settings_load(&loaded) == IO_ERROR);
    init_error = IO_ERROR; assert(settings_load(&loaded) == IO_ERROR);
    partition.address = 0x10000; assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    partition.address = 0x3e0000; partition.size = 0x20000;
    assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE);
    partition.size = 0x10000; partition.readonly = true;
    assert(settings_load(&loaded) == ESP_ERR_INVALID_SIZE && !opened && commits == 2);
    puts("PASS NVS: empty, round trip, stale/corrupt records, partition guard and I/O failures");
}
