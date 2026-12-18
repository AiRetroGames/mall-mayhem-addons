/* Rogue psychopath hunt, part of rogueshop.dll (#included by rogueshop.c). Active only when <game>\roguehunt.cfg exists
 * (DR Creator writes it when features.roguehunt is on). NOT tested in game yet.
 *
 *  - Isabela talk: Frank within 220 units of her spot (cfg isa=x,y,z,area) in that area + Talk (E / B) -> her lines in
 *    our box (game paused through pause group 6, like the shop) -> the CASE: PSYCHOPATHS list is unlocked for this run.
 *  - CASE: PSYCHOPATHS (cfg key / pad): pictures from roguehunt_pics.bin; alive = grey, dead = colour + DEAD.
 *    Dead = every flag of that psychopath set in the story flag bitset [main]+0x20e58 (flag n: byte n>>3, bit n&7).
 *  - Escape: Frank's area goes from the Security Room to the roof above it (cfg escape=from,to). All dead -> pause,
 *    bonus PP into the shop bank, bonus screen; a press ends the run by setting the game task's state to 15
 *    (task+0x38: loads arc\rom\result, the result screen; read from the exe, not confirmed). Not all dead -> message.
 *  - Test commands (rogueshop_cmd.txt): hunt (open the list), talk (as if Frank talked to Isabela), win (bonus screen).
 */
#define OFF_FLAGS   0x20e58
#define RVA_AREA    0x1945f70     /* [exe+0x1945f70]+0x40 = area word (stage*256 + index) */
#define TICKS_HOUR  108000

typedef struct { char name[32]; char where[40]; u16 flag[4]; int nflag; u32 vt; } Psy;   /* vt: class vtable RVA */
static Psy g_psy[24]; static int g_npsy;
static int g_hunt, g_hKey = 0x3D, g_hBonus = 2000000;
static u32 g_hPad = 0x300;
static float g_isa[3]; static u32 g_isaArea = 0x120;
static u32 g_escFrom = 0x120, g_escTo = 0x11f;
static char g_isaLine[4][300]; static int g_nIsaLine;
static int g_hOpenAct, g_hTalkAct;

/* pictures */
static u8 *g_pics; static int g_npic, g_picSide, g_picCols, g_picAW, g_picAH;
static ID3D11ShaderResourceView *g_picSrv;

/* per run */
static int g_talked, g_won, g_hScreen;            /* screen: 0 none, 1 talk, 2 list, 3 bonus, 4 ending */
static int g_hClosing;
static u32 g_hPrev6, g_hRun = 0xffffffff, g_hLastClock, g_lastArea;
static ULONGLONG g_hOpened, g_hRunReal, g_hMsgUntil, g_wonReal; static char g_hMsg[160];
static long long g_bankBefore;

