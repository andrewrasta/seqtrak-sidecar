/* SPDX-License-Identifier: MPL-2.0 */
/* The dialogue with the SEQTRAK. CC for the sound, SysEx for the rest (SEQTRAK Data List, MIDI Data Format):
 *   change a parameter     F0 43 10 7F 1C 0C ah am al dd.. F7
 *   request it             F0 43 30 7F 1C 0C ah am al F7   (the SEQTRAK answers with a change)
 * Out of the box the SEQTRAK sends notes over USB, but neither CC nor SysEx: link_hello turns that on. */


static uint32_t link_seen;               /* the last time the SEQTRAK spoke SysEx (0: never) */
static uint32_t link_id, hello_t;
static uint32_t smp_len;                 /* SAMPLER: the length of the sample being edited, 0: not read */
static uint8_t smp_empty;                /* 1: that slot has no sample */
static uint8_t dx_op = 1;                /* DX: the operator being edited, 1 to 4 */
#define NOP 4u
#define NSMP 7u                          /* SAMPLER's samples */
#define SMP_NOTE 60u                     /* the note that plays sample 1, the others follow by semitones. Yamaha does not say:
                                          * a user's report (Gearspace: sample 3 on D4, 7 on F#4). To check on a SEQTRAK */
#define SNAME 21u
static char smp_name[NSMP][SNAME + 1u];  /* their names, read one character at a time */
static uint32_t smp_snd[NSMP];           /* the sound PRESETS last chose for each, plus 1 (0: none) */
static void smp_want(void);
static void smp_forget(uint32_t e)       /* another sample in slot e, 0 to 6 */
{
    smp_name[e][0] = 0;
    if (e + 1u == set.pad)
        smp_want();
}

#ifdef PLAT_HOST
static int fk_on(void);
static void fk_midi(uint32_t st, uint32_t d1, uint32_t d2);
static void fk_sysex(const uint8_t *f, uint32_t n);
#endif
static void midi_out(uint32_t st, uint32_t d1, uint32_t d2)
{
#ifdef PLAT_HOST
    if (fk_on())
        fk_midi(st, d1, d2);
#endif
    uint32_t cin = st >= 0xF8u ? 0xFu : st >> 4;
    uint32_t dst = link_to();
#if PLAT_SMK37
    if (dst == TO_USB)
        dst |= TO_TRS;
#endif
    plat_midi_send(cin | st << 8 | (d1 & 0x7Fu) << 16 | (d2 & 0x7Fu) << 24, dst);
}

static int sysex_out(const uint8_t *f, uint32_t n)     /* F0 .. F7; 0: sent */
{
    uint32_t i;
#ifdef PLAT_HOST
    if (fk_on()) {
        fk_sysex(f, n);
        return 0;
    }
#endif
    if (lk == L_USB)
        return plat_sysex_room() >= n + 3u ? plat_sysex_send(f, n) : -1;
    if (plat_midi_out_room(link_to()) < n / 3u + 2u)
        return -1;
    for (i = 0; i < n; i += 3u) {        /* over Bluetooth: USB-MIDI packets, one by one */
        uint32_t left = n - i, cin = left > 3u ? 4u : 4u + left;
        plat_midi_send(cin | (uint32_t)f[i] << 8 | (left > 1u ? (uint32_t)f[i + 1u] << 16 : 0u) |
                           (left > 2u ? (uint32_t)f[i + 2u] << 24 : 0u), link_to());
    }
    return 0;
}

static int sx_write(uint32_t addr, const uint8_t *d, uint32_t n)
{
    uint8_t f[16] = {0xF0, 0x43, 0x10, 0x7F, 0x1C, 0x0C, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8 & 0x7Fu), (uint8_t)(addr & 0x7Fu)};
    uint32_t i;
    for (i = 0; i < n; i++)
        f[9u + i] = d[i] & 0x7Fu;
    f[9u + n] = 0xF7;
    return sysex_out(f, 10u + n);
}
static int sx_ask(uint32_t addr)
{
    uint8_t f[10] = {0xF0, 0x43, 0x30, 0x7F, 0x1C, 0x0C, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8 & 0x7Fu), (uint8_t)(addr & 0x7Fu), 0xF7};
    return sysex_out(f, sizeof f);
}

