#include "audio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <string.h>

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static Relay relay;
static uint8_t allowed[SIDES][6];
static uint32_t work;

uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

void audio_begin(Mode mode, const uint8_t peers[2][6])
{
    portENTER_CRITICAL(&lock);
    relay_reset(&relay, mode == CALL || mode == TEST_PATH);
#ifdef CONFIG_INTERCOM_PROBE
    relay.test_path = mode == TEST_PATH;
#endif
    memcpy(allowed, peers, sizeof allowed);
    work = 0;
    portEXIT_CRITICAL(&lock);
}

void audio_stop(void)
{
    portENTER_CRITICAL(&lock);
    relay_close(&relay, 0);
    relay_close(&relay, 1);
    memset(allowed, 0, sizeof allowed);
    portEXIT_CRITICAL(&lock);
}

bool audio_open(int side, uint16_t handle, uint32_t now)
{
    portENTER_CRITICAL(&lock);
    bool ok = relay_open(&relay, side, handle, now);
    portEXIT_CRITICAL(&lock);
    return ok;
}

void audio_snapshot(Snapshot *snap)
{
    portENTER_CRITICAL(&lock);
    relay_tick(&relay, clock_ms());
    snap->live = relay.live;
#ifdef CONFIG_INTERCOM_PROBE
    snap->mismatch = relay.mismatch;
#else
    snap->mismatch = false;
#endif
    snap->epoch = relay.epoch;
    snap->work_us = work;
    for (int i = 0; i < SIDES; i++) {
        Stream *s = &relay.side[i];
        snap->c[i] = s->c;
        if (!s->up) snap->c[i].role = -1;
        snap->handle[i] = s->up ? s->handle : NO_HANDLE;
        snap->queued[i] = s->used;
        snap->ready[i] = s->up && s->good && s->ack;
    }
    portEXIT_CRITICAL(&lock);
}

// These four hooks are called on the SDK's BTU path. No queueing, I/O or allocation here.
int ic_packet(const uint8_t *addr, uint16_t handle, int role, unsigned rx, unsigned tx,
              const uint8_t *data, unsigned n, int bad, uint8_t *out)
{
    int64_t start = esp_timer_get_time();
    int result = 0;
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < SIDES; i++) {
        if (!memcmp(addr, allowed[i], 6)) {
            result = relay_packet(&relay, i, handle, role, rx == tx ? rx : 0,
                                  data, n, bad, clock_ms(), out);
            break;
        }
    }
    work += (uint32_t)(esp_timer_get_time() - start);
    portEXIT_CRITICAL(&lock);
    return result;
}

void ic_sent(uint16_t handle, int accepted)
{
    portENTER_CRITICAL(&lock);
    relay_sent(&relay, handle, accepted);
    portEXIT_CRITICAL(&lock);
}

void ic_completed(uint16_t handle, unsigned count)
{
    portENTER_CRITICAL(&lock);
    relay_completed(&relay, handle, count, clock_ms());
    portEXIT_CRITICAL(&lock);
}

void ic_lost(const uint8_t *addr)
{
    portENTER_CRITICAL(&lock);
    for (int i = 0; i < SIDES; i++)
        if (!memcmp(addr, allowed[i], 6)) relay_close(&relay, i);
    portEXIT_CRITICAL(&lock);
}
