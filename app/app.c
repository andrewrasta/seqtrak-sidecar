/* SPDX-License-Identifier: MPL-2.0 */
/* Sidecar. map.h: parameters and pages. seqtrak.c: the MIDI dialogue. screen.c: the screens. Here: the FM-1's
 * controls, the LFO, the snapshots and the fm1-base hooks. */
#include "fastmath.h"
#include "map.h"
#include <stddef.h>

/* ----------------------------------------------------------------- state --- */
static int16_t val[NT][NP];              /* every parameter's value (globals: track 0) */
static uint8_t known[NT][NP];            /* 1: read from the SEQTRAK or set here */
static uint8_t dirty[NT][NP];            /* 1: to be sent */
static PLAT_POOL uint32_t sent_at[NT][NP];       /* last send: an echo soon after is ignored */

#define NSNAP 14
static const uint8_t SNAP_P[NSNAP] = {P_VOL, P_PAN, P_REV, P_DLY, P_MUTE, P_CUT, P_RES, P_ATT, P_DEC, P_FX1, P_FX2, P_FX3, P_EQL, P_EQH};
#define SNAP_MIX 5                       /* the first ones: the "Mix" scope */
#define SNAP_NONE 0xFFu
#define SET_MAGIC 0x31514553u            /* "SEQ1" */
typedef struct {
    uint32_t magic;
    int8_t kbd_oct;
    uint8_t track, spare[3], glow, pad, theme;      /* theme: 0 light, 1 dark */
    uint16_t snd[NT];                    /* the last sound PRESETS chose */
    uint8_t lfo[NT][4];
    uint8_t snap[4][NT][NSNAP];          /* SNAP_NONE: unknown value, never recalled */
    /* since 0.8: a record that ends here is still read */
    uint8_t vel_touch, vel_fix, cal_ok;  /* the keys: 0 fixed velocity, 1 from the touch; the fixed one; keys.c */
    uint8_t cal_n[NKEYS];
    uint16_t cal_firm[NKEYS], cal_light[NKEYS];
    /* since 0.12 */
    uint32_t alert;                      /* the SEQTRAK's battery: a message at this percentage, 0: never */
} settings_t;
static settings_t set;

static struct {
    uint32_t trk, page, sub;             /* active track, the page's button (B_*), sub-page */
    uint32_t keys, btn;
    uint8_t knote[NKEYS], kch[NKEYS];    /* the note each key holds, 0xFF: none */
    uint32_t hold_t;                     /* SAVE or GLO held: since when (0: no, or already acted) */
    uint32_t hold_b, hold_open;          /* which one; was its page open already? */
    uint32_t enc_t[NE];
    uint32_t save_t;                     /* settings to be saved at this time */
    uint8_t playing, redraw;
    uint8_t last_vel;                    /* the last note played here, 0: none yet */
    uint8_t used;                        /* a key, a button or a knob was used (ends the boot animation) */
    char msg[2][24];
    uint32_t msg_until;
    uint32_t snd_t;                      /* PRESETS turning: send the sound at this time */
    char name[NT][25];                   /* the sound's name, read from the SEQTRAK */
    float beat;                          /* the LFO's position, in quarter notes */
    uint32_t clk_t, frame_t, lfo_t;
    int16_t lfo_out[NT];
    uint8_t morph_from[NT][NSNAP], morph_on;
} ui;

static void redraw(void) { ui.redraw = 1; }
static void fam_forget(void);
static int fam_sysex(uint32_t a, const uint8_t *d, uint32_t n);
static void snd_heard(uint32_t t);
static uint32_t slot(uint32_t p, uint32_t t) { return PRM[p].fl & F_GLOB ? 0u : t; }
static int16_t xval[NX];
static uint8_t xknown[NX], xdirty[NX];
static int32_t p_min(uint32_t p, uint32_t t), p_max(uint32_t p, uint32_t t);           /* fx.c */
/* a track's kind of sound: a drum track that the SEQTRAK has turned into a synth is a synth here too */
static uint32_t ttype(uint32_t t) { return TRK[t].type == T_DRUM && known[t][P_TYPE] && val[t][P_TYPE] == 2 ? (uint32_t)T_SYNTH : TRK[t].type; }
static uint32_t snd_lo(uint32_t t) { return ttype(t) == TRK[t].type ? TRK[t].snd0 : TRK[7].snd0; }      /* its sounds: SYNTH 1's */
static uint32_t snd_hi(uint32_t t) { return ttype(t) == TRK[t].type ? TRK[t].snd1 : TRK[7].snd1; }
/* P_GLS: glide's switch and its time in one. DX has no switch to read, only the time, and a time of 0 is off */
static int glide_sw(uint32_t t) { return TRK[t].type == T_DX || val[t][P_GLIDE]; }
static int32_t get(uint32_t p, uint32_t t)
{
    if (p == P_GLS)
        return glide_sw(t) ? val[t][P_GLT] : 0;
    return p >= NP ? xval[p - NP] : val[slot(p, t)][p];
}
static uint32_t is_known(uint32_t p, uint32_t t)
{
    if (p == P_GLS)                      /* switched off: its time does not matter */
        return TRK[t].type != T_DX && !known[t][P_GLIDE] ? 0u : !glide_sw(t) || known[t][P_GLT];
    return p >= NP ? xknown[p - NP] : PRM[p].kind == K_LOC || known[slot(p, t)][p];
}

/* a value chosen on the FM-1: kept, and to be sent */
static void put(uint32_t p, uint32_t t, int32_t v)
{
    if (p >= NP) {                       /* deep.c: the active track's */
        xval[p - NP] = (int16_t)clamp(v, PRM[p].min, PRM[p].max);
        xknown[p - NP] = xdirty[p - NP] = 1;
        redraw();
        return;
    }
    t = slot(p, t);
    val[t][p] = (int16_t)clamp(v, p_min(p, t), p_max(p, t));
    known[t][p] = 1;
    if (PRM[p].kind == K_CC || PRM[p].kind == K_SX)
        dirty[t][p] = 1;
    redraw();
}

