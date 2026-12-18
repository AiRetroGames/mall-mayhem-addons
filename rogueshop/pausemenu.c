/* pausemenu.c - Boss Hunt pause menu (BOSS_HUNT_TODO Group C: 12b, 7, 8), 2026-12-10. Included by rogueshop.c after hunt.c.
   Exe side: features/pausemenu.py. In a Boss Hunt run (and only while this add-on runs) the game's pause menu shows
   CASE FILE and BUILD (was NOTEBOOK) as selectable; Enter on them sets PM_REQ instead of opening the game's own screens:
     1 = CASE FILE -> the psychopath list (hunt.c draw_list), 2 = BUILD -> every boost Frank has now.
   While PM_REQ is set the game's top-menu logic is skipped, so the keys are ours. We clear PM_REQ on close.
   The game draws its top pause menu exactly when cockpit byte +0x27d4 != 0 and byte +0x27d0 == 0 (0x1400e402a),
   cockpit = [main+0x20dd0]. Only then is anything here drawn.
   Level-up fields of sScore (proven from the level-up table 0x141192950, its writer 0x140097454-0x140097534 and the
   game's own level-up text, todo_u16_usa lines 0x74-0x92):
     +0x68 level, +0x6c move bits (kind 0, bits 0-20), +0x70 life x1000 ("LIFE increased to 5" = 5000),
     +0x72 attack % ("ATTACK increased to 125%"), +0x76 throw distance %, +0x77 item stock - 1 ("ITEM STOCK increased
     to 5" stores 4), +0x78 speed (1-3). */
#define RVA_PMREQ   0x1d1afd0     /* pausemenu.py: byte, 0 none, 1 case file, 2 build */
#define OFF_COCKPIT 0x20dd0

static int g_pmClosing;

/* 12b: the menu looks like Boss Hunt: red wash + a dark red title band with gold text over the game's "PAUSE MENU" band.
   Band position from a 2560x1440 screenshot of the game's pause menu (y 108-288); other screen shapes not confirmed. */
static void pm_header(void) {
    float s = g_H / 1440.0f, y0 = 108 * s, y1 = 288 * s;
    float xl = g_W / 2 + (205 - 1280) * s;
    rect(0, 0, g_W, g_H, rgba(140, 0, 0, 60));
    rect(0, y0, g_W, y1, rgba(70, 4, 4, 255));
    rect(0, y1 - 5 * s, g_W, y1, rgba(255, 200, 60, 255));
    text(xl, y0 + 30 * s, "DEAD RISING: BOSS HUNT", 92 * s, rgba(255, 200, 60, 255));
    text(xl + 4 * s, y0 + 130 * s, "PAUSE MENU", 30 * s, rgba(240, 200, 190, 255));
}

static void pm_nohunt(void) {
    float s = g_H / 1080.0f, W = 1100 * s, H = 300 * s;
    float x0 = (g_W - W) / 2, y0 = (g_H - H) / 2, x1 = x0 + W, y1 = y0 + H, pad = 34 * s;
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 130));
    rect(x0, y0, x1, y1, rgba(12, 12, 16, 235));
    frame_box(x0, y0, x1, y1, 3 * s, rgba(255, 200, 60, 255));
    text(x0 + pad, y0 + 22 * s, "CASE FILE", 46 * s, rgba(255, 200, 60, 255));
    wrap_text(x0 + pad, y0 + 100 * s, W - 2 * pad, "No psychopath hunt in this preset.", 32 * s, rgba(240, 240, 240, 255), 44 * s);
    text_r(x1 - pad, y1 - 46 * s, "Backspace or B: close", 22 * s, rgba(150, 150, 150, 255));
}

static int pm_bits(u32 v) { int n = 0; for (int i = 0; i < 21; i++) n += (v >> i) & 1; return n; }