static uint8_t xl;
static void type_learned(uint32_t t, uint32_t was);
static void kit_send(uint32_t t);        /* kit.c */
static void kit_heard(uint32_t t, uint32_t e, uint32_t n);
static void deep_forget(void);
static int deep_flush(void);
static void ask(uint32_t p, uint32_t t);          /* read.c */
static void ask_track(uint32_t t);
static void rd_check(uint32_t p, uint32_t t);
static void rd_loading(uint32_t trks, uint32_t ms);
static void rd_answer(uint32_t a);
static void rd_hold(uint32_t ms);
static int read_sysex(uint32_t a, const uint8_t *d, uint32_t n);
static void redraw_soon(void);
static void rq_name_done(uint32_t t);
static uint32_t sx_ms;                   /* the last change sent: they go out 2 ms apart, as Yamaha's app does */
static uint32_t sx_burst;                /* 1: all at once, before leaving a layer, an operator, a sample */
static int deep_sysex(uint32_t a, const uint8_t *d, uint32_t len);
/* a parameter's address for a track: the part nibble, the sample, the layer, the pattern */
/* a kit keeps these for each of its seven sounds, and the CCs of a drum track do not reach them. Read on a SEQTRAK while its own
 * knobs were turned (tools/kit_probe.py). Cutoff, resonance, reverb and delay stay the track's, by CC. 0: not one of them */
static uint32_t type_of(uint32_t t);
static uint32_t kit_addr(uint32_t p, uint32_t t)
{
    uint32_t a = p == P_PITCH ? 0x41004Fu : p == P_ATT ? 0x410033u : p == P_DEC ? 0x410035u : p == P_EQL ? 0x420036u : p == P_EQH ? 0x420039u : 0u;
    return a && type_of(t) == 3u ? a | (uint32_t)xl << 12 | t << 8 : 0u;
}
static uint32_t prm_addr(uint32_t p, uint32_t t, uint32_t base)
{
    const param_t *q = &PRM[p];
    if (kit_addr(p, t))
        return kit_addr(p, t);
    if (is_fx(p))
        return fx_addr(p, t, fx_nth(p) ? fx_set(p, t)->n : 0u);
    if (q->fl & F_PAD)
        return (base | (set.pad - 1u) << 12) + (p == P_SDEC && get(P_SGATE, t) ? 3u : 0u);
        /* 50 eA xx, 41 eA xx: e = 0 to 6. The decay of a sample in Gate mode is its release (41 eA 37) */
    if (q->fl & F_DX)
        return base;                                   /* 48 09 xx */
    if (q->fl & F_OP)
        return base | (dx_op - 1u) << 12;              /* 49 o9 xx: o = 0 to 3 */
    if (q->fl & F_PART)
        base += t << 8;
    if (q->fl & F_ELM)
        return base | (uint32_t)xl << 12;              /* 41 ep xx, 42 ep xx: e = 0 to 7 */
    if (p == P_BARS)
        base += 2u * (uint32_t)get(P_PATT, t);
    if (TRK[t].type == T_DX && p == P_ATT)
        base = 0x311001u + (t << 8);                   /* DX: the carriers' attack and decay */
    if (TRK[t].type == T_DX && p == P_DEC)
        base = 0x311002u + (t << 8);
    if (ttype(t) == T_SYNTH && p == P_DEC)
        base = 0x311000u + (t << 8);
    return base;
}