static void hunt_load(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\roguehunt.cfg", g_dir);
    FILE *f = fopen(p, "r"); if (!f) return;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "key=", 4)) g_hKey = atoi(line + 4) & 0xff;
        else if (!strncmp(line, "pad=", 4)) g_hPad = (u32)strtoul(line + 4, NULL, 0);
        else if (!strncmp(line, "bonus=", 6)) g_hBonus = atoi(line + 6);
        else if (!strncmp(line, "isa=", 4)) {
            char *e = line + 4;
            for (int i = 0; i < 3; i++) { g_isa[i] = (float)strtod(e, &e); if (*e == ',') e++; }
            g_isaArea = (u32)strtoul(e, NULL, 0);
        } else if (!strncmp(line, "escape=", 7)) {
            char *e = line + 7; g_escFrom = (u32)strtoul(e, &e, 0); if (*e == ',') e++; g_escTo = (u32)strtoul(e, NULL, 0);
        } else if (!strncmp(line, "L|", 2) && g_nIsaLine < 4) strncpy(g_isaLine[g_nIsaLine++], line + 2, 299);
        else if (!strncmp(line, "P|", 2) && g_npsy < 24) {
            Psy *q = &g_psy[g_npsy]; memset(q, 0, sizeof *q);
            char *bar = strchr(line + 2, '|'); if (!bar) continue; *bar = 0;
            strncpy(q->name, line + 2, 31);
            char *bar2 = strchr(bar + 1, '|');
            if (bar2) {
                *bar2 = 0;
                char *bar3 = strchr(bar2 + 1, '|');
                if (bar3) { *bar3 = 0; q->vt = (u32)strtoul(bar3 + 1, NULL, 0); }
                strncpy(q->where, bar2 + 1, 39);
            }
            for (char *t = strtok(bar + 1, ","); t && q->nflag < 4; t = strtok(NULL, ",")) q->flag[q->nflag++] = (u16)strtoul(t, NULL, 0);
            if (q->nflag) g_npsy++;
        }
    }
    fclose(f);
    g_hunt = g_npsy > 0;
    snprintf(p, sizeof p, "%s\\roguehunt_pics.bin", g_dir);
    f = fopen(p, "rb");
    if (f) {
        char m[4]; u16 h[2];
        if (fread(m, 1, 4, f) == 4 && !memcmp(m, "RHP1", 4) && fread(h, 2, 2, f) == 2 && h[0] && h[1]) {
            g_npic = h[0]; g_picSide = h[1]; g_picCols = 8;
            g_picAW = g_picSide * g_picCols; g_picAH = g_picSide * ((g_npic + g_picCols - 1) / g_picCols);
            g_pics = calloc((size_t)g_picAW * g_picAH, 4);
            u8 *one = malloc((size_t)g_picSide * g_picSide * 4);
            for (int i = 0; i < g_npic && one; i++) {
                if (fread(one, 4, (size_t)g_picSide * g_picSide, f) != (size_t)g_picSide * g_picSide) { g_npic = i; break; }
                int ox = (i % g_picCols) * g_picSide, oy = (i / g_picCols) * g_picSide;
                for (int y = 0; y < g_picSide; y++)
                    memcpy(g_pics + ((size_t)(oy + y) * g_picAW + ox) * 4, one + (size_t)y * g_picSide * 4, (size_t)g_picSide * 4);
            }
            free(one);
        }
        fclose(f);
    }
    logf_("hunt: %d psychopaths, %d pictures, key %d pad %x bonus %d, Isabela %.0f,%.0f,%.0f area %x, escape %x->%x",
          g_npsy, g_npic, g_hKey, g_hPad, g_hBonus, g_isa[0], g_isa[1], g_isa[2], g_isaArea, g_escFrom, g_escTo);
}

static void hunt_init_d3d(void) {               /* called from init_d3d once the device exists */
    if (!g_pics || !g_dev) return;
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = g_picAW; td.Height = g_picAH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {g_pics, (UINT)g_picAW * 4, 0};
    ID3D11Texture2D *tex = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &sd, &tex))) {
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &g_picSrv);
        ID3D11Texture2D_Release(tex);
    }
    logf_("hunt: pictures %s", g_picSrv ? "ready" : "failed");
}

/* picture i: colour 0 = grey .. 1 = full colour; light = brightness */
static void picture(int i, float x0, float y0, float x1, float y1, float colour, float light) {
    if (!g_picSrv || i < 0 || i >= g_npic) { rect(x0, y0, x1, y1, rgba(40, 40, 40, 255)); return; }
    float u0 = (float)((i % g_picCols) * g_picSide) / g_picAW, v0 = (float)((i / g_picCols) * g_picSide) / g_picAH;
    float u1 = u0 + (float)g_picSide / g_picAW, v1 = v0 + (float)g_picSide / g_picAH;
    int c = (int)(colour * 255), l = (int)(light * 255);
    quad(x0, y0, x1, y1, u0 + 2, v0, u1 + 2, v1, rgba(c, l, 0, 255));
}

static int flag_set(u64 main, u16 n) { u8 b = 0; rd(main + OFF_FLAGS + (n >> 3), &b, 1); return (b >> (n & 7)) & 1; }
static int psy_dead(u64 main, int i) {
    for (int k = 0; k < g_psy[i].nflag; k++) if (!flag_set(main, g_psy[i].flag[k])) return 0;
    return 1;
}
/* Dead psychopaths stay dead (Nick 2026-12-09 "Alan and Psychopath re-spaned"): the noon Infinity spawn files load
   again each time Frank enters an area, so a beaten psychopath comes back. Twice a second in Rogue runs, walk the
   game's unit lines (manager [exe+0x1cf2620]; line n's first unit at +0x50+0x28*n, next unit at +0x10, as the
   pause loop 0x1400b7ae0 walks them) and remove any unit of a beaten psychopath's class the game's own way
   (+8 state 1/2 -> 3, unless bit 13), like bosses' "no duplicates". The Hall family only when all 3 are beaten. */
