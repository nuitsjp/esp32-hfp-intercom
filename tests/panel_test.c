#include "display.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Exercise the same screen and button state machine as the board. Never touch NVS.
static const uint8_t a[6] = {2,0,0,0,0,1}, b[6] = {2,0,0,0,0,2}, none[6];
static enum link_state link[2];
static uint8_t slots[2][6], removed[6];
static char command[40];
static bool writable = true;
static unsigned boots, resets, writes, commands;
static panel_t p;
static uint32_t now;

enum link_state gateway_state(int side) { return link[side]; }
void gateway_command(const char *line)
{
    assert(strlen(line) < sizeof(command));
    strcpy(command, line);
    ++commands;
}
bool board_start(uint8_t saved[2][6])
{
    ++boots;
    memcpy(saved, slots, sizeof(slots));
    return true;
}
void board_reset(void) { ++resets; }
bool board_assign(int side, const uint8_t *addr)
{
    if (!writable) return false;
    memcpy(slots[side], addr ? addr : none, 6);
    ++writes;
    return true;
}
bool board_remove(const uint8_t *addr)
{
    memcpy(removed, addr, 6);
    return true;
}

static void key(enum button button) { panel_key(&p, button, ++now); }
static void event(enum gateway_event e, int side, const uint8_t *addr)
{
    gateway_notice_t n = {.event=e, .side=side};
    if (addr) memcpy(n.address, addr, 6);
    if (e == GW_LINK || e == GW_STOPPED) link[side] = HFP;
    if (e == GW_LOST) link[side] = IDLE;
    if (e == GW_AUDIO) link[side] = AUDIO;
    panel_event(&p, &n, ++now);
}
static void boot(enum button button)
{
    memset(&p, 0, sizeof(p));
    link[0] = link[1] = IDLE;
    unsigned prev = boots;
    key(KEY_LEFT);
    key(KEY_RIGHT);
    assert(!p.online && boots == prev);
    key(button);
    assert(boots == prev+1 && p.busy == BOOT);
    event(GW_READY, -1, NULL);
}
static void view(const char *detail, const char *left, const char *right)
{
    screen_t s;
    panel_screen(&p, &s);
    assert(!strcmp(s.detail, detail) && !strcmp(s.left, left) && !strcmp(s.right, right));
    assert(s.live == !strcmp(detail, "TALKING"));
    for (int y=0; y<240; y+=8) {
        struct { uint16_t before, line[8][135], after; } buf = { .before=42, .after=43 };
        screen_strip(&s, y, buf.line);
        assert(buf.before == 42 && buf.after == 43);
    }
}

static void registration(void)
{
    view("TEST OK", "LINK", "SET");
    boot(HOLD_LEFT);
    assert(p.page == SETUP && !commands);
    view("SLOT A", "NEXT", "SCAN");
    key(KEY_RIGHT);
    assert(!strcmp(command, "scan"));
    event(GW_SCANNED, -1, NULL);
    assert(p.alert && p.page == SETUP);
    key(KEY_RIGHT);
    event(GW_FOUND, -1, a);
    gateway_notice_t found = {.event=GW_FOUND, .side=-1, .name="Same Name 123456789012"};
    memcpy(found.address, a, 6);
    panel_event(&p, &found, ++now);
    memcpy(found.address, b, 6);
    panel_event(&p, &found, ++now);
    event(GW_SCANNED, -1, NULL);
    assert(p.count == 2 && !strcmp(p.candidates[0].name, p.candidates[1].name));
    view("02:00:00", "NEXT", "OK");
    screen_t s;
    panel_screen(&p, &s);
    assert(!strcmp(s.hint, "00:00:01"));
    key(KEY_RIGHT);
    view("02:00:00", "BACK", "PAIR");
    key(KEY_RIGHT);
    assert(commands == 2 && !writes);
    key(KEY_LEFT);
    key(KEY_LEFT);
    panel_screen(&p, &s);
    assert(!strcmp(s.hint, "00:00:02"));
    key(KEY_LEFT);
    view("BACK", "NEXT", "OK");
    key(KEY_RIGHT);
    assert(p.page == SETUP && !writes);
    key(KEY_RIGHT);
    event(GW_FOUND,-1,a);
    event(GW_SCANNED,-1,NULL);
    key(KEY_RIGHT);
    key(HOLD_RIGHT);
    assert(!strcmp(command,"connect A 02:00:00:00:00:01") && !writes);
    event(GW_LINK,0,a);
    assert(writes == 1 && !memcmp(slots[0],a,6));
    view("SLOT B","NEXT","SCAN");
    key(KEY_RIGHT);
    event(GW_FOUND,-1,a);
    event(GW_FOUND,-1,b);
    event(GW_SCANNED,-1,NULL);
    key(KEY_RIGHT);
    assert(p.page == PICK && p.alert && writes == 1);
    key(KEY_LEFT);
    key(KEY_RIGHT);
    key(HOLD_RIGHT);
    assert(!strcmp(command,"connect B 02:00:00:00:00:02"));
    event(GW_LINK,1,b);
    assert(writes == 2 && !memcmp(slots[1],b,6));
    view("B SAVED","TALK","OFF");
    key(HOLD_RIGHT);
    assert(resets == 1);
}