static void text_cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = 0;
}
static void int_text(int32_t v, char *b)
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (v < 0)
        *b++ = '-';
    while (n)
        *b++ = t[--n];
    *b = 0;
}
static void sign_text(int32_t v, char *b)
{
    if (v > 0)
        *b++ = '+';
    int_text(v, b);
}

void app_say(const char *a, const char *b)
{
    uint32_t i;
    char t[52];
    for (i = 0; i < 23u && a && a[i]; i++)
        ui.msg[0][i] = a[i];
    ui.msg[0][i] = 0;
    for (i = 0; i < 23u && b && b[i]; i++)
        ui.msg[1][i] = b[i];
    ui.msg[1][i] = 0;
    ui.msg_until = plat_ms() + 1300u;
    redraw();
    if (ann_on()) {                      /* and to the screen reader */
        t[0] = 0;
        text_cat(t, ui.msg[0]);
        text_cat(t, " ");
        text_cat(t, ui.msg[1]);
        ann_say(t, 0, ANN_NOW);
    }
}

static const page_t *page_now(uint32_t *n)
{
    const page_t *p = pages_of(ui.page, ttype(ui.trk), n);
    if (p == PG_DRUM && val[ui.trk][P_TYPE] == 3 && known[ui.trk][P_TYPE])
        p = PG_KIT;                      /* as many pages: *n holds */
    if (ui.sub >= *n)
        ui.sub = 0;
    return &p[ui.sub];
}

static void title_cat(char *d, const char *s);
static int bt_on(void);
#include "activity.c"
static void ask(uint32_t p, uint32_t t);           /* read.c */
#include "fx.c"
#include "link.c"
#include "seqtrak.c"
#include "sample.c"
#include "deep.c"
#include "battery.c"
#include "usbstat.c"
#include "read.c"
#ifdef PLAT_HOST
#include "fake.c"
#endif
#include "copy.c"
#include "master.c"

static void keys_cal_get(void);
/* ------------------------------------------------------------- settings --- */
static void settings_save_soon(void) { ui.save_t = plat_ms() + 3000u; }
static int settings_save(void)
{
    ui.save_t = 0;
    keys_cal_get();
    return plat_store_save(OBJ_SETTINGS, &set, sizeof set);
}
static void settings_load(void)
{
    uint32_t t, i, s;
    int got = plat_store_load(OBJ_SETTINGS, &set, sizeof set), old = (int)offsetof(settings_t, vel_touch);
    if (got >= old && got < old + 4) {   /* before 0.8 (padded to 4 bytes): everything is kept */
        for (i = (uint32_t)old; i < sizeof set; i++)
            ((uint8_t *)&set)[i] = 0;
        set.vel_fix = 100;
        got = (int)offsetof(settings_t, alert);
    }
    if (got == (int)offsetof(settings_t, alert)) {     /* before 0.12: the same */
        set.alert = 20;
        got = (int)sizeof set;
    }
    if (got != (int)sizeof set || set.magic != SET_MAGIC) {
        for (i = 0; i < sizeof set; i++)
            ((uint8_t *)&set)[i] = 0;
        set.magic = SET_MAGIC;
        set.track = 7;
        set.glow = 1;
        set.pad = 1;
        set.vel_fix = 100;
        set.alert = 20;
        for (t = 0; t < NT; t++) {
            set.snd[t] = TRK[t].snd;
            set.lfo[t][2] = 3;
        }
        for (s = 0; s < 4u; s++)
            for (t = 0; t < NT; t++)
                for (i = 0; i < NSNAP; i++)
                    set.snap[s][t][i] = SNAP_NONE;
    }
    /* a damaged record must never index outside the arrays */
    set.track = (uint8_t)clamp(set.track, 0, NT - 1);
    set.kbd_oct = (int8_t)clamp(set.kbd_oct, -3, 3);
    set.theme &= 1u;
    set.vel_touch &= 1u;
    set.vel_fix = (uint8_t)clamp(set.vel_fix, 1, 127);
    set.alert = set.alert > 50u ? 20u : set.alert;
    set.glow = (uint8_t)clamp(set.glow, 0, 2);
    set.pad = (uint8_t)clamp(set.pad, 1, 7);
    for (t = 0; t < NT; t++) {
        set.snd[t] = (uint16_t)clamp(set.snd[t], TRK[t].snd0, TRK[t].type == T_DRUM ? TRK[7].snd1 : TRK[t].snd1);   /* a drum may be a synth */
        for (i = 0; i < 4u; i++)
            set.lfo[t][i] = (uint8_t)clamp(set.lfo[t][i], 0, PRM[P_LWAVE + i].max);
    }
}

#include "family.c"
#include "type.c"
#include "kit.c"
#include "keys.c"