#define RVA_UNITMGR 0x1cf2620
static ULONGLONG g_hSweep;
static void hunt_sweep(u64 main) {
    ULONGLONG now = GetTickCount64();
    if (now - g_hSweep < 500) return;
    g_hSweep = now;
    u64 vts[24]; int nv = 0;
    for (int i = 0; i < g_npsy; i++) if (g_psy[i].vt && psy_dead(main, i)) vts[nv++] = g_base + g_psy[i].vt;
    if (!nv) return;
    u64 mgr = rq(g_base + RVA_UNITMGR); if (!mgr) return;
    for (int line = 1; line < 0x1e; line++) {
        u64 u = rq(mgr + 0x50 + 0x28 * line);
        for (int guard = 0; u > 0x10000 && guard < 4096; guard++, u = rq(u + 0x10)) {
            u64 vt = rq(u);
            for (int k = 0; k < nv; k++) if (vt == vts[k]) {
                /* HP (+0x12ec) 0 or less = the one Frank is killing now: his beaten flag is set when HP hits 0, before
                   the death animation that drops his item box (Paul, Nick 2026-12-10). Leave him; a respawn has full HP. */
                if (*(volatile int *)(u + 0x12ec) <= 0) break;
                volatile u32 *fl = (volatile u32 *)(u + 8); u32 f = *fl;
                if (!(f & 0x2000) && ((f & 7) == 1 || (f & 7) == 2)) {
                    *fl = (f & ~4u) | 3;
                    logf_("hunt: removed a beaten psychopath that spawned again (line %d, vt %llx)", line, (unsigned long long)(vt - g_base));
                }
                break;
            }
        }
    }
}

static int dead_count(u64 main) { int n = 0; for (int i = 0; i < g_npsy; i++) n += psy_dead(main, i); return n; }

static void hunt_pause(u64 main) {
    g_hPrev6 = ru(main + OFF_GROUP6);
    *(volatile u32 *)(main + OFF_GROUP6) = g_hPrev6 | PAUSE_MASK;
}
static void hunt_unpause(u64 main) {
    if (main) *(volatile u32 *)(main + OFF_GROUP6) = g_hPrev6;
    g_hScreen = 0; g_hClosing = 0;
}

/* ------------------------------------------------------------------ drawing */
static void wrap_text(float x, float y, float w, const char *s, float px, u32 c, float lh) {
    char line[300] = ""; const char *p = s;
    while (*p) {
        const char *sp = strchr(p, ' '); size_t n = sp ? (size_t)(sp - p) : strlen(p);
        char tryl[300]; snprintf(tryl, sizeof tryl, "%s%s%.*s", line, line[0] ? " " : "", (int)n, p);
        if (line[0] && text_w(tryl, px) > w) { text(x, y, line, px, c); y += lh; snprintf(line, sizeof line, "%.*s", (int)n, p); }
        else strncpy(line, tryl, sizeof line - 1);
        p += n; while (*p == ' ') p++;
    }
    if (line[0]) text(x, y, line, px, c);
}

/* Nick Dec 16: Isabela's lines in the game's own conversation box (his screenshot of Jeff's talk): a wide see-through
   dark grey band at the bottom middle, the speaker's name in green with a colon, the lines in white under it. */
static int wrap_count(float w, const char *s, float px) {
    char line[300] = ""; const char *p = s; int n = 0;
    while (*p) {
        const char *sp = strchr(p, ' '); size_t k = sp ? (size_t)(sp - p) : strlen(p);
        char tryl[300]; snprintf(tryl, sizeof tryl, "%s%s%.*s", line, line[0] ? " " : "", (int)k, p);
        if (line[0] && text_w(tryl, px) > w) { n++; snprintf(line, sizeof line, "%.*s", (int)k, p); }
        else strncpy(line, tryl, sizeof line - 1);
        p += k; while (*p == ' ') p++;
    }
    return n + (line[0] ? 1 : 0);
}
static void dlg_box(const char *who, const char **lines, int nl, const char *hint) {
    /* Dec 16 sizes from Nick's full screenshot (Carlito, 2000x1125): box 0.246W-0.754W from 0.72H, text at 0.291W,
       rows 0.0293H apart, letters about 22 px high; grows down for more rows. */
    float px = g_H * 0.028f, lh = g_H * 0.0293f;
    float x0 = g_W * 0.246f, x1 = g_W * 0.754f, tx = g_W * 0.291f, tw = x1 - tx - g_W * 0.03f;
    int rows = 1; for (int i = 0; i < nl; i++) rows += wrap_count(tw, lines[i], px);
    float y0 = g_H * 0.72f, y1 = y0 + g_H * 0.008f + rows * lh + (hint ? lh * 0.8f : 0) + g_H * 0.0055f;
    rect(x0, y0, x1, y1, rgba(28, 28, 28, 150));
    float y = y0 + g_H * 0.008f;
    char nm[64]; snprintf(nm, sizeof nm, "%s:", who);
    text(tx, y, nm, px, rgba(40, 235, 40, 255)); y += lh;
    for (int i = 0; i < nl; i++) { int r = wrap_count(tw, lines[i], px); wrap_text(tx, y, tw, lines[i], px, rgba(255, 255, 255, 255), lh); y += r * lh; }
    if (hint) text_r(x1 - g_W * 0.015f, y1 - lh * 0.85f, hint, px * 0.7f, rgba(190, 190, 190, 255));
}

