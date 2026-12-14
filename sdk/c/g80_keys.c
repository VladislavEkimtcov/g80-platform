/* g80_keys.c — key names used on every text protocol (apps/specs/00_common.md "Keys"). */
#include "g80app.h"

#include <string.h>

static const char *const k_names[G80_KEY_COUNT] = {
    [G80_KEY_NONE] = "none",
    [G80_KEY_JOG] = "jog",
    [G80_KEY_TUNE] = "tune",
    [G80_KEY_PUSH] = "push",
    [G80_KEY_UP] = "up",
    [G80_KEY_DOWN] = "down",
    [G80_KEY_LEFT] = "left",
    [G80_KEY_RIGHT] = "right",
    [G80_KEY_UL] = "ul",
    [G80_KEY_UR] = "ur",
    [G80_KEY_DL] = "dl",
    [G80_KEY_DR] = "dr",
    [G80_KEY_BACK] = "back",
    [G80_KEY_MENU] = "menu",
    [G80_KEY_HOME] = "home",
    [G80_KEY_SEEK_NEXT] = "seek+",
    [G80_KEY_SEEK_PREV] = "seek-",
    [G80_KEY_TUNE_PUSH] = "tunepush",
};

/* Protocol name of k ("push", "jog", ...); "none" for G80_KEY_NONE or out-of-range values. */
const char *g80_key_name(g80_key k)
{
    if ((int)k < 0 || k >= G80_KEY_COUNT || !k_names[k]) return "none";
    return k_names[k];
}

/* Enum for a protocol name; G80_KEY_NONE for NULL, "none" or anything unknown. */
g80_key g80_key_from_name(const char *name)
{
    if (!name) return G80_KEY_NONE;
    for (int k = 1; k < G80_KEY_COUNT; k++)
        if (k_names[k] && strcmp(k_names[k], name) == 0) return (g80_key)k;
    return G80_KEY_NONE;
}
