#pragma once
#include <stdbool.h>
#include <stdint.h>

enum gateway_event {
    GW_READY, GW_FOUND, GW_SCANNED, GW_LINK, GW_LOST, GW_AUDIO, GW_STOPPED,
    GW_ERROR, GW_REMOVED, GW_REMOVE_FAILED,
};
typedef struct {
    enum gateway_event event;
    int side;
    uint8_t address[6];
    char name[23];
} gateway_notice_t;
typedef void (*gateway_notify_t)(const gateway_notice_t *notice);

bool gateway_start(gateway_notify_t notify);
void gateway_stop(void);
void gateway_command(const char *line);
void gateway_status(void);
enum link_state { IDLE, HFP, AUDIO };
enum link_state gateway_state(int side);
