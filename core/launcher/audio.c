/* audio.c: who may use the car's sound (spec 30 §11, launcher 1.11.0). Services ask over their g80svc/1 line, the
 * launcher answers; it opens no device and sends nothing to the car. The apps do that with their own helpers,
 * which also give the car's source back when an app dies.
 *
 * Two slots. MUSIC: the one app that has the car's main source for itself. VOICE: the one app that speaks (speech) or
 * speaks and listens (talk). What the driver chose last is heard; "auto" (nobody asked for it) never takes the
 * sound from an app; a voice makes the music wait ("hold" ... "go"), it does not end it. After a death nothing is
 * granted for a second (settle): the dead app's helper gives the source back in that time. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "launcher.h"
#include "g80app.h"

#define T_HOLD_MS     1000            /* "hold" is answered with "held" within this, else taken as held */
#define T_LET_GO_MS   3000            /* "stop" is answered with "done music" within this, else the service is killed */
#define T_SETTLE_MS   1000
#define T_SPEECH_MS   90000           /* no direction is longer; a talk (a call) has no limit */
#define MAX_LOG       1000            /* log lines per launcher run */

enum { M_FREE = 0, M_ON, M_HOLDING, M_HELD, M_STOPPING };
enum { V_FREE = 0, V_WAIT, V_ON };

static struct {
    int st, who;                      /* who has it (service slot); -1 */
    int next;                         /* who waits for it; -1 */
    uint64_t t;                       /* HOLDING, STOPPING: the deadline; since when the hold was sent */
    uint64_t t_hold;
} M = { M_FREE, -1, -1, 0, 0 };
static struct { int st, who, talk; uint64_t t_on; } V = { V_FREE, -1, 0, 0 };
static uint64_t t_settle;             /* nothing is granted before this */
static int nlog;

static const char *id(int slot) { return slot < 0 ? "-" : svc_id(slot); }
static const char *kind(void) { return V.talk ? "talk" : "speech"; }

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    trace("audio %s", b);
    if (nlog > MAX_LOG) return;
    g80_log("audio: %s", nlog++ == MAX_LOG ? "more lines dropped (this run)" : b);
}

static void no(int slot, const char *what, const char *why)
{
    char b[64];
    snprintf(b, sizeof b, "audio no %s %s", what, why);
    note("no %s for %s: %s", what, id(slot), why);
    svc_say(slot, b);
}

/* own: nobody else has the music, so who speaks sends the car's source (or its own 0x61) again after closing its
 * channel; other: the app that waits meanwhile does, on "go". */
static void yes_voice(void)
{
    char b[64];
    int own = M.st == M_FREE || M.who == V.who;
    snprintf(b, sizeof b, "audio yes %s %s", kind(), own ? "own" : "other");
    svc_say(V.who, b);
}

/* step: grant what can be granted now. */
static void step(uint64_t now)
{
    if (now < t_settle) return;
    if (V.st == V_FREE && (M.st == M_HOLDING || M.st == M_HELD)) {
        M.st = M_ON;
        svc_say(M.who, "audio go");
        note("go %s after %llu ms", id(M.who), (unsigned long long)(now - M.t_hold));
    }
    if (V.st == V_WAIT) {
        if (M.st == M_ON && M.who != V.who) {
            M.st = M_HOLDING;
            M.t_hold = now;
            M.t = now + T_HOLD_MS;
            svc_say(M.who, "audio hold");
        } else if (M.st == M_FREE || M.st == M_ON || M.st == M_HELD) {
            V.st = V_ON;
            V.t_on = now;
            if (M.st == M_HELD) note("%s %s over %s, silent after %llu ms", kind(), id(V.who), id(M.who), (unsigned long long)(now - M.t_hold));
            else note("%s %s%s", kind(), id(V.who), M.st == M_ON ? " (over its own music)" : "");
            yes_voice();
        }
    }
    if (M.next >= 0 && M.st == M_FREE) {
        int s = M.next;
        M.next = -1;
        if (V.st != V_FREE) { no(s, "music", "voice"); return; }
        M.st = M_ON;
        M.who = s;
        note("music %s", id(s));
        svc_say(s, "audio yes music");
    }
}

static void want_music(int s, int driver, uint64_t now)
{
    char b[80];
    if (M.who == s && M.st != M_STOPPING) {
        if (M.st == M_ON) svc_say(s, "audio yes music");
        return;                       /* held: "go" comes */
    }
    if (!driver && (M.st != M_FREE || (M.next >= 0 && M.next != s))) { no(s, "music", "busy"); return; }
    if (V.st != V_FREE && M.st != M_STOPPING) { no(s, "music", "voice"); return; }
    if (M.next >= 0 && M.next != s) no(M.next, "music", "taken");
    M.next = s;
    if (M.st == M_ON) {
        M.st = M_STOPPING;
        M.t = now + T_LET_GO_MS;
        snprintf(b, sizeof b, "audio stop music %s", id(s));
        note("%s takes the music from %s", id(s), id(M.who));
        svc_say(M.who, b);
    }
}