/* ------------------------------------------------------------- snapshots --- */
static uint32_t snap_has(uint32_t t, uint32_t i)       /* does the chosen scope include this setting? */
{
    int32_t sc = get(P_SCOPE, 0);
    if (kit_addr(SNAP_P[i], t))          /* a kit: these belong to the sound chosen, not to the track */
        return 0;
    return sc == 2 || (sc == 1 && i < SNAP_MIX) || (sc == 0 && t == ui.trk);
}
static uint8_t snap_get(uint32_t p, uint32_t t)        /* the effects' settings as 0 to 127: their ranges depend on the effect */
{
    return !is_known(p, t) || (is_fx(p) && !fx_set(p, t)->n) ? SNAP_NONE : (uint8_t)(is_fx(p) ? fx_get7(p, t) : get(p, t));
}
static void snap_store(void)
{
    uint32_t t, i, m = (uint32_t)get(P_MEM, 0);
    for (t = 0; t < NT; t++)
        for (i = 0; i < NSNAP; i++)
            if (snap_has(t, i))
                set.snap[m][t][i] = snap_get(SNAP_P[i], t);
    app_say(settings_save() == 0 ? "SAVED" : "FAILED", N_MEM[m]);
}
/* pct 0..100: from the state taken at the start to the snapshot */
static void snap_apply(int32_t pct)
{
    uint32_t t, i, m = (uint32_t)get(P_MEM, 0);
    for (t = 0; t < NT; t++)
        for (i = 0; i < NSNAP; i++) {
            int32_t to = set.snap[m][t][i], from, v, p = SNAP_P[i];
            if (!snap_has(t, i) || to == SNAP_NONE)
                continue;
            from = ui.morph_from[t][i] == SNAP_NONE ? to : ui.morph_from[t][i];
            v = p == P_MUTE ? (pct >= 50 ? to : from) : from + (to - from) * pct / 100;
            if (is_fx((uint32_t)p)) {
                if (!fx_set((uint32_t)p, t)->n)
                    continue;            /* no such setting in the effect loaded now */
                v = fx_from7((uint32_t)p, t, v);
            }
            if (v != get((uint32_t)p, t) || !is_known((uint32_t)p, t))
                put((uint32_t)p, t, v);
        }
}
static void morph_arm(void)
{
    uint32_t t, i;
    for (t = 0; t < NT; t++)
        for (i = 0; i < NSNAP; i++)
            ui.morph_from[t][i] = snap_get(SNAP_P[i], t);
    ui.morph_on = 1;
}
static void morph_drop(void)             /* memory, scope or track changed: the morph starts again from zero */
{
    ui.morph_on = 0;
    val[0][P_MORPH] = 0;
    val[0][P_RECALL] = 0;
}

/* ------------------------------------------------------------------- LFO --- */
/* one LFO per track, modulating a CC around the knob's value without changing it */
static float lfo_wave(uint32_t w, float beat, float len)
{
    float ph = beat / len;
    uint32_t h;
    ph -= fm_floorf(ph);
    switch (w) {
    case 0: return fm_sinf(ph * 6.2831853f);
    case 1: return 1.0f - 4.0f * fm_fabsf(ph - 0.5f);
    case 2: return ph < 0.5f ? 1.0f : -1.0f;
    case 3: return 1.0f - 2.0f * ph;
    default:
        h = (uint32_t)(int32_t)fm_floorf(beat * 4.0f / len) * 2654435761u;
        h ^= h >> 15;
        h *= 2246822519u;
        return (float)((h >> 16) & 0xFFFFu) / 32767.5f - 1.0f;
    }
}
static void lfo_run(uint32_t now)
{
    uint32_t t, dt = now - ui.frame_t;
    ui.frame_t = now;
    if (!ui.clk_t || (int32_t)(now - ui.clk_t) > 120)            /* no MIDI clock: the project's tempo */
        ui.beat += (float)(dt > 200u ? 200u : dt) * (float)get(P_TEMPO, 0) / 60000.0f;
    if (ui.beat > 4096.0f)
        ui.beat -= 4096.0f;
    if (now - ui.lfo_t < 30u)
        return;
    ui.lfo_t = now;
    for (t = 0; t < NT; t++) {
        uint32_t p = LFO_DEST[get(P_LDEST, t)];
        int32_t depth = get(P_LDEPTH, t), v;
        if (!depth || !linked() || kit_addr(p, t))
            continue;
        v = get(p, t) + (int32_t)(lfo_wave((uint32_t)get(P_LWAVE, t), ui.beat, LFO_BEATS[get(P_LSPEED, t)]) * (float)depth * 0.63f);
        v = clamp(v, PRM[p].min, PRM[p].max);
        if (v != ui.lfo_out[t] && send_cc(p, t, v)) {
            ui.lfo_out[t] = (int16_t)v;
            sent_at[t][p] = now;
        }
    }
}
static void lfo_release(uint32_t t)      /* the target goes back to its knob's value */
{
    uint32_t p = LFO_DEST[get(P_LDEST, t)];
    if (get(P_LDEPTH, t) && !kit_addr(p, t))
        dirty[t][p] = 1;
    ui.lfo_out[t] = -1;
}

/* --------------------------------------------------------------- controls --- */
static void track_set(uint32_t t)
{
    if (t >= NT || t == ui.trk)
        return;
    if (ui.snd_t) {                      /* a sound just chosen belongs to the track being left */
        ui.snd_t = 0;
        sound_send(ui.trk);
    }
    if (ui.page == B_ARP || (ui.page == B_EDIT && ttype(t) != ttype(ui.trk)))
        ui.sub = 0;                      /* other pages; two drums or two synths have the same: stay there */
    sx_burst = 1;
    (void)deep_flush();
    sx_burst = 0;
    kit_leave();
    ui.trk = t;
    deep_forget();
    set.track = (uint8_t)t;
    morph_drop();
    ask_track(t);
    kit_enter();                         /* kit.c */
    settings_save_soon();
    redraw();
}

static void page_open(uint32_t b)
{
    uint32_t n;
    cp.confirm = 0;                      /* a question left unanswered is a no */
    if (ui.page == b) {
        if (SEC_OF(page_now(&n)))
            deep_next();
        else
            ui.sub = (ui.sub + 1u) % n;
    } else {
        ui.page = b;
        ui.sub = 0;
        if (kit_keys())                  /* a kit: straight to its seven sounds */
            while (page_now(&n)->g != G_XLAYER)
                ui.sub++;
    }
    redraw();
}