static void draw_talk(void) {
    const char *ls[4]; for (int i = 0; i < g_nIsaLine; i++) ls[i] = g_isaLine[i];
    dlg_box("Isabela", ls, g_nIsaLine, "Enter or A: OK");
}

/* also called by pausemenu.c (Boss Hunt C, CASE FILE): keep this name/signature and g_hunt / g_talked, or tell that session */
static void draw_list(u64 main) {
    float s = g_H / 1080.0f, W = 1560 * s, H = 720 * s;
    float x0 = (g_W - W) / 2, y0 = (g_H - H) / 2, x1 = x0 + W, y1 = y0 + H, pad = 34 * s;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(150, 150, 150, 255), red = rgba(230, 40, 30, 255);
    char b[96];
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 130));
    rect(x0, y0, x1, y1, rgba(12, 12, 16, 235));
    frame_box(x0, y0, x1, y1, 3 * s, gold);
    text(x0 + pad, y0 + 22 * s, "CASE: PSYCHOPATHS", 46 * s, gold);
    int dead = dead_count(main);
    snprintf(b, sizeof b, "%d OF %d LEFT", g_npsy - dead, g_npsy);
    text_r(x1 - pad, y0 + 26 * s, b, 40 * s, dead == g_npsy ? rgba(120, 220, 120, 255) : white);
    if (!g_talked) {
        wrap_text(x0 + pad, y0 + 140 * s, W - 2 * pad, "No leads yet. Talk to Isabela in the Security Room.", 34 * s, white, 46 * s);
    } else {
        int cols = 7; float gap = 22 * s, cw = (W - 2 * pad - gap * (cols - 1)) / cols, ph = cw * 0.92f, ch = ph + 70 * s;
        float gy = y0 + 100 * s;
        for (int i = 0; i < g_npsy; i++) {
            float cx = x0 + pad + (i % cols) * (cw + gap), cy = gy + (i / cols) * (ch + gap);
            int d = psy_dead(main, i);
            float pw = ph;                                        /* square picture, centred in the cell */
            float px0 = cx + (cw - pw) / 2;
            picture(i, px0, cy, px0 + pw, cy + ph, d ? 1.0f : 0.0f, d ? 1.0f : 0.55f);
            frame_box(px0, cy, px0 + pw, cy + ph, 2 * s, d ? red : rgba(90, 90, 90, 255));
            if (d) {                                              /* notebook-style stamp */
                float sw = text_w("DEAD", 40 * s), sx = px0 + (pw - sw) / 2, sy = cy + ph * 0.62f;
                rect(sx - 10 * s, sy - 4 * s, sx + sw + 10 * s, sy + 46 * s, rgba(0, 0, 0, 150));
                frame_box(sx - 10 * s, sy - 4 * s, sx + sw + 10 * s, sy + 46 * s, 3 * s, red);
                text(sx, sy, "DEAD", 40 * s, red);
            }
            float nw = text_w(g_psy[i].name, 26 * s);
            text(cx + (cw - nw) / 2, cy + ph + 8 * s, g_psy[i].name, 26 * s, d ? grey : white);
            if (g_psy[i].where[0] && !d) {
                float ww = text_w(g_psy[i].where, 20 * s);
                text(cx + (cw - ww) / 2, cy + ph + 38 * s, g_psy[i].where, 20 * s, gold);
            }
        }
    }
    text(x0 + pad, y1 - 46 * s, dead == g_npsy ? "Every psychopath is dead. Go up to the roof from the Security Room to escape."
                                            : "Kill them all, then go up to the roof from the Security Room to escape.", 24 * s, grey);
    text_r(x1 - pad, y1 - 46 * s, "Backspace or B: close", 22 * s, grey);
}