/* 8: every boost Frank has now: level-up stats, books switched on, shop upgrades */
static void draw_build(u64 main) {
    float s = g_H / 1080.0f, W = 1560 * s, H = 760 * s;
    float x0 = (g_W - W) / 2, y0 = (g_H - H) / 2, x1 = x0 + W, y1 = y0 + H, pad = 34 * s;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(150, 150, 150, 255),
        green = rgba(120, 220, 120, 255);
    char b[128];
    (void)main;
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 130));
    rect(x0, y0, x1, y1, rgba(12, 12, 16, 235));
    frame_box(x0, y0, x1, y1, 3 * s, gold);
    text(x0 + pad, y0 + 22 * s, "BUILD", 46 * s, gold);
    text_r(x1 - pad, y0 + 34 * s, "Every boost Frank has right now", 26 * s, grey);
    rect(x0 + pad, y0 + 84 * s, x1 - pad, y0 + 85.5f * s, rgba(255, 200, 60, 90));

    float cw = (W - 2 * pad) / 3, cy = y0 + 104 * s, lh = 40 * s, px = 28 * s;
    float c0 = x0 + pad, c1 = c0 + cw, c2 = c1 + cw;
    text(c0, cy, "LEVEL-UP STATS", 30 * s, gold);
    text(c1, cy, "BOOKS ON", 30 * s, gold);
    text(c2, cy, "SHOP UPGRADES", 30 * s, gold);
    float ty = cy + 54 * s;

    /* column 1: sScore */
    u64 sc = rq(g_base + RVA_SCORE);
    u8 v[0x12] = {0};
    if (sc && rd(sc + 0x68, v, sizeof v)) {
        u32 level = *(u32 *)(v + 0), moves = *(u32 *)(v + 4);
        int life = *(u16 *)(v + 8), atk = *(u16 *)(v + 0xa), thr = v[0xe], stock = v[0xf] + 1, spd = v[0x10];
        const char *lab[7] = {"Level", "Life", "Attack", "Speed", "Item stock", "Throw distance", "Moves learned"};
        char val[7][32];
        snprintf(val[0], 32, "%u of 50", level);
        snprintf(val[1], 32, "%d of 12", life / 1000);
        snprintf(val[2], 32, "%d%% of 250%%", atk);
        snprintf(val[3], 32, "%d of 3", spd);
        snprintf(val[4], 32, "%d of 12", stock);
        snprintf(val[5], 32, "%d%% of 200%%", thr);
        snprintf(val[6], 32, "%d of 21", pm_bits(moves));
        for (int i = 0; i < 7; i++) {
            text(c0, ty + i * lh, lab[i], px, white);
            text_r(c1 - 40 * s, ty + i * lh, val[i], px, green);
        }
        text(c0, ty + 7 * lh + 10 * s, "Item stock: as the game's level-up text counts it", 20 * s, grey);
        text(c0, ty + 7 * lh + 36 * s, "(not confirmed against the slots on screen)", 20 * s, grey);
    } else text(c0, ty, "Not readable right now.", px, grey);

    /* column 2: books owned and switched on (shop record of this save slot) */
    int on = 0, off = 0, shown = 0, rows = 11;
    for (int i = 0; i < g_nware; i++) {
        Ware *w = &g_ware[i];
        if (w->kind != 0 || w->id <= 0 || w->id >= 512 || !g_own[w->id]) continue;
        if (g_off[w->id]) { off++; continue; }
        on++;
    }
    for (int i = 0; i < g_nware && shown < rows; i++) {
        Ware *w = &g_ware[i];
        if (w->kind != 0 || w->id <= 0 || w->id >= 512 || !g_own[w->id] || g_off[w->id]) continue;
        if (shown == rows - 1 && on > rows) { snprintf(b, sizeof b, "... and %d more", on - shown); text(c1, ty + shown * lh, b, px, grey); shown++; break; }
        text(c1, ty + shown * lh, w->name, px, white); shown++;
    }
    if (!on) text(c1, ty, "None.", px, grey);
    if (off) { snprintf(b, sizeof b, "%d owned but switched off", off); text(c1, ty + (shown ? shown : 1) * lh + 8 * s, b, 24 * s, grey); }

    /* column 3: shop upgrades */
    int n = 0;
    for (int i = 0; i < g_nware && n < rows - 2; i++) {
        Ware *w = &g_ware[i];
        if (w->kind != 1 || w->id <= 0 || w->id >= 512) continue;
        int p = type_pct(w->id); if (p <= 0) continue;
        snprintf(b, sizeof b, "%s +%d%%", w->name, p);
        text(c2, ty + n * lh, b, px, white); n++;
    }
    if (g_drainId) {
        int d = cur_drain(g_lastRogue);
        if (d) snprintf(b, sizeof b, "Life drain: %d per second", d); else snprintf(b, sizeof b, "Life drain: none");
        text(c2, ty + n * lh, b, px, white); n++;
        if (g_drainBuys && !g_off[g_drainId]) { snprintf(b, sizeof b, "  (%d bought, -%d per second)", g_drainBuys, g_drainBuys); text(c2, ty + n * lh, b, 24 * s, grey); n++; }
        else if (g_drainBuys) { text(c2, ty + n * lh, "  (bought, switched off)", 24 * s, grey); n++; }
    }
    if (g_guardId && g_guardBuys) {                          /* survivor guard boost (rogueshop.c) */
        if (cur_guard()) snprintf(b, sizeof b, "Survivor guard: -%d%% damage", cur_guard()); else snprintf(b, sizeof b, "Survivor guard: switched off");
        text(c2, ty + n * lh, b, px, white); n++;
    }
    if (g_start > 0 && g_start < NITEM) {
        snprintf(b, sizeof b, "Start weapon: %s", g_iname[g_start][0] ? g_iname[g_start] : "?");
        text(c2, ty + n * lh, b, px, white); n++;
    }
    if (!n) text(c2, ty, "None yet.", px, grey);

    text(x0 + pad, y1 - 46 * s, "Damage % per weapon type. Books and upgrades: the shop record of this save slot.", 22 * s, grey);
    text_r(x1 - pad, y1 - 46 * s, "Backspace or B: close", 22 * s, grey);
}

/* ok = a Boss Hunt run with a player. Returns 1 while the pause menu is up (frame() stops there). */
static int pm_frame(u64 main, int ok, int act, int anyHeld) {
    volatile u8 *req = (volatile u8 *)(g_base + RVA_PMREQ);
    u64 ck = (ok && main) ? rq(main + OFF_COCKPIT) : 0;
    u8 up = 0, scr = 0xff;
    if (ck) { rd(ck + 0x27d4, &up, 1); rd(ck + 0x27d0, &scr, 1); }
    if (!ck || !up || scr != 0) { if (*req) *req = 0; g_pmClosing = 0; return 0; }
    u8 r = *req;
    if (r > 2) { *req = 0; r = 0; }
    pm_header();
    if (!r) { g_pmClosing = 0; return 1; }
    if (g_pmClosing) { if (!anyHeld) { *req = 0; g_pmClosing = 0; return 1; } }
    else if (act & A_CLOSE) { g_pmClosing = 1; if (!anyHeld) { *req = 0; g_pmClosing = 0; return 1; } }
    if (r == 1) { if (g_hunt) draw_list(main); else pm_nohunt(); }
    else draw_build(main);
    return 1;
}