static uint32_t type_of(uint32_t t)       /* the SEQTRAK's number for a track's type, 0: not read */
{
    static const uint8_t TY[] = {[T_DRUM] = 0, [T_SYNTH] = 2, [T_DX] = 4, [T_SMP] = 5};
    return TRK[t].type != T_DRUM ? TY[TRK[t].type] : is_known(P_TYPE, t) ? (uint32_t)get(P_TYPE, t) : 0u;
}
static int is_synth(uint32_t t) { return type_of(t) == 2u || type_of(t) == 4u; }      /* also a drum track turned into one */
/* shown, but nothing to turn: the type of a track that is not a drum, the voice and the glide of a track that is not a synth, and the glide outside Mono */
static int is_fixed(uint32_t p, uint32_t t)
{
    return (p == P_TYPE && TRK[t].type != T_DRUM) || ((p == P_MODE || p == P_GLS) && !is_synth(t)) || (p == P_GLS && is_known(P_MODE, t) && get(P_MODE, t));
}

/* does this parameter exist for this track type? */
static int applies(uint32_t p, uint32_t t)
{
    uint32_t y = ttype(t);
    if (is_fx(p) && fx_nth(p))
        return fx_set(p, t)->n != 0;                   /* none before the type is known */
    if (p == P_TYPE)
        return TRK[t].type == T_DRUM;                  /* the others only have one */
    if (p == P_PITCH)
        return y != T_SMP;                             /* P_SPIT: each sample's own */
    if (p == P_MODE)
        return 1;
    if ((p > P_MODE && p <= P_OCT) || p == P_GLS)
        return is_synth(t);
    if (p >= P_ALGO && p <= P_EL4)
        return y == T_DX;
    if (p >= P_START && p <= P_PDT)
        return y == T_SMP;
    if (p >= P_ARP && p <= P_AQS)
        return y == T_SYNTH || y == T_DX;
    return 1;
}

static int readable(uint32_t p, uint32_t t)            /* can its value be read? SAMPLER's EQ is each sample's own */
{
    return PRM[p].rb && applies(p, t) && !(TRK[t].type == T_SMP && (p == P_EQL || p == P_EQH));
}

static int send_cc(uint32_t p, uint32_t t, int32_t v)
{
    uint32_t ch = PRM[p].fl & F_GLOB ? 0u : t, d = (uint32_t)v;
    if (p == P_MUTE || p == P_SUST)
        d = v ? 127u : 0u;
    if (p == P_SOLO)
        d = v ? t + 1u : 0u;                           /* solo carries the track number */
    if (!cc_room())
        return 0;
    midi_out(0xB0u | ch, PRM[p].a, d);
    return 1;
}

static int send_sx(uint32_t p, uint32_t t, int32_t v)
{
    const param_t *q = &PRM[p];
    uint32_t a = prm_addr(p, t, p == P_PITCH ? q->rb : q->a), n = 1, now = plat_ms();
    uint8_t d[4];
    if (now - sx_ms < 2u && !sx_burst)
        return 0;
    if (q->fl & F_POINT) {                             /* 24 bits as 4 x 7, in proportion to the length read */
        uint32_t x = smp_len / 100u * (uint32_t)v + smp_len % 100u * (uint32_t)v / 100u;
        if (!smp_len)
            return 1;
        if (p == P_END)
            x |= 0xFu;
        if (p == P_LLEN && x < 0x50u)
            x = 0x50u;
        d[0] = (uint8_t)(x >> 21 & 7u);
        d[1] = (uint8_t)(x >> 14 & 0x7Fu);
        d[2] = (uint8_t)(x >> 7 & 0x7Fu);
        d[3] = (uint8_t)(x & 0x7Fu);
        n = 4;
    } else if (q->fl & F_SIZE2) {
        uint32_t x = is_fx(p) && !fx_nth(p) ? fx_code((uint32_t)v) : (uint32_t)(v + q->bias), w = p == X_DETU ? 4u : 7u;               /* Detune: two halves of a byte */
        d[0] = (uint8_t)(x >> w & 0x7Fu);
        d[1] = (uint8_t)(x & ((1u << w) - 1u));
        n = 2;
    } else {
        d[0] = (uint8_t)((v + q->bias) & 0x7F);
    }
    if (p == P_SDEC && !get(P_SGATE, t) && sx_write(a + 1u, d, n))      /* Trigger mode: decay 1 and decay 2 */
        return 0;
    if (is_fx(p) && fx_nth(p) && fx_set(p, t)->n2) {   /* two that go together: a delay's two times, or a filter's cutoff, and only wet */
        uint8_t w[2] = {0, 127};
        if (sx_write(fx_addr(p, t, fx_set(p, t)->n2), fx_set(p, t)->n2 == 10u ? w : d, 2))
            return 0;
    }
    sx_ms = now;
    if (sx_write(a, d, n))
        return 0;
    if (is_fx(p) && !fx_nth(p)) {        /* another effect: its settings once it is loaded */
        rd_hold(250);
        fx_ask(p, t);
    }
    return 1;
}