static void draw_bonus(u64 main) {
    float s = g_H / 1080.0f;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(160, 160, 160, 255), green = rgba(120, 220, 120, 255);
    char b[128], n[32];
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 235));
    float cx = g_W / 2, y = 150 * s;
#define CENTER(str, px, col) text(cx - text_w(str, px) / 2, y, str, px, col)
    CENTER("YOU ESCAPED!", 96 * s, gold); y += 150 * s;
    snprintf(b, sizeof b, "ALL %d PSYCHOPATHS DEFEATED", g_npsy); CENTER(b, 44 * s, white); y += 90 * s;
    u64 task = rq(main + OFF_TASK);
    u32 clock = task ? ru(task + OFF_CLOCK) : 0, rs = task ? ru(task + OFF_RUNSTART) : 0;
    if (clock > rs) {
        u32 t = clock - rs, h = t / TICKS_HOUR, m = (t % TICKS_HOUR) * 60 / TICKS_HOUR;
        snprintf(b, sizeof b, "GAME TIME   %u HOURS %u MINUTES", h, m); CENTER(b, 36 * s, white); y += 60 * s;
    }
    ULONGLONG real = (g_wonReal > g_hRunReal ? g_wonReal - g_hRunReal : 0) / 1000;
    snprintf(b, sizeof b, "REAL TIME   %llu:%02llu:%02llu", real / 3600, real / 60 % 60, real % 60); CENTER(b, 36 * s, white); y += 110 * s;
    fmt_num(n, g_hBonus); snprintf(b, sizeof b, "ESCAPE BONUS  +%s PP", n); CENTER(b, 56 * s, green); y += 90 * s;
    fmt_num(n, g_bank); snprintf(b, sizeof b, "BOSS HUNT SHOP BANK  %s PP", n); CENTER(b, 36 * s, white); y += 60 * s;
    CENTER("Spend it in the Boss Hunt Shop on your next run.", 30 * s, grey); y += 140 * s;
    CENTER("Enter or A: finish the run", 30 * s, gold);
#undef CENTER
}

/* ------------------------------------------------------------------ logic */
static void hunt_win(u64 main) {
    g_won = 1; g_wonReal = GetTickCount64();
    g_bankBefore = g_bank; g_bank += g_hBonus; g_earned += g_hBonus; save_progress();
    logf_("hunt: ESCAPED, bonus %d, bank %lld -> %lld", g_hBonus, g_bankBefore, g_bank);
    hunt_pause(main); g_hScreen = 3;
}

static void hunt_end_run(u64 main) {
    u64 task = rq(main + OFF_TASK);
    hunt_unpause(main);
    if (task && readable((void *)(task + 0x38), 4)) {
        u32 st = ru(task + 0x38);
        logf_("hunt: ending run, task state %u -> 15", st);
        if (st == 3) *(volatile u32 *)(task + 0x38) = 15;        /* only from normal play */
    }
}

