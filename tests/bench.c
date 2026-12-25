// Same application code and doubles as the menu tests. No real radio, SPI or NVS.
#define main menu_tests
#include "menu_test.c"
#undef main
#include <time.h>

static uint64_t nanos(void)
{
    struct timespec t;
    assert(timespec_get(&t, TIME_UTC) == TIME_UTC);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void result(const char *name, uint64_t start, unsigned count)
{
    double ns = (double)(nanos() - start) / count;
    printf("%-18s %9.2f ns %8.1f B %6.2f draws\n", name, ns,
           (double)lcd_bytes / count, (double)lcd_draws / count);
    lcd_bytes = lcd_draws = 0;
}

static void audio_bench(int a, int b, const char *name)
{
    Relay r = {0};
    relay_reset(&r, true);
    assert(relay_open(&r, 0, 1, 0) && relay_open(&r, 1, 2, 0));
    uint8_t in[2][FRAME] = {{1,8}, {1,8}}, out[FRAME];
    for (int i = 0; i < 2; ++i) memcpy(in[i]+2, vectors[i*16], BODY);
    enum { N = 500000 };
    uint64_t start = nanos();
    for (unsigned k = 0; k < N; ++k) {
        int i = k % 2, width = i ? b : a;
        unsigned now = k*15/4;
        for (int pos = 0; pos < FRAME; pos += width) {
            assert(relay_packet(&r, i, i+1, i, width, in[i]+pos, width, false, now, out+pos) == width);
            relay_sent(&r, i+1, true);
            relay_completed(&r, i+1, 1, now);
        }
    }
    result(name, start, N);
    assert(r.live && !memcmp(out+2, in[0]+2, BODY));
    for (int i = 0; i < 2; ++i)
        assert(r.side[i].c.relay == N/2-2 && !r.side[i].c.bad && !r.side[i].c.drop);
}

int main(void)
{
    printf("Relay %zu B, DMA %zu B, candidates %zu B, event %zu B\n",
           sizeof(Relay), sizeof pixels, sizeof candidates, sizeof(Event));
    enum { N = 100000 };
    unsigned valid = 0;
    uint64_t start = nanos();
    for (unsigned i = 0; i < 10*N; ++i) valid += valid_body(vectors[i%32]);
    result("valid_body", start, 10*N);
    assert(valid == 10*N);
    audio_bench(60, 60, "relay60/60");
    audio_bench(30, 30, "relay30/30");
    audio_bench(60, 30, "relay60/30");
    audio_bench(30, 60, "relay30/60");

    factory(2);
    settings = stored;
    known = 3;
    Event candidate = {.kind=FOUND, .addr={33}, .name="TEST HF", .value=-42};
    discovered_peer(&candidate);
    const char *names[] = {"OFF", "CONNECTING", "TALKING", "MENU", "VOLUME",
                           "SCANNING", "PICK", "PAIRING", "RESET", "ERROR"};
    for (page = OFF; page <= ERROR_PAGE; ++page) {
        render(&view, 0);
        lcd_bytes = lcd_draws = 0;
        start = nanos();
        for (int k = 0; k < N; ++k) render(&view, 0);
        assert(!lcd_draws);
        result(names[page], start, N);
    }
    page = VOLUME;
    render(&view, 0);
    lcd_bytes = lcd_draws = 0;
    start = nanos();
    for (int k = 0; k < N; ++k) {
        settings.volume[0] = 9 - k%2;
        render(&view, 0);
    }
    result("level 8/9", start, N);
    row(3, "LEVEL 08/15");
    page = TALKING;
    render(&view, 0);
    lcd_bytes = lcd_draws = 0;
    start = nanos();
    for (int k = 0; k < N; ++k) {
        action = 1 - k%2;
        render(&view, 0);
    }
    result("VOL A/B", start, N);
    row(7, "VOL A");
    start = nanos();
    for (int k = 0; k < N/10; ++k) {
        page = k%2 ? TALKING : VOLUME;
        render(&view, 0);
    }
    result("TALKING/VOLUME", start, N/10);
    row(1, "TALKING");
    page = MENU;
    render(&view, 0);
    lcd_bytes = lcd_draws = 0;
    start = nanos();
    for (int k = 0; k < N; ++k) {
        audio_snapshot(&view);
        progress(k, &view);
        render(&view, k);
    }
    result("idle control/UI", start, N);
    boot_with(2);
    call_from_menu();
    lcd_bytes = lcd_draws = 0;
    start = nanos();
    for (int k = 0; k < N; ++k) {
        packet(11, 0, 0, vectors[16]);
        packet(22, 1, 0, vectors[0]);
        tick();
        render(&view, ms);
    }
    result("call pair + UI", start, N);
    assert(view.live && !view.c[0].fail && !view.c[1].fail);
}