#define FILT_RAW 1024                    /* added to what is read back, to tell it from a CC */
static struct { int16_t raw; uint8_t own; } filt[NT][2];               /* own: a knob set it, the next answer goes with it (filt_same) */
static int is_filt(uint32_t p) { return p == P_CUT || p == P_RES; }
/* CC 25 is the drums' pitch. The same setting of a synth or of DX, Note Shift, only has an address */
static int by_cc(uint32_t p, uint32_t t) { return PRM[p].kind == K_CC && !(p == P_PITCH && ttype(t) != T_DRUM) && !kit_addr(p, t); }
/* changed values go out, only the latest when a knob moves fast; mutes first */
static void seq_flush(uint32_t max)
{
    static uint32_t at;
    uint32_t i, t, p, now = plat_ms();
    if (!linked())
        return;
    for (t = 0; t < NT; t++)
        if (dirty[t][P_MUTE] && send_cc(P_MUTE, t, val[t][P_MUTE])) {
            dirty[t][P_MUTE] = 0;
            sent_at[t][P_MUTE] = now;
            rd_check(P_MUTE, t);
        }
    if (!deep_flush())
        return;
    for (i = 0; i < NT * NP && max; i++, at = (at + 1u) % (NT * NP)) {
        t = at / NP;
        p = at % NP;
        if (!dirty[t][p] || (is_fx(p) && !fx_nth(p) && (int32_t)(now - fx_at) < 0))
            continue;
        if (by_cc(p, t) ? !send_cc(p, t, val[t][p]) : !send_sx(p, t, val[t][p]))
            return;                                    /* no more room: next pass */
        dirty[t][p] = 0;
        sent_at[t][p] = now;
        if (is_filt(p))
            filt[t][p == P_RES].own = 1;
        rd_check(p, t);
        max--;
    }
}

/* ---------------------------------------------------------- sounds, project --- */
static void bank_pc(uint32_t t, uint32_t msb, uint32_t n)
{
    midi_out(0xB0u | t, 0, msb);
    midi_out(0xB0u | t, 32, n >> 7);
    midi_out(0xC0u | t, n & 0x7Fu, 0);
}
static void forget_sound(uint32_t t)     /* another sound: its settings are no longer known */
{
    uint32_t p;
    for (p = P_REV; p <= P_FX3; p++)     /* its effect too */
        if (!(PRM[p].fl & F_GLOB) && p != P_MUTE && p != P_SOLO) {
            known[t][p] = 0;
            dirty[t][p] = 0;
        }
    if (t == ui.trk)
        deep_forget();
}
static void sound_send(uint32_t t)       /* sounds 63/x, samples 62/x, a kit's 32 to 38/x, 128 per bank */
{
    if (type_of(t) == 3u)
        kit_send(t);
    else if (TRK[t].type == T_SMP)
        bank_pc(set.pad - 1u, 62, set.snd[t]);         /* bank 62: the channel is the sample, not the track */
    else
        bank_pc(t, 63, set.snd[t]);
    forget_sound(t);
    if (TRK[t].type == T_SMP) {
        smp_len = 0;
        smp_empty = 0;
        smp_forget(set.pad - 1u);
    }
    ask_track(t);
    rd_loading(1u << t, 150);                        /* time for it to load */
}
/* Cutoff and resonance go out as CC 74 and 71, 0 to 127, and are read back in the filter's own units: 0 to 512, 0 to 127 with 16 in the
 * middle. How the SEQTRAK turns one into the other is not documented, so the value set by a knob, here or there, is kept as it
 * is, with what the SEQTRAK then answers (raw). Only another answer, so a real change, is converted. */