/* one solo at a time: CC 24 carries the track number, the previous one clears without a message */
static void solo_set(uint32_t t, int32_t on)
{
    uint32_t i;
    for (i = 0; i < NT; i++) {
        val[i][P_SOLO] = 0;
        known[i][P_SOLO] = 1;
        dirty[i][P_SOLO] = 0;
    }
    put(P_SOLO, t, on);
}

/* an effect's knob: 1 if there is nothing more to do */
static int fx_turned(uint32_t p, uint32_t t, int32_t e)
{
    uint32_t ty = fx_type(p);
    if (!is_known(ty, t)) {              /* nothing can be set before its type is known */
        ask(ty, t);
        app_say("READING", "WAIT");
        return 1;
    }
    if (p == ty) {
        fx_turn(p, t, e);
        return 1;
    }
    if (!fx_set(p, t)->n) {              /* this effect has fewer settings, or there is none */
        if (ui.page == B_HOME)
            app_say("NO EFFECT", "HERE");
        return 1;
    }
    if (!is_known(p, t) && *rq_of(p, t)) {     /* asked and not answered yet; after a while, turn anyway */
        app_say("READING", "WAIT");
        return 1;
    }
    return 0;
}

static void knob(uint32_t i, int32_t e, uint32_t fast)
{
    uint32_t n, p = page_now(&n)->k[i], t = ui.trk;
    int32_t v, span;
    if (p == P_NIL || (p == P_VFIX && set.vel_touch))                 /* the fixed level means nothing with Touch */
        return;
    if (p == P_TYPE) {
        type_turn(t, e);
        return;
    }
    if (is_fixed(p, t)) {
        if (p == P_GLS && is_synth(t))
            app_say("GLIDE:", "MONO ONLY");
        return;
    }
    if (p == P_PMODE) {
        pmode_turn(e);
        return;
    }
    if (is_fx(p) && fx_turned(p, t, e))
        return;
    span = p_max(p, t) - p_min(p, t);
    if (span > 64)
        e *= fast < 35u ? (span > 400 ? span / 80 : 5) : fast < 70u ? 2 : 1;
    if (is_deep(p) && deep_wait(p)) {
        app_say("READING", "WAIT");
        return;
    }
    v = clamp(get(p, t) + e, p_min(p, t), p_max(p, t));
    if (is_deep(p))
        v = deep_fix(p, v, e);
    if (p >= P_LWAVE && p <= P_LDEPTH && v != get(p, t) && (p == P_LDEST || (p == P_LDEPTH && v == 0)))
        lfo_release(t);
    if (p == P_MORPH && !ui.morph_on)
        morph_arm();
    if ((PRM[p].fl & F_POINT) && !smp_len) {           /* the sample's length has not been read yet */
        ask_track(t);
        if (smp_empty)
            app_say("NO SAMPLE", "HERE");
        else
            app_say("READING", "WAIT");
        return;
    }
    if (p == P_GLS) {
        put(P_GLT, t, v);
        if (!is_known(P_GLIDE, t) || get(P_GLIDE, t) != (v > 0))
            put(P_GLIDE, t, v > 0);
    } else {
        put(p, t, v);
    }
    switch (p) {                         /* what a local setting triggers */
    case P_LWAVE: case P_LDEST: case P_LSPEED: case P_LDEPTH:
        set.lfo[t][p - P_LWAVE] = (uint8_t)v;
        settings_save_soon();
        break;
    case P_MEM: case P_SCOPE:
        morph_drop();
        break;
    case P_MORPH:
        snap_apply(v);
        break;
    case P_SOLO:
        solo_set(t, v);
        break;
    case P_RECALL:
        if (v && !ui.morph_on)
            morph_arm();
        val[0][P_MORPH] = (int16_t)(v ? 100 : 0);
        snap_apply(v ? 100 : 0);
        break;
    case P_PATT:
        ask(P_BARS, t);                   /* each pattern has its own length */
        break;
    case P_VEL:
        set.vel_touch = (uint8_t)v;
        settings_save_soon();
        break;
    case P_VFIX:
        set.vel_fix = (uint8_t)v;
        settings_save_soon();
        break;
    case P_ALERT:
        set.alert = (uint32_t)v;
        settings_save_soon();
        break;
    case X_ON:
        xon[xl] = v ? 2 : 1;
        break;
    case P_THEME:
        set.theme = (uint8_t)v;
        settings_save_soon();
        break;
    case P_GLOW:
        set.glow = (uint8_t)v;
        settings_save_soon();
        break;
    default:
        break;
    }
    if (ann_on()) {
        char m[48], x[24];
        value_text(p, t, x, 1);
        m[0] = 0;
        text_cat(m, PRM[p].lab);
        text_cat(m, " ");
        text_cat(m, x);
        ann_say(m, 0, ANN_NOW);
    }
}

/* HOME, Mute & FX: the keys mute and choose the tracks. On HOME's other pages, they play */
static uint32_t mute_keys(void) { return ui.page == B_HOME && ui.sub == HOME_MUTE; }
static void mute_toggle(uint32_t t)
{
    put(P_MUTE, t, !get(P_MUTE, t));
    seq_flush(1);                        /* at once: this is playing */
}