/* returns 1 when a hunt screen owns this frame */
static int hunt_frame(u64 main, int ok, int act, int anyHeld, const char *cmd) {
    if (!g_hunt) return 0;
    /* presses count only in the frame they happen (a B pressed far away, e.g. to talk to a survivor, must not
       open Isabela's talk later when Frank walks past her: seen in game 2026-12-08) */
    int talk = g_hTalkAct, open = g_hOpenAct; g_hTalkAct = g_hOpenAct = 0;
    if (!ok) { if (g_hScreen) hunt_unpause(main); return 0; }   /* keep g_lastArea across the door loading screen */
    u64 task = rq(main + OFF_TASK); if (!task) return 0;
    u32 clock = ru(task + OFF_CLOCK), rs = ru(task + OFF_RUNSTART);
    if (rs != g_hRun || clock + 3600 < g_hLastClock) {           /* a new run */
        logf_("hunt: run start %u (clock %u), %d of %d dead", rs, clock, dead_count(main), g_npsy);
        g_hRun = rs; g_talked = g_won = 0; g_hRunReal = GetTickCount64(); g_lastArea = 0;
    }
    g_hLastClock = clock;
    if (*(volatile u8 *)(g_base + RVA_ROGUE)) hunt_sweep(main);
    u64 ap = rq(g_base + RVA_AREA);
    u32 area = ap ? (ru(ap + 0x40) & 0xffff) : 0;
    u64 pl = rq(main + OFF_PLAYER);
    float pos[3] = {0, 0, 0}; if (pl) rd(pl + 0x40, pos, 12);
    u32 others = ru(main + 0x203bc) | ru(main + 0x203c0) | ru(main + 0x203c4) | ru(main + 0x203c8) | ru(main + 0x203cc);
    if (cmd) {
        if (!strcmp(cmd, "hunt")) open = 1;
        else if (!strcmp(cmd, "talk")) { g_talked = 1; logf_("hunt: talk (test command)"); }
        else if (!strcmp(cmd, "win") && !g_hScreen) { hunt_win(main); }
    }

    if (g_hScreen == 0) {
        /* escape: Security Room -> roof */
        if (area && area != 0xffff && area != g_lastArea) {
            if (g_lastArea == g_escFrom && area == g_escTo && !g_won) {
                int dead = dead_count(main);
                logf_("hunt: through the roof door, %d of %d dead", dead, g_npsy);
                if (dead == g_npsy) { hunt_win(main); g_lastArea = area; return 1; }
                snprintf(g_hMsg, sizeof g_hMsg, "Isabela: We can't leave yet. %d psychopath%s still out there.",
                         g_npsy - dead, g_npsy - dead == 1 ? " is" : "s are");
                g_hMsgUntil = GetTickCount64() + 6000;
            }
            g_lastArea = area;
        }
        if (others & 0x40) goto msg;
        /* talk to Isabela */
        float dx = pos[0] - g_isa[0], dz = pos[2] - g_isa[2];
        int near_ = area == g_isaArea && dx * dx + dz * dz < 220.0f * 220.0f && pos[1] > g_isa[1] - 200 && pos[1] < g_isa[1] + 200;
        if (near_ && talk) { hunt_pause(main); g_hScreen = 1; g_hOpened = GetTickCount64(); logf_("hunt: talk to Isabela"); return 1; }
        if (open) { hunt_pause(main); g_hScreen = 2; g_hOpened = GetTickCount64(); logf_("hunt: list opened (%d of %d dead)", dead_count(main), g_npsy); return 1; }
        if (near_ && !g_talked) {
            float s = g_H / 1080.0f; const char *t = "E or B: talk to Isabela";
            text((g_W - text_w(t, 30 * s)) / 2, g_H * 0.70f, t, 30 * s, rgba(255, 200, 60, 255));
        }
msg:
        if (g_hMsg[0] && GetTickCount64() < g_hMsgUntil) {
            if (!strncmp(g_hMsg, "Isabela: ", 9)) { const char *l1 = g_hMsg + 9; dlg_box("Isabela", &l1, 1, NULL); }   /* Nick Dec 16: game talk box */
            else {
            float s = g_H / 1080.0f, w = text_w(g_hMsg, 32 * s);
            rect((g_W - w) / 2 - 20 * s, g_H * 0.18f - 10 * s, (g_W + w) / 2 + 20 * s, g_H * 0.18f + 46 * s, rgba(0, 0, 0, 170));
            text((g_W - w) / 2, g_H * 0.18f, g_hMsg, 32 * s, rgba(255, 200, 60, 255));
            }
        }
        return 0;
    }
    int early = GetTickCount64() - g_hOpened < 700;            /* the talk press itself must not close the box */
    if (g_hClosing) {                                             /* wait until the button is let go */
        if (!anyHeld) { if (g_hClosing == 2) hunt_end_run(main); else hunt_unpause(main); return 1; }
        if (g_hScreen == 2) draw_list(main); else if (g_hScreen == 3) draw_bonus(main); else draw_talk();
        return 1;
    }
    if (g_hScreen == 1) {
        if (!early && (act & (A_BUY | A_CLOSE))) {
            if (!g_talked) { g_talked = 1; snprintf(g_hMsg, sizeof g_hMsg, "New case: PSYCHOPATHS - press F3 or LB+RB to see who and where");
                             g_hMsgUntil = GetTickCount64() + 10000; logf_("hunt: case unlocked"); }
            g_hClosing = 1;
        }
        draw_talk();
    } else if (g_hScreen == 2) {
        if (!early && ((act & (A_CLOSE | A_BUY)) || open)) g_hClosing = 1;
        draw_list(main);
    } else if (g_hScreen == 3) {
        if (!early && (act & A_BUY)) g_hClosing = 2;
        draw_bonus(main);
    }
    return 1;
}
