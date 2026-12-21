/* reUndr PS5, MIT. The options the port menu shows (port_menu.cpp), kept by
 * recomp_manual.c with the title's own Options rows in nfsu1x_options.txt.
 * Values are indexes into each option's steps; every change applies at once. */
#ifndef NFSU1_PORT_OPTIONS_H
#define NFSU1_PORT_OPTIONS_H

enum {
    NFSU1_OPT_SCALE,        /* 1x 1.5x 2x 2.25x 2.5x 3x 4.5x */
    NFSU1_OPT_FXAA,         /* off on */
    NFSU1_OPT_ANISO,        /* off 2x 4x 8x 16x */
    NFSU1_OPT_SQUARE,       /* off on */
    NFSU1_OPT_REFLECTIONS,  /* off on */
    NFSU1_OPT_LOD,          /* 1x 2x 3x 4.5x 6x 8x */
    NFSU1_OPT_FPS,          /* 30 60 120 (on a 119.88 Hz output) */
    NFSU1_OPT_OVERLAY,      /* off on */
    NFSU1_OPT_PAUSE,        /* off on: the port menu holds the title */
    NFSU1_OPT_TEXT_LANG,    /* lang.txt's two text choices; from the next start */
    NFSU1_OPT_VOICE_LANG,   /* lang.txt's two voice choices; from the next start */
    NFSU1_OPT_MUSIC,        /* lang.txt's two music choices; from the next start */
    NFSU1_OPT_SPEAKERS,     /* off on: music and menus on every speaker (PS5) */
    NFSU1_OPT_SPEAKER_TEST, /* off, eight channels, all in turn; never kept */
    NFSU1_OPT_BLUR,         /* motion blur: off low original */
    NFSU1_OPT_VIBRATION,    /* off 10% .. 100% (PS5) */
    NFSU1_OPT_TRIGGERS,     /* adaptive triggers: off on (PS5) */
    NFSU1_OPT_COUNT
};

/* Haptics: Classic, Haptic. Kept by haptics_ps5.c (nfsu1_haptics.txt), not with the title's options. */
#define NFSU1_OPT_HAPTICS 0x100
/* Haptics Strength: 50% 100% 150% 200% 300% 400%, the same file. */
#define NFSU1_OPT_HAPTICS_STRENGTH 0x101
/* The Controller tab: + the effect (0%..200%), the drag shift point (85%..97%), + the trigger tune (0..8). */
#define NFSU1_OPT_HAPTICS_EFFECT 0x200
#define NFSU1_OPT_DRAG_SHIFT 0x220
#define NFSU1_OPT_TRIGGERS_TUNE 0x230

#ifdef __cplusplus
extern "C" {
#endif
int nfsu1_haptics_option(void);
int nfsu1_haptics_option_shown(void);   /* 0 while NFSU1_HAPTICS in the env decides */
void nfsu1_haptics_set_option(int on);
int nfsu1_haptics_strength(void);
int nfsu1_haptics_strength_shown(void);   /* while haptics can play */
void nfsu1_haptics_set_strength(int index);

/* haptics_ps5.c */
#define NFSU1_HAPTICS_EFFECTS 13
/* 0 Road (smooth), 1 Road (rough), 2 Road Bumps, 3 Speed, 4 Skid, 5 Wheel Spin, 6 Engine, 7 Gear Shift,
 * 8 Drag Shift Cue, 9 Landing, 10 Impact, 11 Nitrous, 12 Title Rumble */
const char *nfsu1_haptics_effect_name(int i);    /* the row label above; NULL out of range */
int  nfsu1_haptics_effect(int i);                /* percent 0..200, default 100 */
void nfsu1_haptics_set_effect(int i, int pct);   /* clamps to 0..200, applies live, saves nfsu1_haptics.txt, logs */
int  nfsu1_haptics_drag_shift(void);             /* percent of top rpm 85..97, default 91 (env NFSU1_HAPTICS_DRAG_SHIFT lo wins) */
void nfsu1_haptics_set_drag_shift(int pct);      /* clamps, applies, saves, logs */

/* triggers_ps5.c */
int  nfsu1_triggers_tune(int i);                 /* 0 L2 resistance, 1 R2 resistance, 2 R2 buzz, 3 R2 shift kick: 0..8 */
void nfsu1_triggers_set_tune(int i, int v);      /* clamps, applies live, saves /data/reUndr/nfsu1_triggers.txt, logs */
int  nfsu1_triggers_tune_shown(void);            /* 0 when NFSU1_TRIGGERS_TUNE env or NFSU1_TRIGGERS=0 decides */

int nfsu1_opt_get(int id);
int nfsu1_opt_steps(int id);
void nfsu1_opt_set(int id, int value);
int nfsu1_opt_shown(int id);    /* this build and data have the option */
/* A language or music choice's name in UTF-8, marked while it waits for a restart. */
const char *nfsu1_opt_lang_text(int id, int value, char *buf, unsigned cap);
void nfsu1_opt_save(void);
extern int nfsu1_port_menu_seen;   /* kept with the options */
#ifdef __cplusplus
}
#endif
#endif