static void key_down(uint32_t k, uint32_t vel)
{
    static const uint8_t WK[16] = PLAT_WHITE_KEYS, BK[11] = PLAT_BLACK_KEYS;
    uint32_t i;
    int32_t note;
    ui.used = 1;
    if (oc.t && !oc.both) {              /* OCT held: white 1 to 15, a sound family */
        for (i = 0; i < NFAM; i++)
            if (WK[i] == k && !parts_open())
                fam_choose(i, 0);
        return;
    }
    if (mute_keys()) {                   /* black: the mutes; white 1 to 11: the track */
        for (i = 0; i < 11u; i++)
            if (BK[i] == k)
                mute_toggle(i);
        for (i = 0; i < NT; i++)
            if (WK[i] == k)
                track_set(i);
        return;
    }
    if (ui.page == B_REC) {              /* black: a track; white 1 to 6: a pattern */
        for (i = 0; i < 11u; i++)
            if (BK[i] == k)
                copy_key(0, i);
        for (i = 0; i < 16u; i++)
            if (WK[i] == k)
                copy_key(1, i);
        return;
    }
    if (smp_keys() || kit_keys()) {      /* EDIT on SAMPLER or on a kit: C to F#, the one to edit, played too */
        i = k - SMP_KEY;
        if (k >= SMP_KEY && i < NSMP) {
            if (kit_keys())
                kit_choose(i);
            else
                smp_choose(i + 1u);
            ui.knote[k] = (uint8_t)(SMP_NOTE + i);
            ui.kch[k] = (uint8_t)ui.trk;
            midi_out(0x90u | ui.trk, SMP_NOTE + i, vel ? vel : 1u);
            act_note(ui.trk, SMP_NOTE + i, vel ? vel : 1u);
        }
        return;
    }
    if (op_keys())                       /* EDIT on DX, an operator's page: white 1 to 4, the operator */
        for (i = 0; i < NOP; i++)
            if (WK[i] == k) {
                op_choose(i + 1u);
                return;
            }
    if (layer_keys())                    /* EDIT on a drum or a synth, a layer's page: white 1 to 8, the layer */
        for (i = 0; i < 8u; i++)
            if (WK[i] == k) {
                layer_choose(i);
                return;
            }
    note = clamp((int32_t)(KEY_NOTE + k) + 12 * set.kbd_oct, 0, 127);
    ui.knote[k] = (uint8_t)note;
    ui.kch[k] = (uint8_t)ui.trk;
    ui.last_vel = (uint8_t)(vel ? vel : 1u);
    if (ui.page == B_GLO)                /* the Key velocity page shows it */
        redraw();
    midi_out(0x90u | ui.trk, (uint32_t)note, vel ? vel : 1u);
    act_note(ui.trk, (uint32_t)note, vel ? vel : 1u);
}
static void key_up(uint32_t k)           /* the note ends on the track it started on */
{
    if (ui.knote[k] == 0xFFu)
        return;
    midi_out(0x80u | ui.kch[k], ui.knote[k], 0);
    act_note(ui.kch[k], ui.knote[k], 0);
    ui.knote[k] = 0xFF;
}

static void button_down(uint32_t b)
{
    ui.used = 1;
    switch (b) {
    case B_PLAY:
        ui.playing = !ui.playing;
        if (ui.playing)
            ui.beat = 0;
        else
            act_stop();
        midi_out(ui.playing ? 0xFAu : 0xFCu, 0, 0);
        redraw();
        break;
    case B_REC:                          /* REC: pattern copy (copy.c) */
        copy_rec(1);
        break;
    case B_OCTDN: case B_OCTUP:
        oct_down(b);                     /* the octave, or the sound families (family.c) */
        break;
    default:
        if (b == B_HOME && type_home())
            break;                       /* Track setup: held, it changes the type */
        if (b == B_SAVE || b == B_GLO) {
            ui.hold_t = plat_ms() | 1u;
            ui.hold_b = b;
            ui.hold_open = ui.page == b;
            if (ui.page == b)            /* already open: wait to know whether it is a long press */
                break;
        }
        page_open(b);
        break;
    }
}

static void input(void)
{
    uint32_t now = plat_ms(), btn = plat_buttons(), keys, k;
    int32_t e;
#if PLAT_SMK37
    static const uint8_t WK[16] = PLAT_WHITE_KEYS;
    static uint16_t ext_prev;
    static uint8_t ext_note[10], ext_ch[10];
    static int pb_was, mod_was = -1, ped_was = -1;
    uint64_t k37 = plat_keys37();
    uint32_t pads = plat_pads();
    keys = (uint32_t)((k37 >> 5) & ((1ull << NKEYS) - 1u));
    for (k = 0; k < 16u; k++)
        if (pads >> k & 1u)
            keys |= 1u << WK[k];
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if ((keys & bit) && !(ui.keys & bit)) {
            uint32_t v = set.vel_fix;
            if (set.vel_touch) {
                int pv = 0;
                for (uint32_t p = 0; p < 16u; p++)
                    if (WK[p] == k && (pads >> p & 1u)) { pv = plat_pad_vel((int)p); break; }
                if (!pv) pv = plat_key_vel((int)k + 5);
                if (pv > 0) v = (uint32_t)pv;
            }
            key_down(k, v);
        } else if (!(keys & bit) && (ui.keys & bit)) {
            key_up(k);
        }
    }
    ui.keys = keys;
    /* Outer 10 SMK-37 keys: 0..4 = C3..E3, 32..36 = G#5..C6 */
    {
        uint16_t ext_now = (uint16_t)((k37 & 0x1Fu) | (((k37 >> 32) & 0x1Fu) << 5));
        uint16_t ext_ch_mask = (uint16_t)(ext_now ^ ext_prev);
        ext_prev = ext_now;
        for (uint32_t s = 0; s < 10u; s++) {
            if (!(ext_ch_mask >> s & 1u))
                continue;
            uint32_t kidx = s < 5u ? s : 27u + s;
            if (ext_now >> s & 1u) {
                int32_t note = clamp((int32_t)(KEY_NOTE - 5 + (int32_t)kidx) + 12 * set.kbd_oct, 0, 127);
                uint32_t v = set.vel_fix;
                if (set.vel_touch) {
                    int kv = plat_key_vel((int)kidx);
                    if (kv > 0) v = (uint32_t)kv;
                }
                if (!v) v = 1u;
                ui.used = 1;
                ui.last_vel = (uint8_t)v;
                ext_note[s] = (uint8_t)note;
                ext_ch[s] = (uint8_t)ui.trk;
                if (ui.page == B_GLO)
                    redraw();
                midi_out(0x90u | ui.trk, (uint32_t)note, v);
                act_note(ui.trk, (uint32_t)note, v);
            } else {
                midi_out(0x80u | ext_ch[s], ext_note[s], 0);
                act_note(ext_ch[s], ext_note[s], 0);
            }
        }
    }
    /* Pitch Bend, Mod Wheel & Sustain Pedal */
    {
        int pb = plat_wheel(PLAT_WHEEL_PITCH);
        int mod = plat_wheel(PLAT_WHEEL_MOD);
        int ped = plat_pedal();
        if (pb != pb_was) {
            uint32_t pv = (uint32_t)(pb + 8192);
            if (pv > 16383u) pv = 16383u;
            midi_out(0xE0u | ui.trk, pv & 0x7Fu, (pv >> 7) & 0x7Fu);
            pb_was = pb;
        }
        if (mod != mod_was) {
            midi_out(0xB0u | ui.trk, 1u, (uint32_t)(mod & 0x7Fu));
            mod_was = mod;
        }
        if (ped != ped_was) {
            midi_out(0xB0u | ui.trk, 64u, ped ? 127u : 0u);
            ped_was = ped;
        }
    }
