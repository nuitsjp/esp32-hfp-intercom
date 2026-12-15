#include "control.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static Control c;
static unsigned now;

static void expect(Operation op, int side)
{
    Command cmd = advance(&c, false, now++);
    assert(cmd.op == op && cmd.side == side);
}

int main(void)
{
    // END CALL closes each audio connection exactly once. Even a quick CALL
    // must wait for both closes and then reuse both control connections.
    c = (Control){.phase=ACTIVE, .mode=CALL, .link={WIDE,WIDE}};
    finish(&c, -1, NULL, now);
    expect(HANGUP, 0);
    expect(HANGUP, 1);
    expect(WAIT, -1);
    audio_link(&c, 1, false, true, now);
    assert(!begin(&c, CALL, 3, now));
    expect(WAIT, -1);
    audio_link(&c, 0, false, true, now);
    expect(WAIT, -1);
    assert(c.phase == IDLE && c.link[0] == SLC && c.link[1] == SLC);
    assert(begin(&c, CALL, 3, now));
    expect(AUDIO, 0);
    audio_link(&c, 0, true, false, now);
    expect(AUDIO, 1);
    audio_link(&c, 1, true, false, now);
    assert(advance(&c, true, now).op == WAIT && c.phase == ACTIVE);
    puts("PASS END CALL and CALL: no SLC disconnect or reconnect, wait for both audio closes");

    c = (Control){0};
    assert(!begin(&c, CALL, 1, now));
    assert(begin(&c, CALL, 3, now));
    expect(CONNECT, 0);
    expect(WAIT, -1);
    control_link(&c, 0, true, now);
    expect(CONNECT, 1);
    control_link(&c, 1, true, now);
    expect(AUDIO, 0);
    audio_link(&c, 0, true, false, now);
    expect(AUDIO, 1);
    audio_link(&c, 1, false, false, now);
    assert(c.phase == ENDING && c.culprit == 1 && !strcmp(c.reason, "NO MSBC"));
    expect(HANGUP, 0);
    expect(HANGUP, 1);
    audio_link(&c, 1, false, true, now);
    audio_link(&c, 0, false, true, now);
    expect(WAIT, -1);
    assert(c.phase == IDLE);
    for (int i = 0; i < 20; i++) {
        assert(begin(&c, CALL, 3, now));
        if (i) {
            int missing = (i-1)%2;
            expect(CONNECT, missing);
            control_link(&c, missing, true, now);
        }
        expect(AUDIO, 0);
        audio_link(&c, 0, true, false, now);
        expect(AUDIO, 1);
        audio_link(&c, 1, true, false, now);
        expect(WAIT, -1);
        assert(c.phase == PREPARING);
        advance(&c, true, now);
        assert(c.phase == ACTIVE);
        expect(WAIT, -1);
        assert(c.phase == PREPARING);
        advance(&c, true, now);
        assert(c.phase == ACTIVE);
        control_link(&c, i%2, false, now);
        assert(c.phase == ENDING);
        expect(HANGUP, 1-i%2);
        audio_link(&c, 1-i%2, false, true, now);
        expect(WAIT, -1);
        assert(c.phase == IDLE && c.link[1-i%2] == SLC);
    }
    c = (Control){0};
    assert(begin(&c, TEST_B, 2, now));
    expect(CONNECT, 1);
    now += 30000;
    expect(WAIT, -1);
    assert(c.phase == ENDING);
    expect(DROP, 1);
    now += 9000;
    expect(WAIT, -1);
    assert(c.phase == ENDING);
    control_link(&c, 1, false, now);
    expect(WAIT, -1);
    assert(c.phase == IDLE);
    assert(begin(&c, TEST_B, 2, now));
    expect(CONNECT, 1);
    finish(&c, -1, NULL, now);
    expect(DROP, 1);
    now += 31000;
    expect(WAIT, -1);
    assert(c.phase == FAULT);
    assert(!begin(&c, TEST_B, 2, now));
    control_link(&c, 1, false, now);
    expect(WAIT, -1);
    assert(c.phase == IDLE && !c.pending[1]);

    // A late B audio-close notification after the other link has already closed.
    c = (Control){.phase=PREPARING, .mode=TEST_PATH, .link={WIDE,WIDE}, .since=now};
    now += 5001;
    expect(HANGUP, 0);
    audio_link(&c, 0, false, true, now);
    expect(HANGUP, 1);
    now += 30001;
    expect(WAIT, -1);
    assert(c.phase == FAULT && c.pending[1] && !strcmp(c.reason, "STOP TIME"));
    assert(!begin(&c, CALL, 3, now));
    expect(WAIT, -1);
    assert(c.phase == FAULT && c.link[1] == CLOSING);
    audio_link(&c, 1, false, true, now);
    expect(WAIT, -1);
    assert(c.phase == IDLE && c.link[0] == SLC && c.link[1] == SLC);
    assert(!c.pending[0] && !c.pending[1] && !strcmp(c.reason, "STOP TIME"));
    assert(begin(&c, CALL, 3, now));
    expect(AUDIO, 0);
    puts("PASS stop timeout: late control and audio close allow a fresh manual start");
    puts("PASS control: both SLCs first, reject narrowband, 20 alternating reconnects, timeout");
}