static int32_t filt_conv(uint32_t p, int32_t x)
{
    int32_t mid = p == P_CUT ? 256 : 16, top = p == P_CUT ? 512 : 127;
    return clamp(x <= mid ? x * 64 / mid : 64 + ((x - mid) * 63 + (top - mid) / 2) / (top - mid), 0, 127);
}
static int filt_same(uint32_t p, uint32_t t, int32_t x)                /* 1: nothing new, the value on screen stays */
{
    uint32_t k = p == P_RES, same = known[t][p] && (filt[t][k].own || filt[t][k].raw == x);
    filt[t][k].raw = (int16_t)x;
    filt[t][k].own = 0;
    return (int)same;
}
static void learn(uint32_t p, uint32_t t, int32_t v)   /* a value coming from the SEQTRAK */
{
    uint32_t s = slot(p, t), was;
    if (known[s][p] && get(P_LDEPTH, t) && LFO_DEST[get(P_LDEST, t)] == p)
        return;                          /* the FM-1's LFO moves it: not the knob's value */
    if (dirty[s][p] || (sent_at[s][p] && plat_ms() - sent_at[s][p] < 400u))
        return;                          /* it is being turned right now: this is an echo */
    if (is_filt(p) && v >= FILT_RAW) {
        v -= FILT_RAW;
        if (filt_same(p, t, v))
            return;
        v = filt_conv(p, v);
    } else if (is_filt(p)) {
        filt[t][p == P_RES].own = 1;     /* its CC: exact */
    }
    if (is_fx(p) && !fx_nth(p)) {        /* a type's two bytes */
        v = (int32_t)fx_find(p, (uint32_t)v);
        if (!known[s][p] || val[s][p] != v) {
            fx_forget(p, t);
            val[s][p] = (int16_t)v;
            known[s][p] = 1;
            fx_ask(p, t);
            redraw_soon();
        }
        return;
    }
    v = clamp(v, p_min(p, t), p_max(p, t));
    if (known[s][p] && val[s][p] == v)
        return;
    was = known[s][p] ? (uint32_t)val[s][p] : 0u;
    val[s][p] = (int16_t)v;
    known[s][p] = 1;
    if (p == P_TYPE)
        type_learned(t, was);            /* type.c */
    if (p == P_PATT)
        ask(P_BARS, t);
    redraw_soon();
}