#else
    touch_poll();
    keys = touch_keys();
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if ((keys & bit) && !(ui.keys & bit))
            key_down(k, key_vel(k));
        else if (!(keys & bit) && (ui.keys & bit))
            key_up(k);
    }
    ui.keys = keys;
    keys_run(now);
#endif
    for (k = 0; k < NB; k++)
        if ((btn >> k & 1u) && !(ui.btn >> k & 1u))
            button_down(k);
    ui.btn = btn;
    type_run(now, btn);
    if (cp.rec && !(btn >> B_REC & 1u))
        copy_rec(0);
    oct_run(now, btn);
    if (ui.hold_t) {                     /* SAVE held: store; GLO held: load the project */
        if (!(btn >> ui.hold_b & 1u)) {
            if (ui.hold_open && (int32_t)(now - ui.hold_t) < 800 && ui.page == ui.hold_b)
                page_open(ui.hold_b);    /* a short press on a page already open: the next one */
            ui.hold_t = 0;
        } else if ((int32_t)(now - ui.hold_t) >= 800) {      /* signed: the press can be later than now */
            ui.hold_t = 0;
            if (ui.hold_b == B_SAVE)
                snap_store();
            else if (ui.sub == 0)
                project_load();
        }
    }
    for (k = 0; k < NE; k++) {
        uint32_t fast = now - ui.enc_t[k];
        if ((e = plat_enc((int)k)) == 0)
            continue;
        ui.enc_t[k] = now;
        ui.used = 1;
        if (k == EN_SELECT) {
            track_set((uint32_t)(((int32_t)ui.trk + e) % NT + NT) % NT);
        } else if (k == EN_ALGO) {
            uint32_t n;
            (void)page_now(&n);
            ui.sub = (uint32_t)(((int32_t)ui.sub + e) % (int32_t)n + (int32_t)n) % n;
            redraw();
        } else if (k == EN_PRESET) {
            if (parts_open()) {          /* a kit or the SAMPLER, on another page: EDIT (kit.c) */
            } else if (oc.t && !oc.both)
                fam_turn(e);
            else if (snd_ok())
                snd_choose((uint32_t)clamp(set.snd[ui.trk] + e * (fast < 35u ? 5 : 1), (int32_t)snd_lo(ui.trk), (int32_t)snd_hi(ui.trk)), 120);
        } else {
            knob(k - EN_K1, e, fast);
        }
    }
}

static void lights(void)
{
    static const uint8_t WK[16] = PLAT_WHITE_KEYS, BK[11] = PLAT_BLACK_KEYS;
    uint32_t b = 1u << ui.page, k = 0, dim = 0, mid = 0, i;
    if (ui.playing)
        b |= LED_PLAY_GREEN;
    if (oc.list) {                       /* the sound families */
        for (i = 0; i < NFAM; i++)
            *(i == fam_of(ui.trk) ? &k : &dim) |= 1u << WK[i];
    } else if (mute_keys()) {            /* black lit: the track plays, blinking faintly: muted; white lit: the active track */
        for (i = 0; i < NT; i++) {
            if (!get(P_MUTE, i))
                k |= 1u << BK[i];
            else                         /* half a second a little brighter, half a second at the glow: never off */
                *(plat_ms() / 500u % 2u ? &mid : &dim) |= 1u << BK[i];
            if (i == ui.trk)
                k |= 1u << WK[i];
            else
                dim |= 1u << WK[i];
        }
    } else if (ui.page == B_REC) {
        copy_lights(&k, &dim, WK, BK);
    } else if (smp_keys() || kit_keys()) {             /* lit: the one being edited; dim: the six others */
        for (i = 0; i < NSMP; i++)
            *(i == (kit_keys() ? xl : set.pad - 1u) ? &k : &dim) |= 1u << (SMP_KEY + i);
    } else if (op_keys()) {              /* lit: the operator being edited; dim: the three others */
        k = ui.keys;
        for (i = 0; i < NOP; i++)
            *(i + 1u == dx_op ? &k : &dim) |= 1u << WK[i];
    } else if (layer_keys()) {           /* lit: the layer being edited; dim: the seven others */
        k = ui.keys;
        for (i = 0; i < 8u; i++)
            *(i == xl ? &k : &dim) |= 1u << WK[i];
    } else {
        k = ui.keys;
    }
    plat_lights(b, k, ~b & ((1u << NB) - 1u), dim, set.glow);
    plat_lights_mid(0, mid);
#if PLAT_SMK37
    for (i = 0; i < 16u; i++) {
        uint32_t m = 1u << WK[i];
        uint32_t rgb = 0u;
        if (k & m)
            rgb = ui.page == B_REC ? 0xFF3030u : 0xF06838u;
        else if (mid & m)
            rgb = 0x38D8FFu;
        else if (dim & m)
            rgb = 0x1A222Eu;
        plat_pad_rgb((int)i, rgb);
    }
#endif
}