static void call(void)
{
    boot(HOLD_LEFT);
    assert(!strcmp(command,"connect A 02:00:00:00:00:01"));
    event(GW_LINK,0,a);
    assert(!strcmp(command,"connect B 02:00:00:00:00:02"));
    event(GW_LINK,1,b);
    view("READY","TALK","OFF");
    key(KEY_LEFT);
    assert(!strcmp(command,"start A"));
    event(GW_AUDIO,0,a);
    assert(!strcmp(command,"start B"));
    event(GW_AUDIO,1,b);
    view("TALKING","END","OFF");
    for (int i=0; i<2; ++i) {
        unsigned prev = commands;
        event(GW_STOPPED,i,NULL);
        view(i ? "B ENDED" : "A ENDED","TALK","OFF");
        event(GW_LOST,i,NULL);
        view(i ? "B LOST" : "A LOST","LINK","OFF");
        key(KEY_LEFT);
        assert(!strcmp(command,i ? "stop A" : "stop B"));
        view(i ? "CLOSE A" : "CLOSE B","","");
        key(KEY_LEFT);
        assert(commands == prev+1);
        event(GW_STOPPED,1-i,NULL);
        assert(!strcmp(command,i ? "connect B 02:00:00:00:00:02" : "connect A 02:00:00:00:00:01"));
        event(GW_LINK,i,i ? b : a);
        view("READY","TALK","OFF");
        key(KEY_LEFT);
        assert(!strcmp(command,"start A"));
        event(GW_AUDIO,0,a);
        assert(!strcmp(command,"start B"));
        event(GW_AUDIO,1,b);
        assert(commands == prev+4);
        view("TALKING","END","OFF");
        event(GW_STOPPED,i,NULL);
        key(KEY_LEFT);
        assert(!strcmp(command, i ? "start B" : "start A"));
        event(GW_AUDIO,i,i ? b : a);
        assert(commands == prev+5);
        view("TALKING","END","OFF");
    }
    key(KEY_LEFT);
    assert(!strcmp(command,"stop A"));
    event(GW_STOPPED,0,NULL);
    assert(!strcmp(command,"stop B"));
    event(GW_STOPPED,1,NULL);
    view("READY","TALK","OFF");
    key(KEY_LEFT);
    event(GW_ERROR,0,NULL);
    view("LINK ERROR","TALK","OFF");
    boot(HOLD_LEFT);
    panel_timeout(&p, now+19999);
    assert(p.busy == LINKING);
    panel_timeout(&p, now+20000);
    assert(!strcmp(command,"disconnect A"));
    view("TIMEOUT","LINK","SET");
    boot(HOLD_LEFT);
    event(GW_LINK,0,a);
    event(GW_LOST,0,a);
    assert(p.busy == LINKING && p.side == 1);
    event(GW_LINK,1,b);
    assert(p.side == 0 && !strcmp(command,"connect A 02:00:00:00:00:01"));
    event(GW_LOST,0,a);
    view("A LOST","LINK","OFF");
}

static void removal(void)
{
    boot(HOLD_RIGHT);
    view("SLOT A","NEXT","CLEAR");
    key(KEY_RIGHT);
    view("02:00:00","BACK","CLEAR");
    key(KEY_RIGHT);
    key(KEY_LEFT);
    assert(p.page == SETUP && !memcmp(removed,none,6));
    key(KEY_RIGHT);
    key(HOLD_RIGHT);
    assert(!memcmp(removed,a,6) && p.busy == REMOVING);
    event(GW_REMOVED,-1,b);
    assert(p.busy == REMOVING && writes == 2);
    event(GW_REMOVE_FAILED,-1,a);
    assert(p.alert && !memcmp(slots[0],a,6));
    key(KEY_RIGHT);
    key(HOLD_RIGHT);
    event(GW_REMOVED,-1,a);
    assert(writes == 3 && !memcmp(slots[0],none,6) && !memcmp(slots[1],b,6));
    key(KEY_RIGHT);
    for (uint8_t i=0; i<12; ++i) {
        uint8_t addr[6]={2,0,0,0,0,i+1};
        event(GW_FOUND,-1,addr);
    }
    event(GW_SCANNED,-1,NULL);
    assert(p.count == 8);
    key(KEY_RIGHT);
    key(HOLD_RIGHT);
    event(GW_LINK,0,b);
    assert(p.alert && writes == 3);
    panel_save(&p,0);
    assert(p.alert && writes == 3);
    event(GW_LOST,0,b);
    event(GW_LINK,0,a);
    writable = false;
    panel_save(&p,0);
    assert(p.alert && writes == 3 && !memcmp(slots[0],none,6));
}

int main(void)
{
    registration();
    call();
    removal();
    puts("PASS panel: scan, confirm, save, boot, talk, restore A/B, end, timeout, erase, errors");
    return 0;
}