static int copy_sysex(uint32_t a, const uint8_t *d, uint32_t n);
static int type_sysex(uint32_t a, const uint8_t *d, uint32_t n);
static int master_sysex(uint32_t a, const uint8_t *d, uint32_t n);
static int sx_in(const uint8_t *p, uint32_t n)         /* the bytes between F0 and F7 */
{
    uint32_t a, k, t, len, x = 0, i;
    const uint8_t *d = p + 8;
    if (n < 9u || p[0] != 0x43u || (p[1] & 0x70u) != 0x10u || p[2] != 0x7Fu || p[3] != 0x1Cu || p[4] != 0x0Cu)
        return 0;
    link_seen = plat_ms() | 1u;
    a = (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
    len = n - 8u;
    rd_answer(a);
    if (read_sysex(a, d, len) || fam_sysex(a, d, len) || type_sysex(a, d, len) || copy_sysex(a, d, len) || master_sysex(a, d, len))
        return 1;
    t = p[6] & 0x0Fu;
    if (p[5] == 1u && (p[6] & 0x70u) == 0x10u && t < NT && p[7] == 0x35u && len > 1u) {    /* the sound's name: groups of */
        char old[sizeof ui.name[0]];
        for (i = 0; i < sizeof old; i++)
            old[i] = ui.name[t][i];
        for (i = 0, k = 0; i < len && k < 24u; i++)            /* 8, the first holding the seven others' top bits */
            if (i % 8u)
                ui.name[t][k++] = d[i] >= 32u && d[i] < 127u ? (char)d[i] : (d[i] ? '?' : 0);
        ui.name[t][k] = 0;
        for (i = 0; old[i] && old[i] == ui.name[t][i]; i++) {}
        if (old[i] == ui.name[t][i])
            return 1;
        if (old[0] && !(ui.snd_t && t == ui.trk)) {    /* another sound since: its settings too */
            forget_sound(t);
            ask_track(t);
            rq_name_done(t);
        }
        redraw_soon();
        return 1;
    }
    if (p[5] == 0x50u && t == 10u && (p[6] >> 4) < NSMP && p[7] < 24u) {   /* a sample's name */
        char *w = smp_name[p[6] >> 4];
        for (i = 0; i < len && p[7] + i < 24u; i++) {
            k = p[7] + i;
            if (k % 8u)
                w[k / 8u * 7u + k % 8u - 1u] = d[i] >= 32u && d[i] < 127u ? (char)d[i] : (d[i] ? '?' : 0);
        }
        redraw_soon();
        return 1;
    }
    (void)deep_sysex(a, d, len);         /* some addresses are in both lists: a drum's pitch and decay */
    for (k = 1; k < NP; k++) {
        const param_t *q = &PRM[k];
        uint32_t tr = q->fl & F_PART ? t : q->fl & F_PAD ? 10u : q->fl & (F_DX | F_OP) ? 9u : 0u;
        if (!q->rb || tr >= NT || !readable(k, tr) || prm_addr(k, tr, q->rb) != a)
            continue;
        if (q->fl & F_POINT) {
            if (len < 4u)
                return 1;
            x = (uint32_t)(d[0] & 7u) << 21 | (uint32_t)d[1] << 14 | (uint32_t)d[2] << 7 | d[3];
            if (k == P_END && !smp_len && x) {
                smp_len = x;             /* 100 % = the end found when the sample was read */
                smp_empty = 0;
                ask(P_START, 10);
                ask(P_LLEN, 10);
            }
            if (k == P_END && !x) {      /* an empty slot */
                smp_empty = 1;
                redraw();
            }
            if (smp_len)
                learn(k, tr, (int32_t)((x / 16u * 100u + smp_len / 32u) / (smp_len / 16u + 1u)));
            return 1;
        }
        x = q->fl & F_SIZE2 && len >= 2u ? (uint32_t)d[0] << 7 | d[1] : d[0];
        if (k == P_MUTE)
            x = x != 0;
        x -= q->kind == K_SX ? (uint32_t)(int32_t)q->bias : 0u;
        if (is_filt(k))
            x += FILT_RAW;               /* read back, not a CC */
        if (k == P_SGATE && (int32_t)x != get(k, tr)) {        /* its decay is at another address */
            known[10][P_SDEC] = 0;
            ask(P_SDEC, 10);
        }
        learn(k, tr, (int32_t)x);
        return 1;
    }
    return 1;
}

static void midi_msg(uint32_t pkt)
{
    uint32_t st = pkt >> 8 & 0xFFu, d1 = pkt >> 16 & 0x7Fu, d2 = pkt >> 24 & 0x7Fu, t = st & 0x0Fu, p;
    static uint8_t msb[16], lsb[16];
    if (st == 0xF8u) {                   /* the SEQTRAK's clock: 24 per quarter note */
        ui.clk_t = plat_ms() | 1u;
        ui.beat += 1.0f / 24.0f;
    } else if (st == 0xFAu || st == 0xFBu || st == 0xFCu) {
        ui.playing = st != 0xFCu;
        if (st == 0xFAu)
            ui.beat = 0;
        if (st == 0xFCu)
            act_stop();
        redraw();
    } else if (((st & 0xF0u) == 0x90u || (st & 0xF0u) == 0x80u) && t < NT) {
        act_note(t, d1, (st & 0xF0u) == 0x90u ? d2 : 0u);
    } else if ((st & 0xF0u) == 0xB0u && t < NT) {
        if (d1 == 120u || d1 == 123u) {
            act_release(t);              /* all sound off, all notes off */
        } else if (d1 == 0u) {
            msb[t] = (uint8_t)d2;
        } else if (d1 == 32u) {
            lsb[t] = (uint8_t)d2;
        } else {
            for (p = 1; p < NP; p++)
                if (by_cc(p, t) && PRM[p].a == d1 && (!(PRM[p].fl & F_GLOB) || t == 0) && applies(p, t)) {
                    if (p == P_MUTE)
                        d2 = d2 >= 64u;
                    if (p != P_SOLO && !(get(P_LDEPTH, t) && LFO_DEST[get(P_LDEST, t)] == p))
                        learn(p, t, (int32_t)d2);
                }
        }
    } else if ((st & 0xF0u) == 0xC0u && t < NT && msb[t] >= 32u && msb[t] <= 38u) {
        kit_heard(msb[t] - 32u, t, (uint32_t)lsb[t] << 7 | d1);
    } else if ((st & 0xF0u) == 0xC0u && t < NT && (msb[t] == 63u || (msb[t] == 62u && t < NSMP))) {
        uint32_t n = (uint32_t)lsb[t] << 7 | d1;       /* a sound chosen on the SEQTRAK */
        if (msb[t] == 62u) {             /* bank 62: a sample, the channel says which */
            smp_forget(t);
            smp_snd[t] = n + 1u;
            if (t != set.pad - 1u)
                return;
            t = 10;
        } else if (TRK[t].type == T_SMP)
            return;
        if (n >= snd_lo(t) && n <= snd_hi(t) && type_of(t) != 3u && !ui.snd_t) {
            set.snd[t] = (uint16_t)n;
            snd_heard(t);
            ui.name[t][0] = 0;
            forget_sound(t);
            ask_track(t);
            rd_loading(1u << t, 150);
            redraw();
        }
    }
}

static void midi_raw(uint32_t pkt)       /* over Bluetooth: raw packets, SysEx included */
{
    static uint8_t sx[160];
    static uint32_t sn;
    uint32_t cin = pkt & 0x0Fu, i, n;
    if (cin >= 4u && cin <= 7u && (cin != 5u || sn)) {
        n = cin == 4u ? 3u : cin - 4u;
        for (i = 0; i < n; i++) {
            uint8_t b = (uint8_t)(pkt >> (8u + 8u * i));
            if (b == 0xF0u)
                sn = 0;
            if (sn < sizeof sx)
                sx[sn++] = b;
        }
        if (cin != 4u) {
            if (sn > 2u && sx[0] == 0xF0u && sx[sn - 1u] == 0xF7u)
                (void)sx_in(sx + 1, sn - 2u);
            sn = 0;
        }
    } else {
        midi_msg(pkt);
    }
}
int app_sysex(const uint8_t *p, uint32_t n)            /* from the USB */
{
    if (n >= 9u && p[0] == 0x43u && (p[1] & 0x70u) == 0x10u && p[2] == 0x7Fu && p[3] == 0x1Cu && p[4] == 0x0Cu)
        ul.ok = plat_usb_session();      /* a SEQTRAK is on the cable: link.c changes over */
    return lk == L_USB ? sx_in(p, n) : 1;
}
static void midi_in(void)
{
    uint32_t pkt;
    int port;
    while (plat_midi_in(&pkt, &port)) {
        if (port == PORT_USB && lk == L_USB)
            midi_msg(pkt);
        else if (port == PORT_BLE && lk == L_BT && plat_midi_in_from() == TO_BLE_DEV)
            midi_raw(pkt);
    }
}

/* --------------------------------------------------------- values as text --- */
static const char *const N_LDST[] = {"Level", "Pitch", "Cutoff", "Reso", "Pan"};
/* full: the whole name (screen reader, titles); otherwise what fits in a cell */
static void value_text(uint32_t p, uint32_t t, char *b, int full)
{
    int32_t v = get(p, t);
    uint32_t f = PRM[p].fmt;
    const char *s = 0;
    b[0] = 0;
    if (p == P_TYPE) {
        text_cat(b, type_of(t) >= 1u && type_of(t) <= 5u ? N_TYPE[type_of(t) - 1u] : "--");
        return;
    }
    if (!is_known(p, t) || (p == P_GLS && !is_synth(t))) {
        text_cat(b, "--");
        return;
    }
    if (f >= V_LISTS) {
        text_cat(b, LISTS[f - V_LISTS].name[v - LISTS[f - V_LISTS].lo]);
        return;
    }
    switch (PRM[p].fmt) {
    case V_SIGN64: sign_text(v - 64, b); return;
    case V_SIGN: sign_text(v, b); return;
    case V_PCT: int_text(v, b); text_cat(b, "%"); return;
    case V_GLS: b[0] = 0; if (v) int_text(v, b); else text_cat(b, "Off"); return;
    case V_ALERT: b[0] = 0; if (v) int_text(v, b); text_cat(b, v ? "%" : "Off"); return;
    case V_PLUS1: int_text(v + 1, b); return;
    case V_PMODE: int_text(v ? 6 : 3, b); return;
    case V_NOTE:                         /* 0 is C-2, as Yamaha counts */
        text_cat(b, N_KEY[v % 12]);
        while (*b)
            b++;
        int_text(v / 12 - 2, b);
        return;
    case V_TENTH: case V_TENTHS:
        if (v < 0 || (v && f == V_TENTHS))
            *b++ = v < 0 ? '-' : '+';
        v = v < 0 ? -v : v;
        *b = 0;
        int_text(v / 10, b);
        text_cat(b, ".");
        while (*b)
            b++;
        int_text(v % 10, b);
        return;
    case V_KF: sign_text((v - 64) * 200 / 64, b); text_cat(b, "%"); return;
    case V_FREQ2: case V_FREQ3:
        v = (f == V_FREQ2 ? F2_HZ : F3_HZ)[v];
        if (v < 1000) {
            int_text(v, b);
            return;
        }
        int_text(v / 1000, b);
        text_cat(b, ".");
        while (*b)
            b++;
        int_text(v / 100 % 10, b);
        text_cat(b, "k");
        return;
    case V_LDST:                         /* 0 to 23, 32 to 55: a parameter of the sound's two effects */
        if (v < 64) {
            text_cat(b, v < 32 ? "FX A " : "FX B ");
            int_text(v % 32 + 1, b + 5);
        } else {
            text_cat(b, N_LDST[v - 64]);
        }
        return;
    case V_BOX:                          /* which of the sound LFO's targets act here */
        for (f = 0; f < 3u; f++)
            *b++ = v >> f & 1 ? (char)('1' + f) : '-';
        *b = 0;
        return;
    case V_PAN:
        if (v == 64) {
            text_cat(b, "C");
        } else {
            text_cat(b, v < 64 ? "L" : "R");
            int_text(v < 64 ? 64 - v : v - 64, b + 1);
        }
        return;
    case V_ONOFF: s = N_ONOFF[v]; break;
    case V_MODE: s = N_MODE[v]; break;
    case V_QUANT: s = N_QUANT[v]; break;
    case V_KEY: s = N_KEY[v]; break;
    case V_WAVE: s = N_WAVE[v]; break;
    case V_DEST: s = N_DEST[v]; break;
    case V_SPEED: s = N_SPEED[v]; break;
    case V_SYNC: s = N_SYNC[v]; break;
    case V_MEM: s = N_MEM[v]; break;
    case V_SCOPE: s = N_SCOPE[v]; break;
    case V_THEME: s = N_THEME[v]; break;
    case V_VEL: s = N_VEL[v]; break;
    case V_DXW: s = N_DXW[v]; break;
    case V_FBT: s = N_FBT[v]; break;
    case V_FQM: s = N_FQM[v]; break;
    case V_ARP:
        if (full)
            s = N_ARP[v];
        break;
    case V_FXT:
        if (fx_bypassed(p))
            s = "Off";
        else if (full)
            s = fx_of(p, t)->name;
        else
            v = (int32_t)fx_place(p, t);
        break;
    case V_FXP: fx_text(p, t, b); return;
    default: break;
    }
    if (s)
        text_cat(b, s);
    else
        int_text(v, b);
}