static void title_cat(char *d, const char *s)          /* a page's title; #: the DX operator or the layer being edited */
{
    while (*d)
        d++;
    for (; *s; s++)
        *d++ = *s == '#' ? (char)('1' + (ui.trk == DX_TRK ? dx_op - 1u : xl)) : *s;
    *d = 0;
}

#include "screen.c"
#include "boot.c"
static int bt_on(void) { return bt.on; }

/* ------------------------------------------------------- fm1-base hooks --- */
void app_init(void)
{
    uint32_t t, p;
    settings_load();
    for (t = 0; t < NT; t++) {
        for (p = 0; p < NP; p++)
            val[t][p] = PRM[p].def;
        for (p = 0; p < 4u; p++)
            val[t][P_LWAVE + p] = set.lfo[t][p];
        ui.lfo_out[t] = -1;
    }
    val[0][P_GLOW] = set.glow;
    val[0][P_THEME] = set.theme;
    val[0][P_VEL] = set.vel_touch;
    val[0][P_VFIX] = set.vel_fix;
    val[0][P_ALERT] = (int16_t)set.alert;
    for (p = 0; p < NKEYS; p++)
        ui.knote[p] = 0xFF;
    ui.trk = set.track;
    ui.page = B_HOME;
    deep_forget();
}
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)      /* the FM-1 makes no sound */
{
    uint32_t i;
    (void)master_q12;
    for (i = 0; i < 2u * n; i++)
        lr[i] = 0;
}
void app_panic(void) {}
void app_ui_init(void)
{
    boot_start();
    redraw();
}

static void pump(void)                   /* what runs on every pass */
{
    uint32_t now = plat_ms();
#ifdef PLAT_HOST
    if (fk_on())
        fk_run();
#endif
    lk_run(now);
    midi_in();
    input();
    link_run(now);
    copy_run(now);
    if (ui.snd_t && (int32_t)(now - ui.snd_t) >= 0) {
        ui.snd_t = 0;
        sound_send(ui.trk);
    }
    lfo_run(now);
    seq_flush(24);
}
void app_input_only(void) { pump(); }

void app_frame(void)
{
    uint32_t now, tick, n;
    pump();
    master_run(plat_ms());
    lights();
    now = plat_ms();
    bat_run(now);
    ub_run(now);
    tick = act_run(now);
    if (ann_on() && ann_where()) {
        uint32_t n;
        char t[64];
        t[0] = 0;
        text_cat(t, TRK[ui.trk].name);
        text_cat(t, type_tag(ui.trk));
        text_cat(t, ". ");
        title_cat(t, page_now(&n)->title);
        ann_say(t, 0, ANN_NOW);
    }
    ann_tick(now);
    if (ui.save_t && (int32_t)(now - ui.save_t) >= 0 && !ui.playing)     /* no flash writes while playing */
        (void)settings_save();
    if (cp.say_until && now >= cp.say_until) {
        cp.say_until = 0;
        redraw();
    }
    if (ui.msg_until && now >= ui.msg_until) {
        ui.msg_until = 0;
        redraw();
    }
    if (bt.on && !ui.used) {
        boot_draw();
        if (pop.until)
            pop.until = now + POP_MS;    /* connected meanwhile: said after it */
        return;
    }
    bt.on = 0;
    if (rd.soft && (int32_t)(now - rd.soft) >= 0) {
        rd.soft = 0;
        redraw();
    }
    if (ui.redraw) {
        ui.redraw = 0;
        draw();
    } else if (tick && !pop.until && page_now(&n)->g == G_TRACKS && !oc.list) {
        act_draw();
    }
    ban_run(now);
}

#ifdef PLAT_HOST
/* for the test scripts: track, page, sub, linked, playing, boot, mN and sN (mute and solo of track N, 1..11), kN (value of knob N, 1..4),
 * aN (activity bar of track N on screen, in quarters: 0 empty, 4 full) */