static void want_voice(int s, int talk, uint64_t now)
{
    if (V.st != V_FREE && V.who != s) { no(s, talk ? "talk" : "speech", "busy"); return; }
    if (V.st == V_ON) {               /* again (later limit), or a direction becomes a talk */
        if (talk && !V.talk) { V.talk = 1; note("talk %s", id(s)); }
        V.t_on = now;
        yes_voice();
        return;
    }
    if (V.st == V_FREE) { V.st = V_WAIT; V.who = s; V.talk = 0; }
    V.talk |= talk;
}

static void music_free(void)
{
    M.st = M_FREE;
    M.who = -1;
    if (V.st == V_ON) yes_voice();    /* now it is the speaker's turn to send the source again */
}

int audio_line(int s, const char *p)
{
    uint64_t now = now_ms();
    if (!strcmp(p, "want music driver")) want_music(s, 1, now);
    else if (!strcmp(p, "want music auto")) want_music(s, 0, now);
    else if (!strcmp(p, "want speech")) want_voice(s, 0, now);
    else if (!strcmp(p, "want talk")) want_voice(s, 1, now);
    else if (!strcmp(p, "held")) { if (M.who == s && M.st == M_HOLDING) M.st = M_HELD; }
    else if (!strcmp(p, "done music") || !strncmp(p, "done music ", 11)) {
        if (M.who == s) { note("%s let go of the music%s", id(s), p + 10); music_free(); }
        else if (M.next == s) M.next = -1;               /* it does not want it any more */
    } else if (!strcmp(p, "done voice") || !strncmp(p, "done voice ", 11)) {
        if (V.st != V_FREE && V.who == s) {
            note("%s %s ended after %llu ms%s", kind(), id(s), (unsigned long long)(V.st == V_ON ? now - V.t_on : 0), p + 10);
            V.st = V_FREE;
            V.who = -1;
        }
    } else return -1;
    step(now);
    return 0;
}

int audio_holds(int s) { return M.who == s || (V.st == V_ON && V.who == s); }

int audio_seek(void)
{
    int s = M.st == M_FREE ? -1 : M.st == M_STOPPING && M.next >= 0 ? M.next : M.who;
    return s >= 0 && svc_seek(s) ? s : -1;
}

void audio_gone(int s)
{
    uint64_t now = now_ms();
    int had = audio_holds(s);
    if (M.next == s) M.next = -1;
    if (V.st != V_FREE && V.who == s) { V.st = V_FREE; V.who = -1; }
    if (had) { t_settle = now + T_SETTLE_MS; note("%s ended with the sound in its hands", id(s)); }
    if (M.who == s) music_free();
    step(now);
}

uint64_t audio_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (M.st == M_HOLDING && now >= M.t) { M.st = M_HELD; note("%s did not answer hold", id(M.who)); }
    if (M.st == M_STOPPING && now >= M.t) {
        note("%s did not let go in %d s: killed", id(M.who), T_LET_GO_MS / 1000);
        M.t = now + T_LET_GO_MS;
        svc_kill(M.who, "it kept the sound");            /* audio_gone() when it is reaped */
    }
    if (V.st == V_ON && !V.talk && now >= V.t_on + T_SPEECH_MS) {
        note("speech %s: no end in %d s", id(V.who), T_SPEECH_MS / 1000);
        V.st = V_FREE;
        V.who = -1;
    }
    step(now);
    if (now < t_settle) next = t_settle;
    if ((M.st == M_HOLDING || M.st == M_STOPPING) && M.t < next) next = M.t;
    if (V.st == V_ON && !V.talk && V.t_on + T_SPEECH_MS < next) next = V.t_on + T_SPEECH_MS;
    return next;
}

void audio_state(const char *key, char *out, size_t n)
{
    static const char *ms[] = { "free", "on", "holding", "held", "stopping" }, *vs[] = { "free", "wait", "on" };
    if (!strcmp(key, "music")) snprintf(out, n, "%s:%s", id(M.who), ms[M.st]);
    else if (!strcmp(key, "voice")) snprintf(out, n, "%s:%s", id(V.who), V.st == V_ON ? kind() : vs[V.st]);
    else snprintf(out, n, "?unknown-key");
}