int app_expect(const char *what, int *got)
{
    uint32_t n;
    if (!strcmp(what, "sqfit")) {        /* EDIT: the pages whose title would touch the squares */
        static const page_t *const PP[2] = {PG_SYNTH, PG_DRUM};
        static const uint32_t PN[2] = {sizeof PG_SYNTH / sizeof PG_SYNTH[0], sizeof PG_DRUM / sizeof PG_DRUM[0]};
        uint32_t i, k, c;
        *got = 0;
        for (k = 0; k < 2u; k++)
            for (i = 0; i < PN[k]; i++) {
                char b[48] = "";
                int32_t w;
                title_cat(b, PP[k][i].title);
                w = text_w(&FONT_S, b);
                c = NSEC;
                if (232 - (int32_t)c * 11 < 8 + w + 4) {
                    (*got)++;
                    printf("  %s: %d wide, %u squares, %d too much\n", b, (int)w, (unsigned)c, (int)(12 + w - 232 + (int32_t)c * 11));
                }
            }
    } else if (!strcmp(what, "fxfit")) {        /* Mute & FX: the effects whose name would touch the page's title */
        uint32_t i;
        *got = 0;
        for (i = 0; i < NFX; i++)
            *got += 226 - 33 - text_w(&FONT_XS, FXL[i].name) < 8 + text_w(&FONT_S, PG_HOME[HOME_MUTE].title) + 4;
    } else if (!strcmp(what, "unread"))         /* fake.c: settings not read, or wrong */
        *got = fk_count(0);
    else if (!strcmp(what, "wrong"))
        *got = fk_count(1);
    else if (!strcmp(what, "track"))
        *got = (int)ui.trk + 1;
    else if (!strcmp(what, "type"))      /* 1 drum, 2 synth, 3 kit, 4 DX, 5 sampler, 0: not read */
        *got = (int)type_of(ui.trk);
    else if (!strcmp(what, "retypes"))   /* how many changes of type the simulated SEQTRAK was sent */
        *got = (int)fk.retypes;
    else if (!strcmp(what, "typepick"))  /* the type proposed, or on its way */
        *got = ty.pick;
    else if (!strcmp(what, "page"))
        *got = (int)ui.page;
    else if (!strcmp(what, "sub"))
        *got = (int)ui.sub;
    else if (!strcmp(what, "linked"))
        *got = linked();
    else if (!strcmp(what, "link"))      /* the link in use: 0 USB, 1 Bluetooth */
        *got = (int)lk;
    else if (!strcmp(what, "bt_drop"))   /* the Bluetooth link is lost */
        plat_ble_disconnect(), *got = 1;
    else if (!strcmp(what, "banner"))    /* how to connect: no SEQTRAK */
        *got = !link_up();
    else if (!strcmp(what, "popup"))
        *got = pop.until != 0u;
    else if (!strcmp(what, "vol"))       /* the master volume in use */
        *got = mv.cur[mv.plug == 1];
    else if (!strcmp(what, "pvol"))
        *got = get(P_PVOL, 0);
    else if (!strcmp(what, "pastes"))
        *got = (int)cp.pastes;
    else if (!strcmp(what, "copysrc"))   /* 10 x track + pattern, both from 1; 0: none */
        *got = cp.have ? 10 * (cp.st + 1) + cp.sp + 1 : 0;
    else if (!strcmp(what, "fam"))       /* the active track's sound family, 1..15 */
        *got = (int)fam_of(ui.trk) + 1;
    else if (!strcmp(what, "snd"))       /* the sound's place in its type's list, from 1 */
        *got = set.snd[ui.trk] - (int)snd_lo(ui.trk) + 1;
    else if (!strcmp(what, "famlist"))
        *got = oc.list;
    else if (!strcmp(what, "oct"))
        *got = set.kbd_oct;
    else if (!strcmp(what, "sample"))    /* the sample being edited, 1..7 */
        *got = set.pad;
    else if (!strcmp(what, "op"))        /* DX: the operator being edited, 1..4 */
        *got = dx_op;
    else if (!strcmp(what, "layer"))     /* EDIT on drums and synths: the layer being edited, 1..8 */
        *got = xl + 1;
    else if (!strcmp(what, "sec"))       /* its group of pages, from 1 */
        *got = SEC_OF(page_now(&n));
    else if (what[0] == 'x' && strlen(what) == 7u) {            /* x304415: what the simulated SEQTRAK was last told at 30 44 15 */
        uint32_t i, a = (uint32_t)strtoul(what + 1, 0, 16);
        *got = -1;
        for (i = 0; i < fk.n; i++)
            if (fk.st[i].a == a)
                *got = (int)fk.st[i].v;
    } else if (!strcmp(what, "fxt")) {     /* the effect on screen: the two bytes of its type as one number, -1: not known */
        uint32_t p = page_now(&n)->k[0];
        *got = is_fx(p) && is_known(p, ui.trk) ? (int)fx_code((uint32_t)get(p, ui.trk)) : -1;
    } else if (!strcmp(what, "batt"))      /* the SEQTRAK's battery, -1: not read */
        *got = bat.sq;
    else if (!strcmp(what, "usbtries"))  /* times the FM-1 left the bus and came back */
        *got = (int)ub.tries;
    else if (!strcmp(what, "battdir"))   /* 1: it charges, -1: it runs down */
        *got = bat.dir;
    else if (!strcmp(what, "battleft"))  /* minutes left, -1: not known */
        *got = bat_left(plat_ms());
    else if (!strcmp(what, "bars"))      /* the FM-1's */
        *got = bat.fm;
    else if (!strcmp(what, "message"))
        *got = ui.msg_until != 0;
    else if (!strcmp(what, "tight")) {   /* the top bar: names and texts at their right that touch, seen since power-on or possible on EDIT */
        uint32_t t, i;
        *got = head_tight;
        for (t = 0; t < NT; t++)
            for (i = 1; i < sizeof SEC / sizeof SEC[0] && deep_trk(t); i++) {
                char b[48] = "";
                sec_text(b, t, i);
                *got += 171 - 15 - text_w(&FONT_XS, b) < 8 + name_w(t) + 5;
            }
    }
    else if (!strcmp(what, "boot"))
        *got = bt.on;
    else if (!strcmp(what, "playing"))
        *got = ui.playing;
    else if (what[0] == 's' && what[1] >= '1' && what[1] <= '9')
        *got = get(P_SOLO, (uint32_t)atoi(what + 1) - 1u);
    else if (what[0] == 'm' && what[1] >= '1' && what[1] <= '9')
        *got = get(P_MUTE, (uint32_t)atoi(what + 1) - 1u);
    else if (what[0] == 'a' && what[1] >= '1' && what[1] <= '9')
        *got = (act.shown[(uint32_t)atoi(what + 1) - 1u] + ACT_H / 4 - 1) / (ACT_H / 4);
    else if (what[0] == 'k' && what[1] >= '1' && what[1] <= '4')
        *got = get(page_now(&n)->k[what[1] - '1'], ui.trk);
    else
        return 0;
    return 1;
}
#endif
