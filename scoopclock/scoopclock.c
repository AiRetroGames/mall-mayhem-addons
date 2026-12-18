/* Scoop Clock in game: draws the game clock and a countdown for every open scoop on Dead Rising's own picture.
 *
 * Loaded by the game itself: DR Creator's "Scoop Clock in game" tick patches one call in DeadRising.exe's start-up
 * (0x1400aa89d) to a few bytes that LoadLibraryA("scoopclock.dll") from the game folder, then carry on.
 * A worker thread waits for the game's swap chain (sRender singleton exe+0x1CF3268, +0x8618, layout from DeadRisingEx)
 * and replaces Present / ResizeBuffers in its table. Our Present draws text quads with the game's HUD font
 * (scoopclock_font.bin, baked from message\font_jpn\mojidesign_cocpitbold) and then calls the real Present.
 * Drawing runs in its own device-context state (SwapDeviceContextState), so the game's state is left exactly as it was.
 * Reads only: clock ticks [[[exe+0x1cf2aa0]+0x20dc0]+0x198] (108000/h), scoop rows exe+0xcbd220 (0x2c each),
 * windows exe+0xd0bc20 (12 each), story flags [main]+0x20e58. Scoop names/options: scoopclock.cfg (written by DR Creator).
 * Build: python tools/scoopclock_dll_build.py  (mingw-w64 gcc)
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>

typedef unsigned long long u64;
typedef unsigned int u32;

#ifndef SC_VERSION
#define SC_VERSION "0.1.0"
#endif
#define RVA_MAIN    0x1cf2aa0
#define OFF_PLAYER  0x20db8
#define OFF_TASK    0x20dc0
#define OFF_CLOCK   0x198
#define RVA_PLAYERVT 0xcd60d8
#define OFF_PAUSE   0x203b8
#define OFF_FLAGS   0x20e58
#define RVA_ROWS    0xcbd220
#define NROWS       89
#define RVA_WINS    0xd0bc20
#define NWINS       80
#define RVA_SRENDER 0x1CF3268
#define OFF_SWAP    0x8618
#define TPM         1800      /* ticks per game minute */
#define TPS_REAL    360       /* ticks per real second (game runs 12x) */

/* ------------------------------------------------------------------ settings + scoop list */
typedef struct { char title[64]; char place[44]; int kind; int rows[8]; int nrows; int start, end;
                 unsigned char npc[8]; int nnpc; } Item;   /* npc: the scoop's people (npcXX numbers) */   /* start/end: game minutes for cases */
static Item g_items[96];
/* O|title|place|place with the Chainsaw given|place with the gun given: Otis's door scoop (features/otisdoor.py). Shown
   while story event dword 16 has bit 31 (the weld message was read) and not bit 30 (door open); bits 28/29 = given. */
static char g_otTitle[64], g_otPlace[3][44];
static int g_ot;
static int g_nitems;
static int g_corner = 1;          /* 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right */
static int g_size = 100, g_real = 1, g_cases = 1, g_next = 1, g_maxrows = 5;
typedef struct { int lo, hi; char title[44]; } StoryRow;   /* T|lo|hi|title: story progress range -> case title */
static StoryRow g_story[40]; static int g_nstory;
static unsigned char g_surv[256]; static int g_nsurv;   /* V|npcXX|area: the rescuable survivors (Infinity/Rogue list) */
typedef struct { int area; char name[44]; } AreaRow2;
static AreaRow2 g_iareas[16]; static int g_niareas;   /* I|area hex|name: Infinity list names (Nick: s135 Helipad, s231 Rooftop) */
static int g_spawn[256];          /* their spawn area word from the Rogue noon plan (-1 unknown): shown until a record exists */
static int g_where = 1, g_pages = 1;   /* place line under each scoop; page through the rest every PAGE_MS */
#define PAGE_MS 6000
static int g_clock = 1;           /* scoop clock ticked */
static int g_timeskip = 0;        /* watch up + LB / RB (or arrow left / right): clock -5 / +5 game minutes (Nick 2026-12-14) */
static int g_skipmin = 5;
/* party box: Party / Survivors / Away */
static int g_party = 0, g_pcorner = 0, g_psize = 100, g_pweapon = 1;
static int g_psplit = 1;          /* 1: Survivors + Away go in their own box at the clock's corner (g_corner) */
typedef struct { char id[3]; char name[44]; } NameRow;      /* id = the two hex digits of npcXX */
typedef struct { int area; char name[44]; } AreaRow;
typedef struct { int id; char name[44]; } WeapRow;
static NameRow g_names[128]; static int g_nnames;
static AreaRow g_areas[96];  static int g_nareas;
static WeapRow g_weaps[400]; static int g_nweaps;
static float g_edge[4];           /* per corner this frame: top corners = bottom of the last box, bottom = its top (0 free) */
static float g_ewid[4];           /* per corner: width of the box already there (a box stacked on it is made as wide) */
static char g_dir[MAX_PATH];
static u64 g_base;
static FILE *g_log;

static void logf_(const char *fmt, ...) {
    if (!g_log) return;
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a); fputc('\n', g_log); fflush(g_log);
}

static void load_cfg(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\scoopclock.cfg", g_dir);
    FILE *f = fopen(p, "r"); if (!f) { logf_("no cfg"); return; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "corner=", 7)) g_corner = atoi(line + 7);
        else if (!strncmp(line, "size=", 5)) g_size = atoi(line + 5);
        else if (!strncmp(line, "real=", 5)) g_real = atoi(line + 5);
        else if (!strncmp(line, "cases=", 6)) g_cases = atoi(line + 6);
        else if (!strncmp(line, "next=", 5)) g_next = atoi(line + 5);
        else if (!strncmp(line, "rows=", 5)) { g_maxrows = atoi(line + 5); if (g_maxrows < 1) g_maxrows = 1; if (g_maxrows > 12) g_maxrows = 12; }
        else if (!strncmp(line, "where=", 6)) g_where = atoi(line + 6);
        else if (!strncmp(line, "pages=", 6)) g_pages = atoi(line + 6);
        else if (!strncmp(line, "clock=", 6)) g_clock = atoi(line + 6);
        else if (!strncmp(line, "timeskip=", 9)) g_timeskip = atoi(line + 9);
        else if (!strncmp(line, "skipmin=", 8)) { int m = atoi(line + 8); if (m >= 1 && m <= 240) g_skipmin = m; }
        else if (!strncmp(line, "party=", 6)) g_party = atoi(line + 6);
        else if (!strncmp(line, "pcorner=", 8)) g_pcorner = atoi(line + 8);
        else if (!strncmp(line, "psize=", 6)) g_psize = atoi(line + 6);
        else if (!strncmp(line, "pweapon=", 8)) g_pweapon = atoi(line + 8);
        else if (!strncmp(line, "psplit=", 7)) g_psplit = atoi(line + 7);
        else if ((line[0] == 'N' || line[0] == 'A' || line[0] == 'W') && line[1] == '|') {
            /* N|npcXX|name   A|area hex|place   W|item id|weapon name */
            char *a = line + 2, *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
            if (line[0] == 'N' && g_nnames < 128 && strlen(a) == 5) {
                NameRow *r = &g_names[g_nnames++]; r->id[0] = a[3]; r->id[1] = a[4]; r->id[2] = 0;
                strncpy(r->name, b, sizeof r->name - 1);
            } else if (line[0] == 'A' && g_nareas < 96) {
                AreaRow *r = &g_areas[g_nareas++]; r->area = (int)strtol(a, NULL, 16); strncpy(r->name, b, sizeof r->name - 1);
            } else if (line[0] == 'W' && g_nweaps < 400) {
                WeapRow *r = &g_weaps[g_nweaps++]; r->id = atoi(a); strncpy(r->name, b, sizeof r->name - 1);
            }
        }
        else if (line[0] == 'I' && line[1] == '|' && g_niareas < 16) {
            char *a = line + 2, *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
            g_iareas[g_niareas].area = (int)strtol(a, NULL, 16); strncpy(g_iareas[g_niareas].name, b, 43); g_niareas++;
        }
        else if (line[0] == 'V' && line[1] == '|' && strlen(line) >= 8 && line[7] == '|') {   /* V|npcXX|spawn area hex */
            char hx[3] = {line[5], line[6], 0}; char *e; long n = strtol(hx, &e, 16);
            if (*e == 0 && n >= 0 && n < 256) { g_surv[n] = 1; g_spawn[n] = line[8] ? (int)strtol(line + 8, NULL, 16) : -1; g_nsurv++; }
        }
        else if (line[0] == 'O' && line[1] == '|') {
            char *f[4] = {0}; int nf = 0; char *a = line + 2;
            while (a && nf < 4) { f[nf++] = a; a = strchr(a, '|'); if (a) *a++ = 0; }
            if (nf == 4) { strncpy(g_otTitle, f[0], 63); for (int k = 0; k < 3; k++) strncpy(g_otPlace[k], f[k + 1], 43); g_ot = 1; }
        }
        else if (line[0] == 'T' && line[1] == '|' && g_nstory < 40) {
            StoryRow *t = &g_story[g_nstory]; char *a = line + 2, *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
            char *c = strchr(b, '|'); if (!c) continue; *c++ = 0;
            t->lo = atoi(a); t->hi = atoi(b); strncpy(t->title, c, sizeof t->title - 1); g_nstory++;
        }
        else if ((line[0] == 'S' || line[0] == 'C') && line[1] == '|' && g_nitems < 96) {
            /* S|kind|r1,r2,..|title|place    C|start|end|title (minutes since Sept 18 00:00) */
            Item *it = &g_items[g_nitems]; memset(it, 0, sizeof *it);
            char *a = line + 2, *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
            char *c = strchr(b, '|'); if (!c) continue; *c++ = 0;
            if (line[0] == 'S') {
                it->kind = atoi(a);
                for (char *t = strtok(b, ","); t && it->nrows < 8; t = strtok(NULL, ",")) it->rows[it->nrows++] = atoi(t);
            } else { it->kind = 2; it->start = atoi(a); it->end = atoi(b); }
            char *pl = strchr(c, '|'); if (pl) { *pl++ = 0;
                char *np = strchr(pl, '|'); if (np) { *np++ = 0;          /* S|..|title|place|0d,0e */
                    for (char *t = strtok(np, ","); t && it->nnpc < 8; t = strtok(NULL, ",")) it->npc[it->nnpc++] = (unsigned char)strtol(t, NULL, 16); }
                strncpy(it->place, pl, sizeof it->place - 1); }
            strncpy(it->title, c, sizeof it->title - 1);
            g_nitems++;
        }
    }
    fclose(f);
    logf_("cfg: %d survivors", g_nsurv);
    logf_("cfg: %d items corner %d size %d clock %d | party %d corner %d size %d weapon %d split %d, %d names %d areas %d weapons",
          g_nitems, g_corner, g_size, g_clock, g_party, g_pcorner, g_psize, g_pweapon, g_psplit, g_nnames, g_nareas, g_nweaps);
}

/* ------------------------------------------------------------------ safe reads */
/* Frame-dip fix (Boss Hunt fix chat, 2026-12-10): VirtualQuery is a Windows kernel call; a CPU sample of a live run
   showed ~23% (Scoop Clock) / ~6% (shop) of the game thread's time inside it. Readable regions seen this frame are
   remembered (16, round robin) and forgotten at the start of every Present, so a region freed between frames is
   checked again. Only the Present thread uses the memory; other threads always ask Windows. */
static struct { const char *b, *e; } g_rc[16];
static int g_rcn, g_rci;
static DWORD g_rcThread;
static void rc_reset(void) { g_rcn = 0; g_rci = 0; g_rcThread = GetCurrentThreadId(); }
static int readable(const void *p, size_t n) {
    MEMORY_BASIC_INFORMATION m;
    if (!p) return 0;
    int mine = GetCurrentThreadId() == g_rcThread;
    if (mine) for (int i = 0; i < g_rcn; i++)
        if ((const char *)p >= g_rc[i].b && (const char *)p + n <= g_rc[i].e) return 1;
    if (!VirtualQuery(p, &m, sizeof m)) return 0;
    if (m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    const char *e = (const char *)m.BaseAddress + m.RegionSize;
    if ((const char *)p + n > e) return 0;
    if (mine) { g_rc[g_rci].b = (const char *)m.BaseAddress; g_rc[g_rci].e = e; g_rci = (g_rci + 1) & 15; if (g_rcn < 16) g_rcn++; }
    return 1;
}
static u64 rq(u64 a) { return readable((void *)a, 8) ? *(u64 *)a : 0; }

/* ------------------------------------------------------------------ font */
typedef struct { short x, y, w, adv; } Glyph;
static Glyph g_gl[128];
static int g_aw, g_ah, g_cell;
static unsigned char *g_atlas;

/* item icons (Nick Dec 16: party weapon + food "as text and tiny icon sized graphics - same as Frank's"):
   scoopclock_icons.bin = "SCI1", u16 cols, rows, cell, 0, u16 map[512] (item id -> cell + 1, 0 none), RGBA pixels.
   Pictures drawn from each item's own 3D model by the tool (data/itemsdb/pics), tools/scoopclock_icons_build.py. */
static int g_icols, g_irows, g_icell; static unsigned short g_imap[512]; static unsigned char *g_ipx;
static int load_icons(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\scoopclock_icons.bin", g_dir);
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    char magic[4]; unsigned short h[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCI1", 4) || fread(h, 2, 4, f) != 4 || fread(g_imap, 2, 512, f) != 512) { fclose(f); return 0; }
    g_icols = h[0]; g_irows = h[1]; g_icell = h[2];
    size_t n = (size_t)g_icols * g_icell * g_irows * g_icell * 4;
    g_ipx = malloc(n);
    size_t got = g_ipx ? fread(g_ipx, 1, n, f) : 0;
    fclose(f);
    if (got != n) { free(g_ipx); g_ipx = NULL; return 0; }
    return 1;
}

/* title screen logo (scoopclock_logo.bin: "SCL1", u16 w, h, 0, 0, then RGBA). Nick Dec 16: show that the game runs
   our modified exe, who makes it, and that it is a fan project. Our own art, so it ships with the tool. */
static unsigned char *g_lpx; static int g_lw, g_lh;
static int load_logo(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\scoopclock_logo.bin", g_dir);
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    char magic[4]; unsigned short h[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCL1", 4) || fread(h, 2, 4, f) != 4) { fclose(f); return 0; }
    g_lw = h[0]; g_lh = h[1];
    size_t n = (size_t)g_lw * g_lh * 4;
    g_lpx = malloc(n);
    size_t got = g_lpx ? fread(g_lpx, 1, n, f) : 0;
    fclose(f);
    if (got != n) { free(g_lpx); g_lpx = NULL; return 0; }
    return 1;
}

static int load_font(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\scoopclock_font.bin", g_dir);
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    char magic[4]; unsigned short h[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCF1", 4) || fread(h, 2, 4, f) != 4 || h[3] != 128) { fclose(f); return 0; }
    g_aw = h[0]; g_ah = h[1]; g_cell = h[2];
    fread(g_gl, sizeof(Glyph), 128, f);
    g_atlas = malloc((size_t)g_aw * g_ah);
    size_t got = fread(g_atlas, 1, (size_t)g_aw * g_ah, f);
    fclose(f);
    return got == (size_t)g_aw * g_ah;
}

/* ------------------------------------------------------------------ d3d */
typedef HRESULT (WINAPI *PresentFn)(IDXGISwapChain *, UINT, UINT);
typedef HRESULT (WINAPI *ResizeFn)(IDXGISwapChain *, UINT, UINT, UINT, DXGI_FORMAT, UINT);
static PresentFn o_present;
static ResizeFn o_resize;
static ID3D11Device *g_dev;
static ID3D11Device1 *g_dev1;
static ID3D11DeviceContext *g_ctx;
static ID3D11DeviceContext1 *g_ctx1;
static ID3DDeviceContextState *g_state, *g_saved;
static ID3D11VertexShader *g_vs;
static ID3D11PixelShader *g_ps;
static ID3D11InputLayout *g_il;
static ID3D11Buffer *g_vb;
static ID3D11ShaderResourceView *g_srv;
static ID3D11ShaderResourceView *g_isrv;     /* item icons (RGBA), drawn with g_ps2 after the rest */
static ID3D11PixelShader *g_ps2;
static ID3D11Buffer *g_ivb;
static ID3D11ShaderResourceView *g_lsrv;     /* title logo (RGBA), drawn with g_ps2 */
static ID3D11Buffer *g_lvb;
static ID3D11SamplerState *g_samp;
static ID3D11BlendState *g_blend;
static ID3D11RasterizerState *g_rast;
static ID3D11DepthStencilState *g_dss;
static ID3D11RenderTargetView *g_rtv;
static int g_ready, g_failed;

typedef struct { float x, y, u, v; u32 c; } Vtx;
#define MAXV (6 * 12000)
static Vtx g_v[MAXV];
static int g_nv;
static float g_W, g_H;
#define MAXIV (6 * 64)
static Vtx g_iv[MAXIV];
static Vtx g_lv[6];
static int g_nlv;
static int g_niv;

static const char *SHADER =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float2 p : POSITION; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "struct P { float4 p : SV_POSITION; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "P vs(V i) { P o; o.p = float4(i.p, 0, 1); o.uv = i.uv; o.c = i.c; return o; }\n"
    "float4 ps(P i) : SV_TARGET { float a = i.uv.x < 0 ? 1 : t.Sample(s, i.uv).r; return float4(i.c.rgb, i.c.a * a); }\n"
    "float4 ps2(P i) : SV_TARGET { return t.Sample(s, i.uv) * i.c; }\n";

typedef HRESULT (WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

static int init_d3d(IDXGISwapChain *sc) {
    HRESULT hr;
    if (FAILED(IDXGISwapChain_GetDevice(sc, &IID_ID3D11Device, (void **)&g_dev))) return 0;
    ID3D11Device_GetImmediateContext(g_dev, &g_ctx);
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D11Device1, (void **)&g_dev1))) { logf_("no Device1"); return 0; }
    if (FAILED(ID3D11DeviceContext_QueryInterface(g_ctx, &IID_ID3D11DeviceContext1, (void **)&g_ctx1))) { logf_("no Context1"); return 0; }
    D3D_FEATURE_LEVEL fl = ID3D11Device_GetFeatureLevel(g_dev), chosen;
    hr = ID3D11Device1_CreateDeviceContextState(g_dev1, 0, &fl, 1, D3D11_SDK_VERSION, &IID_ID3D11Device, &chosen, &g_state);
    if (FAILED(hr)) { logf_("CreateDeviceContextState %08lx", hr); return 0; }

    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    D3DCompileFn comp = dc ? (D3DCompileFn)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!comp) { logf_("no d3dcompiler_47"); return 0; }
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    if (FAILED(comp(SHADER, strlen(SHADER), "sc", NULL, NULL, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(comp(SHADER, strlen(SHADER), "sc", NULL, NULL, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        logf_("shader: %s", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0;
    }
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &g_vs);
    {   ID3DBlob *p2 = NULL, *e2 = NULL;
        if (SUCCEEDED(comp(SHADER, strlen(SHADER), "sc", NULL, NULL, "ps2", "ps_4_0", 0, 0, &p2, &e2)) && p2) {
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(p2), ID3D10Blob_GetBufferSize(p2), NULL, &g_ps2);
            ID3D10Blob_Release(p2);
        } else logf_("icon shader: %s", e2 ? (char *)ID3D10Blob_GetBufferPointer(e2) : "?");
    }
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &g_ps);
    D3D11_INPUT_ELEMENT_DESC ie[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    hr = ID3D11Device_CreateInputLayout(g_dev, ie, 3, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &g_il);
    ID3D10Blob_Release(vb); ID3D10Blob_Release(pb);
    if (FAILED(hr) || !g_vs || !g_ps) { logf_("layout/shaders failed"); return 0; }

    D3D11_BUFFER_DESC bd = {sizeof(g_v), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_vb))) return 0;
    if (g_ipx && g_ps2) {                       /* icons: optional, the boxes work without them */
        D3D11_BUFFER_DESC ib = {sizeof(g_iv), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        D3D11_TEXTURE2D_DESC it = {0};
        it.Width = g_icols * g_icell; it.Height = g_irows * g_icell; it.MipLevels = 1; it.ArraySize = 1;
        it.Format = DXGI_FORMAT_R8G8B8A8_UNORM; it.SampleDesc.Count = 1; it.Usage = D3D11_USAGE_IMMUTABLE;
        it.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA isd = {g_ipx, (UINT)(g_icols * g_icell * 4), 0};
        ID3D11Texture2D *itex = NULL;
        if (SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &ib, NULL, &g_ivb)) && SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &it, &isd, &itex))) {
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)itex, NULL, &g_isrv);
            ID3D11Texture2D_Release(itex);
        }
        logf_("icons %s (%dx%d, cell %d)", g_isrv ? "ready" : "failed", g_icols, g_irows, g_icell);
    }
    if (g_lpx && g_ps2) {                       /* title logo: optional */
        D3D11_BUFFER_DESC lb = {sizeof(g_lv), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        D3D11_TEXTURE2D_DESC lt = {0};
        lt.Width = g_lw; lt.Height = g_lh; lt.MipLevels = 1; lt.ArraySize = 1;
        lt.Format = DXGI_FORMAT_R8G8B8A8_UNORM; lt.SampleDesc.Count = 1; lt.Usage = D3D11_USAGE_IMMUTABLE;
        lt.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA lsd = {g_lpx, (UINT)(g_lw * 4), 0};
        ID3D11Texture2D *ltex = NULL;
        if (SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &lb, NULL, &g_lvb)) && SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &lt, &lsd, &ltex))) {
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)ltex, NULL, &g_lsrv);
            ID3D11Texture2D_Release(ltex);
        }
        logf_("logo %s (%dx%d)", g_lsrv ? "ready" : "failed", g_lw, g_lh);
    }

    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = g_aw; td.Height = g_ah; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {g_atlas, (UINT)g_aw, 0};
    ID3D11Texture2D *tex = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &sd, &tex))) return 0;
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &g_srv);
    ID3D11Texture2D_Release(tex);

    D3D11_SAMPLER_DESC smp = {0};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX; smp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp);
    D3D11_BLEND_DESC bl = {0};
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(g_dev, &bl, &g_blend);
    D3D11_RASTERIZER_DESC rs = {0};
    rs.FillMode = D3D11_FILL_SOLID; rs.CullMode = D3D11_CULL_NONE; rs.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(g_dev, &rs, &g_rast);
    D3D11_DEPTH_STENCIL_DESC ds = {0};
    ds.DepthEnable = FALSE; ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ID3D11Device_CreateDepthStencilState(g_dev, &ds, &g_dss);
    logf_("d3d ready (feature level %x)", fl);
    return g_samp && g_blend && g_rast && g_dss && g_srv;
}

static int make_rtv(IDXGISwapChain *sc) {
    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
    D3D11_RENDER_TARGET_VIEW_DESC rd = {0}, *prd = NULL;
    if (d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) { rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; prd = &rd; }
    if (d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS) { rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; prd = &rd; }
    if (prd) { rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; }
    HRESULT hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, prd, &g_rtv);
    ID3D11Texture2D_Release(bb);
    g_W = (float)d.Width; g_H = (float)d.Height;
    logf_("backbuffer %ux%u fmt %d rtv %08lx", d.Width, d.Height, d.Format, hr);
    return SUCCEEDED(hr);
}

/* ------------------------------------------------------------------ quads + text */
static u32 rgba(int r, int g, int b, int a) { return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24); }

static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, u32 c) {
    if (g_nv + 6 > MAXV) return;
    float X0 = x0 / g_W * 2 - 1, X1 = x1 / g_W * 2 - 1, Y0 = 1 - y0 / g_H * 2, Y1 = 1 - y1 / g_H * 2;
    Vtx a = {X0, Y0, u0, v0, c}, b = {X1, Y0, u1, v0, c}, d = {X0, Y1, u0, v1, c}, e = {X1, Y1, u1, v1, c};
    g_v[g_nv++] = a; g_v[g_nv++] = b; g_v[g_nv++] = d; g_v[g_nv++] = b; g_v[g_nv++] = e; g_v[g_nv++] = d;
}
static void rect(float x0, float y0, float x1, float y1, u32 c) { quad(x0, y0, x1, y1, -1, 0, -1, 0, c); }
/* an item's icon (square, sz px) at x, y; returns 1 when drawn */
static int icon(int id, float x, float y, float sz) {
    if (!g_isrv || id <= 0 || id >= 512 || !g_imap[id] || g_niv + 6 > MAXIV) return 0;
    int c = g_imap[id] - 1, cx = c % g_icols, cy = c / g_icols;
    float u0 = (float)cx / g_icols, u1 = (float)(cx + 1) / g_icols, v0 = (float)cy / g_irows, v1 = (float)(cy + 1) / g_irows;
    float X0 = x / g_W * 2 - 1, X1 = (x + sz) / g_W * 2 - 1, Y0 = 1 - y / g_H * 2, Y1 = 1 - (y + sz) / g_H * 2;
    u32 w = 0xffffffffu;
    Vtx a = {X0, Y0, u0, v0, w}, b = {X1, Y0, u1, v0, w}, d = {X0, Y1, u0, v1, w}, e = {X1, Y1, u1, v1, w};
    g_iv[g_niv++] = a; g_iv[g_niv++] = b; g_iv[g_niv++] = d; g_iv[g_niv++] = b; g_iv[g_niv++] = e; g_iv[g_niv++] = d;
    return 1;
}
static float text_w(const char *s, float px);
/* copy s into o, cut with "..." so it is at most maxw wide */
static void fit_text(char *o, size_t n, const char *s, float maxw, float px) {
    snprintf(o, n, "%s", s);
    if (text_w(o, px) <= maxw) return;
    size_t L = strlen(o);
    while (L > 1) { L--; while (L > 1 && o[L - 1] == ' ') L--; if (L + 4 > n) continue; memcpy(o + L, "...", 4); if (text_w(o, px) <= maxw) return; }
}

/* digits all take the widest digit's space (and are centred in it), so a ticking time never changes a box's width */
static float digit_adv(void) {
    static float d = 0; if (d > 0) return d;
    for (int c = '0'; c <= '9'; c++) if (g_gl[c].adv > d) d = (float)g_gl[c].adv;
    return d;
}
static float adv_of(unsigned ch) { return (ch >= '0' && ch <= '9') ? digit_adv() : (float)g_gl[ch].adv; }
static float text_w(const char *s, float px) {
    float k = px / g_cell, w = 0;
    for (; *s; s++) { unsigned ch = (unsigned char)*s; if (ch >= 128) ch = '?'; w += adv_of(ch) * k; }
    return w;
}
static void text_raw(float x, float y, const char *s, float px, u32 c) {
    float k = px / g_cell;
    for (; *s; s++) {
        unsigned ch = (unsigned char)*s; if (ch >= 128) ch = '?';
        Glyph *g = &g_gl[ch];
        float a = adv_of(ch), dx = (a - g->adv) * 0.5f * k;   /* digits: centred in the widest digit's space */
        if (g->w > 0)
            quad(x + dx, y, x + dx + g->w * k, y + g_cell * k, (float)g->x / g_aw, (float)g->y / g_ah,
                 (float)(g->x + g->w) / g_aw, (float)(g->y + g_cell) / g_ah, c);
        x += a * k;
    }
}
/* HUD look: black outline, then the colour */
static void text(float x, float y, const char *s, float px, u32 c) {
    float o = px * 0.06f; if (o < 1) o = 1;
    u32 sh = rgba(0, 0, 0, 230);
    text_raw(x - o, y, s, px, sh); text_raw(x + o, y, s, px, sh);
    text_raw(x, y - o, s, px, sh); text_raw(x, y + o, s, px, sh);
    text_raw(x + o, y + o, s, px, sh);
    text_raw(x, y, s, px, c);
}

/* ------------------------------------------------------------------ game data */
typedef struct { const char *title, *place; int kind, found, trk, cur, here, safe, hostile; long long left, len; } Open;
/* Infinity order: following Frank first, then rescued, then in Frank's area, then by place, then by name (<0: a goes first) */
static int inf_cmp(const Open *a, const Open *b) {
    int ra = a->safe ? 2 : a->hostile ? 1 : 0, rb = b->safe ? 2 : b->hostile ? 1 : 0;   /* following, hostile, rescued */
    if (ra != rb) return ra - rb;
    if (a->here != b->here) return b->here - a->here;
    int c = strcmp(a->place, b->place); return c ? c : strcmp(a->title, b->title);
}

static int hhmm_min(int t) { int d = t / 10000, r = t % 10000; return d * 1440 + (r / 100) * 60 + r % 100; }

static void fmt_real(char *o, long long ticks) {
    long long s = ticks / TPS_REAL; if (s < 0) s = 0;
    if (s >= 3600) sprintf(o, "%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else sprintf(o, "%lld:%02lld", s / 60, s % 60);
}
static void fmt_game(char *o, long long ticks) {
    long long m = ticks / TPM; if (m < 0) m = 0;
    if (m >= 60) sprintf(o, "%lldh %02lldm", m / 60, m % 60); else sprintf(o, "%lldm", m);
}

static int g_inf;   /* this frame: Infinity / Rogue survivor list */
static void more_text(char *o, int no, int show, int page, int npages) {
    if (g_pages && npages > 1) sprintf(o, "Page %d of %d  -  %d %s", page + 1, npages, no, g_inf ? "found" : "open");
    else sprintf(o, "+%d more %s", no - show, g_inf ? "found" : "open");
}

/* survivor records by npc number this frame: state (+0x44), area (+0x10), hp (+0x18); present 0 = no record */
typedef struct { unsigned char present; unsigned st; unsigned short area; int hp; u64 rec; } PeopleRow;
static PeopleRow g_ppl[256];
static unsigned short g_curArea;
static void scan_people(void) {
    memset(g_ppl, 0, sizeof g_ppl); g_curArea = 0xffff;
    u64 am = rq(g_base + 0x1945f70); if (am && readable((void *)(am + 0x40), 2)) g_curArea = *(unsigned short *)(am + 0x40);
    u64 rm = rq(g_base + 0x1946660); if (!rm || !readable((void *)(rm + 0x48), 0x18)) return;
    unsigned cnt = *(unsigned *)(rm + 0x48); if (cnt > 160) cnt = 160;
    u64 lst = rq(rm + 0x58); if (!lst || !readable((void *)lst, cnt * 8)) return;
    for (unsigned i = 0; i < cnt; i++) {
        u64 r = ((u64 *)lst)[i]; if (!r || !readable((void *)r, 0xa0)) continue;
        u64 p = *(u64 *)(r + 8); unsigned len = 0; char t[32] = {0};
        if (!p || !readable((void *)(p + 4), 4)) continue;
        len = *(unsigned *)(p + 4); if (!len || len > 30 || !readable((void *)(p + 8), len)) continue;
        memcpy(t, (void *)(p + 8), len);
        for (char *q = t; q[0] && q[1] && q[2] && q[3] && q[4]; q++)
            if ((q[0] | 32) == 'n' && (q[1] | 32) == 'p' && (q[2] | 32) == 'c') {
                char hx[3] = {q[3], q[4], 0}; char *e; long n = strtol(hx, &e, 16);
                if (*e == 0 && n >= 0 && n < 256) {
                    PeopleRow *o = &g_ppl[n]; o->present = 1; o->rec = r;
                    o->st = *(unsigned *)(r + 0x44); o->area = *(unsigned short *)(r + 0x10); o->hp = *(int *)(r + 0x18);
                }
                break;
            }
    }
}

static unsigned char g_found[96];   /* psychopath scoops met this run (kept until the scoop is over) */
static unsigned char g_done[96];    /* scoops turned in / beaten this run: never listed again (Nick: Jeff came back as "found") */
static long long g_lastNow = -1;
static int g_trk, g_cur;   /* this item: tracked by the game / under the watch cursor */
#define RVA_SCOOPMGR 0x19469C8
#define OFF_GAMEMODE 0x20e1c   /* main +0x20e1c bit 2 (4) = Infinity Mode (also Rogue runs) */
static const char *area_name(int a);
static const char *npc_name(int n) {
    for (int i = 0; i < g_nnames; i++) {
        char hx[3] = {g_names[i].id[0], g_names[i].id[1], 0}; char *e;
        if (strtol(hx, &e, 16) == n && *e == 0) return g_names[i].name;
    }
    return NULL;
}

/* Infinity / Rogue list memory (Nick 2026-12-10: "scoops stay until that person is rescued or killed"). The game deletes
   the record of anyone who is not following or rescued when Frank leaves their area (0x140115600), so a Hostile Survivor
   used to drop off the list there. The clock keeps its own note of everyone found, in <game>\\scoopclock_met.txt:
   npc, state (2 / 12), area, game clock when found, game clock when rescued or killed (0 = neither). A clock that went
   back (a load or a new run) forgets what happened after it. */
#define RVA_UNITMGR 0x1cf2620      /* unit lines: line n's first unit at +0x50+0x28*n, next at +0x10 */
typedef struct { unsigned st; unsigned short area; long long met, gone; } Met;
static Met g_met[256];
static signed char g_live[256];    /* the loaded person of each record: 1 alive, -1 dead, 0 not loaded */
static int g_metLoaded;
static ULONGLONG g_liveAt;

static void met_path(char *p) { snprintf(p, MAX_PATH, "%s\\scoopclock_met.txt", g_dir); }
static void met_load(void) {
    g_metLoaded = 1;
    char p[MAX_PATH]; met_path(p);
    FILE *f = fopen(p, "r"); if (!f) return;
    int n; unsigned st, area; long long met, gone;
    while (fscanf(f, "%d %u %u %lld %lld", &n, &st, &area, &met, &gone) == 5)
        if (n >= 0 && n < 256 && (st == 2 || st == 12)) { g_met[n].st = st; g_met[n].area = (unsigned short)area; g_met[n].met = met; g_met[n].gone = gone; }
    fclose(f);
}
static void met_save(void) {
    char p[MAX_PATH]; met_path(p);
    FILE *f = fopen(p, "w"); if (!f) return;
    for (int n = 0; n < 256; n++) if (g_met[n].st) fprintf(f, "%d %u %u %lld %lld\n", n, g_met[n].st, g_met[n].area, g_met[n].met, g_met[n].gone);
    fclose(f);
}

/* is each found person's body loaded, and alive? A record's life is only written when Frank leaves, so a kill is read
   from the person: the unit whose +0x1d48 is that record, life +0x12ec of +0x12e8 */
static void scan_live(void) {
    memset(g_live, 0, sizeof g_live);
    u64 mgr = rq(g_base + RVA_UNITMGR); if (!mgr) return;
    for (int line = 1; line < 0x1e; line++) {
        u64 u = rq(mgr + 0x50 + 0x28 * line);
        for (int guard = 0; u > 0x10000 && guard < 4096; guard++, u = rq(u + 0x10)) {
            u64 r = rq(u + 0x1d48); if (r < 0x10000) continue;
            for (int n = 0; n < 256; n++) if (g_ppl[n].present && g_ppl[n].rec == r) {
                if (!readable((void *)(u + 0x12e8), 8)) break;
                int mx = *(int *)(u + 0x12e8), hp = *(int *)(u + 0x12ec);
                if (mx > 0 && mx < 1000000 && g_live[n] != 1) g_live[n] = hp > 0 ? 1 : -1;
                break;
            }
        }
    }
}

static void met_update(long long now) {
    int changed = 0;
    if (!g_metLoaded) met_load();
    if (GetTickCount64() - g_liveAt >= 250) { g_liveAt = GetTickCount64(); scan_live(); }
    for (int n = 0; n < 256; n++) {
        Met *m = &g_met[n]; PeopleRow *pp = &g_ppl[n];
        if (m->st && m->met > now) { memset(m, 0, sizeof *m); changed = 1; }
        if (m->st && m->gone > now) { m->gone = 0; changed = 1; }
        if (!g_surv[n] || !pp->present) continue;               /* no record: what was noted stays */
        int found = pp->st == 2 || pp->st == 12;
        int dead = g_live[n] == -1 || (found && g_live[n] == 0 && pp->hp <= 0);
        if (pp->st == 4 || pp->st == 7 || dead) {               /* rescued, turned zombie, or killed */
            if (m->st && !m->gone) { m->gone = now ? now : 1; changed = 1; }
        } else if (found) {
            if (!m->st) { m->met = now; changed = 1; }
            if (m->st != pp->st || m->area != pp->area || m->gone) changed = 1;
            m->st = pp->st; m->area = pp->area; m->gone = 0;
        }                                                       /* a fresh "not met" record from the area file: stays */
    }
    if (changed) met_save();
}

/* paused for longer than a hit freeze: every weapon hit sets the same pause bit for 0.07-0.1 s (memory watch,
   Nick's fire axe, 2026-12-14), which made the scoop box blink; menus, map and game over stay paused much longer */
static int paused_long(u64 main) {
    static unsigned long long since;
    int p = !readable((void *)(main + OFF_PAUSE), 1) || (*(const unsigned char *)(main + OFF_PAUSE) & 0x40);
    if (!p) { since = 0; return 0; }
    unsigned long long now = GetTickCount64();
    if (!since) since = now;
    return now - since > 250;
}

static void build_clock(u64 main) {
    /* paused (pause menu, map, notebook, game over): hidden, it covered the map's DATA panel */
    if (paused_long(main)) return;
    u64 task = rq(main + OFF_TASK); if (!task || !readable((void *)(task + OFF_CLOCK), 4)) return;
    long long now = *(u32 *)(task + OFF_CLOCK);
    const unsigned char *flags = readable((void *)(main + OFF_FLAGS), 0x200) ? (const unsigned char *)(main + OFF_FLAGS) : NULL;
    const unsigned char *rows = (const unsigned char *)(g_base + RVA_ROWS);
    const int *wins = (const int *)(g_base + RVA_WINS);
    scan_people();
    /* the game's own scoop list: scoop manager [exe+0x19469C8] + 0x38, 8 slots x 7 bytes {row index, state 1..4} */
    const unsigned char *slots = NULL;
    { u64 mg = rq(g_base + RVA_SCOOPMGR); if (mg && readable((void *)(mg + 0x38), 0x3a)) slots = (const unsigned char *)(mg + 0x38); }
    /* a load or new game puts the clock back: forget what was met / turned in */
    if (now < g_lastNow) { memset(g_found, 0, sizeof g_found); memset(g_done, 0, sizeof g_done); }
    g_lastNow = now;
    /* the game's own scoop pick (watch screen logic, still running with its graphics hidden):
       tracked = scoop manager +0x71 on, slot +0x70 (Frank's guide arrow follows it, 0x1400EC700 -> 0x140099DE0);
       watch cursor = cockpit +0x669 = n-th open slot, while the watch is up (cockpit +0x663 == 1; seen in game 2026-12-07:
       Tab -> +0x663 1, down arrow -> +0x669 0,1,2, Interact -> watch closed) */
    int trkRow = -1, curRow = -1;
    if (slots) {
        const unsigned char *mgb = slots - 0x38;
        if (mgb[0x71] && mgb[0x70] < 8 && slots[mgb[0x70] * 7 + 1] >= 1 && slots[mgb[0x70] * 7 + 1] <= 3) trkRow = slots[mgb[0x70] * 7];
        u64 ck = rq(main + 0x20dd0);
        if (ck && readable((void *)(ck + 0x660), 0x98) && *(unsigned char *)(ck + 0x663) == 1) {
            int want = *(unsigned char *)(ck + 0x669), n = 0;
            for (int j = 0; j < 8; j++) if (slots[j * 7 + 1] >= 1 && slots[j * 7 + 1] <= 3) { if (n == want) { curRow = slots[j * 7]; break; } n++; }
        }
    }

    Open cs[16] = {0}; int nc = 0;     /* STORY SCOOPS: case deadlines (zeroed: story rows never set safe/hostile/here; 72 Hour flicker, Nick 2026-12-12) */
    Open open[96] = {0}; int no = 0;    /* SURVIVOR SCOOPS: survivors + psychopaths */
    const char *next = NULL; long long nextIn = 0;
    const char *nextCase = NULL; long long nextCaseIn = 0;
    /* Infinity / Rogue (Nick 2026-12-08): no story scoops or scoop places (people are spawned elsewhere there):
       one row per rescuable survivor alive and not yet rescued, their name and the area their record says they are in */
    int inf = readable((void *)(main + OFF_GAMEMODE), 1) && (*(const unsigned char *)(main + OFF_GAMEMODE) & 4);
    g_inf = inf;
    static int lastInf = -1; if (inf != lastInf) { logf_("clock: %s list", inf ? "Infinity survivor" : "scoop"); lastInf = inf; }
    if (inf) {
        met_update(now);
        for (int n = 0; n < 256 && no < 96; n++) {
            Met *m = &g_met[n];
            /* Nick 2026-12-08/09: survivors only once found (Rogue is about psychopaths): Frank has talked to them, so their
               record said following (2) or hostile (12). They stay until rescued or killed (Nick 2026-12-10), see
               met_update. "<name>, Hostile Survivor, <area>" / "Peaceful Survivor" (Nick 2026-12-09) */
            if (!g_surv[n] || !m->st || m->gone) continue;
            int area = m->area;
            const char *an = NULL;
            for (int j = 0; j < g_niareas; j++) if (g_iareas[j].area == area) { an = g_iareas[j].name; break; }
            if (!an) an = area_name(area);
            if (!an && g_spawn[n] >= 0) {                 /* no usable area in the record: the Rogue noon spot */
                for (int j = 0; j < g_niareas; j++) if (g_iareas[j].area == g_spawn[n]) { an = g_iareas[j].name; break; }
                if (!an) an = area_name(g_spawn[n]);
            }
            const char *nm = npc_name(n);
            static char pl[96][64];
            Open *o = &open[no];
            snprintf(pl[no], sizeof pl[no], "%s Survivor%s%s", m->st == 12 ? "Hostile" : "Peaceful", an ? ", " : "", an ? an : "");
            no++; memset(o, 0, sizeof *o);
            o->title = nm ? nm : "Survivor"; o->place = pl[o - open]; o->kind = 0;
            o->found = 1; o->hostile = m->st == 12; o->left = -1; o->len = 0;
            o->here = area == g_curArea;
        }
        goto listed;
    }
    for (int i = 0; i < g_nitems; i++) {
        Item *it = &g_items[i];
        long long s, e; int over = 0, found = 0, met = 0;
        g_trk = g_cur = 0;
        if (it->kind == 2) {
            if (!g_cases) continue;
            s = (long long)it->start * TPM; e = (long long)it->end * TPM;
        } else {
            int smin = 0x7fffffff, emax = 0, okw = 0, given = 0, trk = 0, cur = 0;
            for (int k = 0; k < it->nrows; k++) {
                int r = it->rows[k]; if (r < 0 || r >= NROWS) continue;
                if (slots) for (int j = 0; j < 8; j++) if (slots[j * 7] == r && slots[j * 7 + 1] >= 1 && slots[j * 7 + 1] <= 3) given = 1;
                if (r == trkRow) trk = 1;
                if (r == curRow) cur = 1;
                const unsigned char *row = rows + r * 0x2c;
                int w = *(const int *)(row + 0x10);
                if (w < 0 || w >= NWINS || wins[w * 3] != w) continue;
                int st = wins[w * 3 + 1], en = wins[w * 3 + 2];
                if (st <= 0 || en <= st) continue;
                okw = 1;
                if (st < smin) smin = st;
                if (en > emax) emax = en;
                int fl = *(const int *)(row + 0x18);
                if (row[8] && flags && fl > 0 && fl < 0x1000 && (flags[fl >> 3] >> (fl & 7) & 1)) over = 1;
            }
            if (!okw) continue;
            s = (long long)hhmm_min(smin) * TPM; e = (long long)hhmm_min(emax) * TPM;
            /* found: survivors following Frank (until returned: state 4); psychopath met (until beaten: over) */

            if (it->kind == 0) {
                int dead = 0, alive = 0;
                for (int k = 0; k < it->nnpc; k++) { PeopleRow *pp = &g_ppl[it->npc[k]];
                    if (pp->present && pp->st == 4 && i < 96) g_done[i] = 1;            /* turned in */
                    if (pp->present && pp->st == 2 && pp->hp > 0) found = 1;
                    if (pp->present && pp->st && pp->st != 4) { if (pp->hp > 0) { met = 1; alive = 1; } else dead = 1; } }
                if (dead && !alive && i < 96) g_done[i] = 1;                              /* everyone met is dead */
            } else if (i < 96) {
                if (over) g_found[i] = 0;
                else if (s <= now)
                    for (int k = 0; k < it->nnpc; k++) { PeopleRow *pp = &g_ppl[it->npc[k]]; if (pp->present && pp->hp > 0 && pp->area == g_curArea) g_found[i] = 1; }
                found = g_found[i] && !over;
            }
            /* a survivor scoop's flag can be set while its people still follow Frank (Nick Dec 14: Burt and Aaron in
               Leisure Park, both following, flags 0x359/0x362 set, the scoop vanished): keep it while they follow */
            /* Nick Dec 14: a survivor scoop is not over until they are rescued: once met, it stays (found while
               following) until turned in or dead, whatever the scoop's flag or time window says */
            if (it->kind == 0 && met) over = 0;
            if (over && i < 96) g_done[i] = 1;
            if (i < 96 && g_done[i]) continue;                                          /* done: never back */
            /* only what the game has given: on its scoop list, or the person found */
            if (!found && !given && !met) continue;
            g_trk = trk; g_cur = cur;
        }
        if ((found || met || (s <= now && now < e && !over))) {
            Open *o = it->kind == 2 ? (nc < 16 ? &cs[nc++] : NULL) : (no < 96 ? &open[no++] : NULL);
            if (o) { o->title = it->title; o->place = it->place; o->kind = it->kind; o->found = found; o->left = e - now; o->len = e - s;
                     o->trk = g_trk; o->cur = g_cur; }
        } else if (now < s && it->kind == 2) { if (!nextCase || s - now < nextCaseIn || (s - now == nextCaseIn && strcmp(it->title, nextCase) < 0)) { nextCase = it->title; nextCaseIn = s - now; } }
        else if (now < s && (!next || s - now < nextIn)) { next = it->title; nextIn = s - now; }
    }
    if (g_ot && flags && no < 96) {                    /* Otis's door scoop (no time limit: gold, no clock) */
        unsigned d = *(const unsigned *)(flags + 0x40);
        /* Nick Dec 15: it should come up by itself "like a true scoop": it is on from the moment the door is welded
           (story event MAIN 0x100 on, MAIN5 0x1 off: the same test as the game's weld message, areahits100 #6;
           MAIN = dword 8, MAIN5 = dword 4, read from the spot field table 0x98 + 4 * n), or once the weld message
           was read (bit 31), until the door is open (bit 30). */
        unsigned mn = *(const unsigned *)(flags + 0x20), m5 = *(const unsigned *)(flags + 0x10);
        int welded = (mn & 0x100u) && !(m5 & 0x1u);
        (void)welded;
        if ((d & 0x08000000u) && !(d & 0x40000000u)) {   /* only once Otis's call came (Nick Dec 15) */
            Open *o = &open[no++]; memset(o, 0, sizeof *o);
            o->title = g_otTitle; o->place = (d & 0x10000000u) ? g_otPlace[1] : (d & 0x20000000u) ? g_otPlace[2] : g_otPlace[0];
            o->left = -1;
        }
    }
listed:
    /* found first, then by time left (Infinity: found, then in Frank's area, then by place and name) */
    if (inf) for (int a = 1; a < no; a++) {
        Open t = open[a]; int b = a - 1;
        while (b >= 0 && inf_cmp(&t, &open[b]) < 0) { open[b + 1] = open[b]; b--; }
        open[b + 1] = t;
    }
    else for (int a = 1; a < no; a++) {
        Open t = open[a]; int b = a - 1;
        while (b >= 0 && (open[b].found < t.found || (open[b].found == t.found && open[b].left > t.left))) { open[b + 1] = open[b]; b--; }
        open[b + 1] = t;
    }
    for (int a = 1; a < nc; a++) { Open t = cs[a]; int b = a - 1; while (b >= 0 && cs[b].left > t.left) { cs[b + 1] = cs[b]; b--; } cs[b + 1] = t; }
    if (nc > 1) nc = 1;                  /* the current case only */
    /* the story case is one of the game's watch slots too (row type byte +1: 6 = case, 7 = overtime):
       cursor / tracked on it -> mark the Story line (Nick: picking worked, but never on the story scoop) */
    int caseCur = curRow >= 0 && curRow < NROWS && (rows[curRow * 0x2c + 1] == 6 || rows[curRow * 0x2c + 1] == 7);
    int caseTrk = trkRow >= 0 && trkRow < NROWS && (rows[trkRow * 0x2c + 1] == 6 || rows[trkRow * 0x2c + 1] == 7);
    if (nc) { cs[0].cur = caseCur; cs[0].trk = caseTrk; }
    /* the game's active story case by its story progress number: shown as the one story line (time from the open case, if any) */
    static Open story; const char *stitle = NULL;
    { u64 so = rq(main + 0x20dc0); if (so && readable((void *)(so + 0x150), 4)) { unsigned P = *(unsigned *)(so + 0x150);
        for (int i = 0; i < g_nstory; i++) if ((int)P >= g_story[i].lo && (int)P <= g_story[i].hi) { stitle = g_story[i].title; break; } } }
    if (stitle && g_cases && !inf) {
        story.title = stitle; story.place = ""; story.kind = 2; story.found = 0; story.trk = caseTrk; story.cur = caseCur;
        if (nc) { story.left = cs[0].left; story.len = cs[0].len; } else { story.left = -1; story.len = 0; }
        cs[0] = story; nc = 1;
    }
    /* Nick Dec 15: "the stupid case 2 sitting there": a case shows only when the game's story progress is in one
       (stitle), never from its time window alone */
    if (!stitle) nc = 0;

    float k = g_H / 1080.0f * g_size / 100.0f;
    float big = 40 * k, row = 24 * k, small = 17 * k, hdr = 15 * k, pad = 12 * k, gap = 6 * k;
    int show = no < g_maxrows ? no : g_maxrows;
    int npages = show ? (no + show - 1) / show : 1, page = 0;
    if (g_pages && npages > 1) page = (int)((GetTickCount64() / PAGE_MS) % (unsigned long long)npages);
    for (int i = 0; i < no; i++) if (open[i].cur && show) { page = i / show; break; }   /* the watch cursor's page stays up */
    int first = page * show, shown = no - first < show ? no - first : show;
    int anyPlace = 0; if (g_where) for (int i = 0; i < no; i++) if (open[i].place && open[i].place[0]) anyPlace = 1;
    float prow = anyPlace ? small + 1 * k : 0;   /* the place line under a title */
    float srow = row + prow + 10 * k + gap, crow = row + 10 * k + gap;
    char tbuf[32], dbuf[16], lbuf[32], sbuf[96];
    long long mins = now / TPM;
    int hh = (int)(mins / 60 % 24), mm = (int)(mins % 60);
    sprintf(tbuf, "%d:%02d %s", hh % 12 ? hh % 12 : 12, mm, hh < 12 ? "AM" : "PM");
    sprintf(dbuf, "SEPT %d", 18 + (int)(mins / 1440));

    /* the time has its own box, as wide as the widest time ("12:00 PM", "SEPT 22"), so it never changes size (Nick) */
    float TW = text_w("12:00 PM", big) + 24 * k + text_w("SEPT 22", small), TH = pad + big + pad - 4 * k;
    /* list width: time-left column as wide as its longest form, so counting down never changes the box */
    /* Nick Dec 14: "the clock moving in game time and the scoop clock in real time can get confusing": with real on,
       the countdown switches every 4 s between real time and game time and says which ("1:23:45 REAL" / "5h 30m GAME") */
    int showReal = g_real && (GetTickCount64() / 4000) % 2 == 0;
    float lw = text_w(g_real ? "0:00:00 REAL" : "00h 00m", row); if (g_real && text_w("00h 00m GAME", row) > lw) lw = text_w("00h 00m GAME", row); if (text_w("FOUND", row) > lw) lw = text_w("FOUND", row);
    if (inf && text_w("RESCUED", row) > lw) lw = text_w("RESCUED", row);
    if (inf && text_w("HOSTILE", row) > lw) lw = text_w("HOSTILE", row);
    float W = 0;
    for (int i = 0; i < no + nc; i++) {                /* all of them, so the width stays put while paging */
        Open *o = i < no ? &open[i] : &cs[i - no];
        float w = text_w(o->title, row) + 24 * k + lw + text_w("> ", row);
        if (w > W) W = w;
        if (anyPlace && i < no && o->place[0]) { w = text_w(o->place, small); if (w > W) W = w; }
    }
    if (no > show) { more_text(sbuf, no, show, page, npages); float w = text_w(sbuf, small); if (w > W) W = w; }
    if (g_next && next) { fmt_game(lbuf, nextIn); snprintf(sbuf, sizeof sbuf, "Next: %s in %s", next, lbuf); float w = text_w(sbuf, small); if (w > W) W = w; }
    if (W < 300 * k) W = 300 * k;
    float WMAX = g_W * 0.235f; if (WMAX < 300 * k) WMAX = 300 * k;   /* Nick 2026-12-16: scoops a little narrower */
    if (W > WMAX) W = WMAX;
    float H = pad
            + (nc ? hdr + gap + nc * crow : 0)
            + (no ? hdr + gap + show * srow : (nc ? 0 : row + gap))
            + (no > show ? small + gap : 0) + (g_next && next ? small + gap : 0) + pad;
    float margin = 28 * k, bgap = 6 * k;
    float x = (g_corner & 1) ? g_W - W - pad * 2 - margin : margin;
    float tx = (g_corner & 1) ? g_W - TW - pad * 2 - margin : margin;
    /* top: just under the game's LIFE panel (left) / item box (right); bottom: above the "KILLED" counter.
       time box first, the list box under it */
    int nobox = inf && !no;                       /* Infinity, nobody found yet: the time box only (Nick) */
    float ty = (g_corner & 2) ? g_H * 0.86f - (nobox ? 0 : H + bgap) - TH : g_H * 0.215f;
    float y = ty + TH + bgap;

    u32 white = rgba(255, 255, 255, 255), gold = rgba(244, 197, 66, 255), red = rgba(255, 90, 74, 255), dim = rgba(215, 218, 222, 255);
    u32 blue = rgba(110, 180, 255, 255), orange = rgba(255, 140, 40, 255);
    g_edge[g_corner] = (g_corner & 2) ? ty : y + H; g_ewid[g_corner] = W + pad * 2;
    rect(tx, ty, tx + TW + pad * 2, ty + TH, rgba(0, 0, 0, 110));
    rect(tx, ty, tx + 4 * k, ty + TH, gold);
    text(tx + pad, ty + pad - 4 * k, tbuf, big, gold);
    text(tx + pad + TW - text_w(dbuf, small), ty + pad + 4 * k, dbuf, small, white);
    if (nobox) { g_edge[g_corner] = (g_corner & 2) ? ty : ty + TH; g_ewid[g_corner] = TW + pad * 2; return; }
    rect(x, y, x + W + pad * 2, y + H, rgba(0, 0, 0, 110));
    rect(x, y, x + 4 * k, y + H, gold);
    float cx = x + pad, cy = y + pad;
#define SECTION(name) do { text(cx, cy, name, hdr, gold); \
        rect(cx + text_w(name, hdr) + 8 * k, cy + hdr * 0.55f, cx + W, cy + hdr * 0.55f + 2 * k, rgba(244, 197, 66, 140)); cy += hdr + gap; } while (0)
    if (!no && !nc) { text(cx, cy, inf ? "No survivors left" : "No scoop open", row, dim); cy += row + gap; }
    for (int pass = 0; pass < 2; pass++) {
        Open *L = pass ? open : cs; int a = pass ? first : 0, b = pass ? first + shown : nc;
        if (pass == 0 && !nc) {                      /* no case open: show the next one and when it starts */
            (void)nextCaseIn; continue;               /* Nick: only the active case shows, never the next one */
            if (!nextCase) continue;
            SECTION("STORY SCOOPS");
            fmt_game(lbuf, nextCaseIn); snprintf(sbuf, sizeof sbuf, "in %s", lbuf);
            text(cx, cy, nextCase, row, dim);
            text(x + pad + W - text_w(sbuf, row), cy, sbuf, row, dim);
            cy += row + 3 * k; rect(cx, cy, cx + W, cy + 5 * k, rgba(255, 255, 255, 50)); cy += 7 * k + gap;
            continue;
        }
        if (pass == 1 && !no) continue;
        SECTION(pass ? (inf ? "SURVIVORS FOUND" : "SURVIVOR/BOSS SCOOPS") : "STORY SCOOPS");
        for (int i = a; i < b; i++) {
            Open *o = &L[i];
            /* time left: yellow, then orange, then red near the close (like the game's own case display) */
            float fl = o->len > 0 ? (float)o->left / (float)o->len : 0;
            u32 col = o->found ? blue : o->left < 0 ? gold : (o->left < 60LL * TPM || fl <= 0.15f) ? red : fl <= 0.40f ? orange : gold;
            if (o->safe) { strcpy(lbuf, "RESCUED"); col = rgba(120, 230, 140, 255); }
            else if (o->hostile) { strcpy(lbuf, "HOSTILE"); col = red; }
            else if (o->found) strcpy(lbuf, "FOUND"); else if (o->left < 0) lbuf[0] = 0; else if (showReal) { fmt_real(lbuf, o->left); strcat(lbuf, " REAL"); } else { fmt_game(lbuf, o->left); if (g_real) strcat(lbuf, " GAME"); }
            if (o->cur) rect(cx - 6 * k, cy - 3 * k, cx + W + 6 * k, cy + row + 3 * k, rgba(244, 197, 66, 70));   /* watch cursor */
            if (o->trk) text(cx, cy, "> ", row, gold);
            { char tt[96]; fit_text(tt, sizeof tt, o->title, W - text_w("> ", row) - lw - 14 * k, row);
              text(cx + text_w("> ", row), cy, tt, row, o->trk ? gold : white); }
            text(x + pad + W - text_w(lbuf, row), cy, lbuf, row, col);
            cy += row + 3 * k;
            if (pass && anyPlace) { if (o->place[0]) { char pp[96]; fit_text(pp, sizeof pp, o->place, W, small); text(cx, cy - 2 * k, pp, small, dim); } cy += prow; }
            float f = (o->found || o->left < 0) ? 1.0f : (o->len > 0 ? (float)o->left / (float)o->len : 0); if (f > 1) f = 1; if (f < 0) f = 0;
            if (!inf) {                                   /* Infinity: no deadlines, no time bar */
                rect(cx, cy, cx + W, cy + 5 * k, rgba(255, 255, 255, 50));
                rect(cx, cy, cx + W * f, cy + 5 * k, col);
            }
            cy += 7 * k + gap;
        }
        if (pass) cy += (show - shown) * srow;   /* last page: keep the box the same size */
    }
#undef SECTION
    if (no > show) { more_text(sbuf, no, show, page, npages); text(cx, cy, sbuf, small, dim); cy += small + gap; }
    if (g_next && next) { fmt_game(lbuf, nextIn); snprintf(sbuf, sizeof sbuf, "Next: %s in %s", next, lbuf); text(cx, cy, sbuf, small, dim); }
}

/* ------------------------------------------------------------------ party box */
#define RVA_RECMGR   0x1946660   /* survivor records: list +0x58, count +0x48 */
#define RVA_AREAMGR  0x1945f70   /* current area word at +0x40 */
#define OFF_COCKPIT  0x20dd0     /* main -> HUD (uCockpit): follower nodes +0x760[8], count bytes +0x758/+0x759 */
#define IMG_SIZE     0x2000000

static int rd(u64 a, void *o, size_t n) { if (!a || !readable((void *)a, n)) return 0; memcpy(o, (void *)a, n); return 1; }
static int ri(u64 a) { int v = 0; rd(a, &v, 4); return v; }

typedef struct {
    u64 rec, person;
    char name[48], extra[48];       /* extra: place (Away) or the healing pocket item (green) */
    int hp, max, sect, party, pocket;   /* pocket: extra is the pocket item */
    char weap[48]; float wf; int wkind;   /* wkind 0 none, 1 wear bar (wf), 2 ammo text in weap */
    int wid, fid;                        /* item ids of the weapon in hand and the healing pocket (icons) */
} Person;

static const char *area_name(int a) { for (int i = 0; i < g_nareas; i++) if (g_areas[i].area == a) return g_areas[i].name; return NULL; }
static const char *weap_name(int id) { for (int i = 0; i < g_nweaps; i++) if (g_weaps[i].id == id) return g_weaps[i].name; return NULL; }

static void rec_name(u64 rec, char *o, size_t n) {
    char s[32] = {0};
    u64 p = rq(rec + 8);                 /* game string: u32 refs, u32 length, then the text ("uNpc0e") */
    unsigned len = 0;
    if (p && rd(p + 4, &len, 4) && len > 0 && len < 31 && readable((void *)(p + 8), len)) { memcpy(s, (void *)(p + 8), len); s[len] = 0; }
    for (char *t = s; t[0] && t[1] && t[2] && t[3] && t[4]; t++) {
        if ((t[0] | 32) == 'n' && (t[1] | 32) == 'p' && (t[2] | 32) == 'c') {
            for (int i = 0; i < g_nnames; i++)
                if ((g_names[i].id[0] | 32) == (t[3] | 32) && (g_names[i].id[1] | 32) == (t[4] | 32)) { snprintf(o, n, "%s", g_names[i].name); return; }
            break;
        }
    }
    snprintf(o, n, "%s", s[0] ? s : "Survivor");
}

/* the game hides its HUD in menus, events and photo mode: hide the party box with it */
static int hud_hidden(u64 main) {
    unsigned a = 0, b = 0, c = 0; unsigned char d = 0;
    rd(main + 0x203c4, &a, 4); rd(main + 0x203ac, &b, 4); rd(main + 0x203b0, &c, 4);
    u64 s = rq(g_base + 0x1cf3230); if (s) rd(s + 0x2275, &d, 1);
    /* pause menu, game over: paused. Same 250 ms rule as the scoop box (paused_long): weapon hit-freezes set
       pause bit 0x40 for ~0.1 s and made the party box blink on every hit (Dec 15 T4) */
    /* Nick Dec 15 (again): "blinks on heavy hits": heavy hits also flick 203b0 bit 0x40, 203c4 and 203ac for a moment
       (scoopclock.log: 24 hides with 203b0 20000046 alone), which hid the box at once. Now any reason has to hold
       for more than 250 ms before the box hides, like paused_long; it comes back at once. */
    int raw = (a & 0x7ffd5740) || (b & 0x8000000) || d || (c & (0x40 | 0x2000 | 0x100)) || paused_long(main);
    static unsigned long long rawSince;
    unsigned long long tnow = GetTickCount64();
    if (!raw) rawSince = 0; else if (!rawSince) rawSince = tnow;
    int hid = raw && tnow - rawSince > 250;
    static int last = -1;
    if (hid != last) { logf_("party box %s (203c4 %x 203ac %x 203b0 %x 2275 %d)", hid ? "hidden" : "shown", a, b, c, d); last = hid; }
    return hid;
}

static void weapon_of(u64 person, Person *o) {
    u64 it = rq(person + 0x1230);
    unsigned short id = 0; float fn = 0, fm = 0; short an = 0, am = 0;
    if (!it || !rd(it + 0x36fc, &id, 2) || !id) return;
    o->wid = id;
    rd(it + 0x2e24, &fn, 4); rd(it + 0x2e28, &fm, 4); rd(it + 0x2e2c, &an, 2); rd(it + 0x2e2e, &am, 2);
    const char *nm = weap_name(id);
    char buf[48]; if (!nm) { snprintf(buf, sizeof buf, "Item %d", id); nm = buf; }
    if (fm > 0 && fm < 1e6f && fn >= 0 && fn <= fm * 1.01f) { o->wkind = 1; o->wf = fn / fm; snprintf(o->weap, sizeof o->weap, "%s", nm); }
    else if (am > 0 && an >= 0 && an <= am) { o->wkind = 2; snprintf(o->weap, sizeof o->weap, "%s  %d/%d", nm, an, am); }
    else { o->wkind = 2; snprintf(o->weap, sizeof o->weap, "%s", nm); }
}

static void party_panel(Person *P, int np, int mask, int corner);

static void build_party(u64 main) {
    if (hud_hidden(main)) return;
    u64 am = rq(g_base + RVA_AREAMGR); unsigned short cur = 0; if (!am || !rd(am + 0x40, &cur, 2)) return;
    /* live people this frame (follower nodes), checked against the record they point back to */
    u64 nodeRec[8], nodePer[8]; int nn = 0;
    u64 ck = rq(main + OFF_COCKPIT);
    if (ck) {
        unsigned char c1 = 0, c2 = 0; rd(ck + 0x758, &c1, 1); rd(ck + 0x759, &c2, 1);
        int n = c1 > c2 ? c1 : c2; if (n > 8) n = 8;
        for (int i = 0; i < n; i++) {
            u64 node = rq(ck + 0x760 + i * 8); if (!node) continue;
            u64 p = rq(node + 8), r = rq(node + 0x10);
            if (!p || !r) continue;
            u64 vt = rq(p); if (vt < g_base || vt >= g_base + IMG_SIZE || rq(p + 0x1d48) != r) continue;
            nodeRec[nn] = r; nodePer[nn] = p; nn++;
        }
    }
    /* people last seen live: keeps a person when the node list is between frames */
    static u64 cRec[32], cPer[32]; static int cn; static unsigned short cArea;
    if (cur != cArea) { cn = 0; cArea = cur; }          /* new area: everyone from the old one is gone */
    for (int i = 0; i < nn; i++) {
        int k; for (k = 0; k < cn && cRec[k] != nodeRec[i]; k++);
        if (k == cn && cn < 32) cn++;
        if (k < 32) { cRec[k] = nodeRec[i]; cPer[k] = nodePer[i]; }
    }
    u64 rm = rq(g_base + RVA_RECMGR); if (!rm) return;
    unsigned cnt = 0; rd(rm + 0x48, &cnt, 4); if (cnt > 160) cnt = 160;
    u64 lst = rq(rm + 0x58); if (!lst) return;
    static Person P[160]; int np = 0;
    for (unsigned i = 0; i < cnt; i++) {
        u64 r = rq(lst + i * 8); unsigned char b[0xa0];
        if (!r || !rd(r, b, sizeof b)) continue;
        unsigned short area = *(unsigned short *)(b + 0x10);
        int max = *(int *)(b + 0x14), hp = *(int *)(b + 0x18);
        unsigned st = *(unsigned *)(b + 0x44);
        int party = (b[0x9a] & 0x40) != 0;
        /* here with Frank = the game lists them as a live follower in this area (their record's area can lag behind) */
        u64 live = 0;
        for (int k = 0; k < cn; k++) if (cRec[k] == r) {
            u64 p = cPer[k]; u64 vt = rq(p);
            if (vt >= g_base && vt < g_base + IMG_SIZE && rq(p + 0x1d48) == r && ri(p + 0x12e8) > 0) live = p;
            break;
        }
        int here = live || area == cur;
        int sect;
        if (party && st != 7) sect = here ? 0 : 2;
        else if (st == 2) sect = here ? 1 : 2;               /* a follower left in another area: Away too */
        else continue;
        Person *o = &P[np]; memset(o, 0, sizeof *o);
        o->rec = r; o->sect = sect; o->hp = hp; o->max = max; o->party = party;
        if (sect != 2) {
            if (live) {
                o->person = live; o->hp = ri(live + 0x12ec); o->max = ri(live + 0x12e8);
                if (g_pweapon) weapon_of(live, o);
            }
            /* healing pocket (dr-survivor-party): record +0x7c item id, +0x7e bit 15 = holding it in hand now */
            unsigned short pk = *(unsigned short *)(b + 0x7c), pf = *(unsigned short *)(b + 0x7e);
            if (party && pk) {
                const char *pn = weap_name(pk);
                if (pn) snprintf(o->extra, sizeof o->extra, "%s%s", pn, (pf & 0x8000) ? " (in hand)" : "");
                else snprintf(o->extra, sizeof o->extra, "Item %d%s", pk, (pf & 0x8000) ? " (in hand)" : "");
                o->pocket = 1; o->fid = pk;
            }
        } else {
            const char *an = area_name(area); snprintf(o->extra, sizeof o->extra, "%s", an ? an : "Elsewhere");
        }
        if (o->hp <= 0 || o->max <= 0) continue;          /* dead or not set up */
        rec_name(r, o->name, sizeof o->name);
        np++;
    }
    if (!np) return;
    for (int a = 1; a < np; a++) {                      /* Away: party members before other followers */
        Person t = P[a]; int b = a - 1;
        while (b >= 0 && P[b].sect == 2 && t.sect == 2 && !P[b].party && t.party) { P[b + 1] = P[b]; b--; }
        P[b + 1] = t;
    }
    if (g_psplit) {
        /* Nick 2026-12-16: three boxes, all as wide as each other: Party, then Survivors under it (left, below the game's
           bonus/alert text), and Away on the right under the scoops in pulsing red ("you left them, go back") */
        party_panel(P, np, 1, g_pcorner);
        party_panel(P, np, 2, g_pcorner);
        party_panel(P, np, 4, g_corner);
    } else party_panel(P, np, 1 | 2 | 4, g_pcorner);
}

/* heartbeat for the Away box: two quick beats every 1.1 s, 0..1 */
static float heartbeat(void) {
    float t = (float)(GetTickCount64() % 1100ULL);
    float a = t < 400 ? 1.0f - t / 400.0f : 0, b = (t >= 230 && t < 600) ? 0.7f * (1.0f - (t - 230) / 370.0f) : 0;
    a = a * a; b = b * b; return a > b ? a : b;
}

/* one box with the sections in mask (1 Party, 2 Survivors, 4 Away) at corner; stacks on what that corner already has */
static void party_panel(Person *P, int np, int mask, int corner) {
    float k = g_H / 1080.0f * g_psize / 100.0f;
    float row = 22 * k, small = 16 * k, hdr = 15 * k, pad = 12 * k, gap = 5 * k, bar = 7 * k;
    /* Nick Dec 16: party box a little bigger, weapon and food with a tiny icon each (text stays as it was) */
    float ic = 24 * k, icg = 5 * k;     /* icon size and the gap after it */
    int icons = g_isrv != NULL;
    static const char *SECT[3] = {"PARTY", "SURVIVORS", "AWAY"};
    static const int CAP[3] = {8, 6, 6};
    int cntS[3] = {0, 0, 0}; for (int i = 0; i < np; i++) if (mask & (1 << P[i].sect)) cntS[P[i].sect]++;
    if (!cntS[0] && !cntS[1] && !cntS[2]) return;
    int cap[3] = {CAP[0], CAP[1], CAP[2]};
    /* width: the same for every box (everyone counts), so Party, Survivors and Away line up (Nick 2026-12-16) */
    float W = (icons ? 290 : 260) * k;
    for (int i = 0; i < np; i++) {
        int pi = icons && P[i].sect == 0;
        float w = text_w(P[i].name, row) + (P[i].extra[0] ? 16 * k + text_w(P[i].extra, small) + (pi && P[i].fid ? ic + icg : 0) : 0);
        if (w > W) W = w;
        if (P[i].wkind) { float ww = text_w(P[i].weap, small) + (P[i].wkind == 1 ? 70 * k : 0) + (pi && P[i].wid ? ic + icg : 0); if (ww > W) W = ww; }
    }
    if (!g_psplit && g_edge[corner] > 0 && g_ewid[corner] - pad * 2 > W) W = g_ewid[corner] - pad * 2;
    float margin = 28 * k, PW = W + pad * 2, H = 0, y = 0;
    for (int tries = 0; tries < 40; tries++) {
        H = pad;
        for (int s = 0; s < 3; s++) {
            if (!cntS[s]) continue;
            H += hdr + gap;
            int shown = 0;
            for (int i = 0; i < np; i++) {
                if (P[i].sect != s || shown >= cap[s]) continue;
                shown++;
                H += row + 2 * k + bar + gap + (P[i].wkind ? ((icons && s == 0) ? ic : small) + 2 * k : 0) + ((icons && s == 0) ? 2 * k : 0);
            }
            if (cntS[s] > shown) H += small + gap;
            H += gap;
        }
        H += pad - gap;
        /* left top: under the game's bonus / alert text ("FOOD COURT DISH BROKEN BONUS!" ends near 0.30 of the screen) */
        y = (corner & 2) ? g_H * 0.86f - H : g_H * ((corner & 1) ? 0.215f : 0.305f);
        if (g_edge[corner] > 0)                          /* corner already has a box: stack */
            y = (corner & 2) ? g_edge[corner] - 10 * k - H : g_edge[corner] + 10 * k;
        int fits = (corner & 2) ? y >= g_H * 0.03f : y + H <= g_H * ((corner & 1) ? 0.86f : 0.97f);   /* right: above "KILLED" */
        if (fits) break;
        int big = -1; for (int s = 0; s < 3; s++) if (cntS[s] > 1 && cap[s] > 1 && (big < 0 || cap[s] > cap[big])) big = s;   /* drop a row from the longest */
        if (big < 0) break;
        if (cap[big] > cntS[big]) cap[big] = cntS[big];
        cap[big]--;
    }
    float x = (corner & 1) ? g_W - PW - margin : margin;
    g_edge[corner] = (corner & 2) ? y : y + H; g_ewid[corner] = PW;

    u32 white = rgba(255, 255, 255, 255), gold = rgba(244, 197, 66, 255), dim = rgba(215, 218, 222, 255);
    int away = mask == 4;                                /* the Away box on its own: red, with a heartbeat */
    float hb = away ? heartbeat() : 0;
    u32 red = rgba(255, (int)(70 + 60 * hb), (int)(60 + 50 * hb), 255);
    rect(x, y, x + PW, y + H, away ? rgba((int)(60 + 90 * hb), 0, 0, (int)(110 + 40 * hb)) : rgba(0, 0, 0, 110));
    rect(x, y, x + (4 + 3 * hb) * k, y + H, away ? red : gold);
    float cx = x + pad, cy = y + pad;
    char buf[64];
    for (int s = 0; s < 3; s++) {
        if (!cntS[s]) continue;
        if (s == 0) snprintf(buf, sizeof buf, "%s", SECT[s]);   /* Nick 2026-12-15: just "PARTY", there is only one party */
        else snprintf(buf, sizeof buf, "%s  %d", SECT[s], cntS[s]);
        text(cx, cy, buf, hdr, s == 2 ? red : gold);
        rect(cx + text_w(buf, hdr) + 8 * k, cy + hdr * 0.55f, cx + W, cy + hdr * 0.55f + 2 * k, s == 2 ? rgba(255, 90, 74, 140) : rgba(244, 197, 66, 140));
        cy += hdr + gap;
        int shown = 0;
        for (int i = 0; i < np; i++) {
            Person *o = &P[i];
            if (o->sect != s || shown >= cap[s]) continue;
            shown++;
            int pi = icons && s == 0;
            text(cx, cy, o->name, row, s == 2 ? (away ? red : rgba(255, 110, 96, 255)) : white);
            if (o->extra[0]) {
                float ex = cx + W - text_w(o->extra, small);
                text(ex, cy + (row - small) * 0.6f, o->extra, small, o->pocket ? rgba(120, 230, 140, 255) : dim);
                if (pi && o->fid) icon(o->fid, ex - icg - ic, cy + (row - ic) * 0.5f, ic);
            }
            cy += row + 2 * k + (pi ? 2 * k : 0);
            float f = (float)o->hp / (float)o->max; if (f > 1) f = 1; if (f < 0) f = 0;
            u32 col = f > 0.5f ? rgba(96, 214, 96, 255) : f > 0.25f ? gold : rgba(255, 90, 74, 255);
            if (s == 2) col = rgba(255, 90, 74, (int)(170 + 85 * hb));   /* left behind: red bar */
            rect(cx, cy, cx + W, cy + bar, rgba(0, 0, 0, 150));
            rect(cx + 1 * k, cy + 1 * k, cx + 1 * k + (W - 2 * k) * f, cy + bar - 1 * k, col);
            cy += bar + gap;
            if (o->wkind) {
                int wi = pi && o->wid && icon(o->wid, cx, cy - 2 * k, ic);
                float lh = pi ? ic : small, ty = cy - 2 * k + (lh - small) * 0.5f;
                text(cx + (wi ? ic + icg : 0), ty, o->weap, small, dim);
                if (o->wkind == 1) {
                    float bx = cx + W - 60 * k, by = ty + small * 0.35f;
                    rect(bx, by, bx + 60 * k, by + 5 * k, rgba(255, 255, 255, 50));
                    rect(bx, by, bx + 60 * k * o->wf, by + 5 * k, o->wf > 0.25f ? rgba(130, 190, 255, 255) : rgba(255, 90, 74, 255));
                }
                cy += lh + 2 * k;
            }
        }
        if (cntS[s] > shown) { snprintf(buf, sizeof buf, "+%d more", cntS[s] - shown); text(cx, cy, buf, small, dim); cy += small + gap; }
        cy += gap;
    }
}

/* ------------------------------------------------------------------ time skip (Nick 2026-12-14: "fast forward the current game
   time like the speed runs do ... when opening the watch screen, press L or R"). 72 Hour / Overtime only (not Infinity).
   Watch up = cockpit +0x663 == 1 (seen in game 2026-12-07). Input = the game's own copy (rogueshop.c read_input):
   keys [[exe+0x1CF3190]+0x1b4d8] (DirectInput), pad held mask +0x45c + n*0x678 (LB 0x100, RB 0x200).
   Clock = [[main+0x20dc0]+0x198], 108000 per game hour; never before Sept 19 12:00 PM (3888000).
   Tested in game 2026-12-14 (boot test, keyboard): +1 h, -1 h, floor at 12:00 PM, ignored with the watch closed, +4 h stable. */
#define TS_SPAD     0x1CF3190
#define TS_KEYS     0x1b4d8
#define TS_PADHELD  0x45c
#define TS_STEP     ((long long)g_skipmin * 1800LL)   /* skipmin game minutes per press (5 default; Nick Dec 15: 60 for tests) */
#define TS_MIN      3888000LL
static unsigned char g_tsk[256]; static u32 g_tsp; static ULONGLONG g_tsT; static char g_tsMsg[64];
static void time_skip(u64 main) {
    u64 sp = rq(g_base + TS_SPAD); unsigned char k[256]; u32 pad = 0;
    if (!sp || !rd(sp + TS_KEYS, k, 256)) memset(k, 0, 256);
    for (int n = 0; sp && n < 4; n++) { u32 v = 0; if (rd(sp + TS_PADHELD + n * 0x678, &v, 4)) pad |= v; }
    int back = ((k[0xCB] & 0x80) && !(g_tsk[0xCB] & 0x80)) || ((pad & 0x100) && !(g_tsp & 0x100));
    int fwd  = ((k[0xCD] & 0x80) && !(g_tsk[0xCD] & 0x80)) || ((pad & 0x200) && !(g_tsp & 0x200));
    /* Nick Dec 15: "allow the player to hold the button": held 0.4 s, then one more step every 0.15 s */
    int hb = (k[0xCB] & 0x80) || (pad & 0x100), hf = (k[0xCD] & 0x80) || (pad & 0x200);
    static ULONGLONG rep_at; ULONGLONG tnow = GetTickCount64();
    if (back || fwd) rep_at = tnow + 400;
    else if ((hb || hf) && rep_at && tnow >= rep_at) { if (hf) fwd = 1; else back = 1; rep_at = tnow + 150; }
    else if (!hb && !hf) rep_at = 0;
    memcpy(g_tsk, k, 256); g_tsp = pad;
    if (back || fwd) {
        u64 ck = rq(main + OFF_COCKPIT);
        int watch = ck && readable((void *)(ck + 0x663), 1) && *(unsigned char *)(ck + 0x663) == 1;
        int paused = !readable((void *)(main + OFF_PAUSE), 1) || (*(const unsigned char *)(main + OFF_PAUSE) & 0x40);
        int inf = readable((void *)(main + OFF_GAMEMODE), 1) && (*(const unsigned char *)(main + OFF_GAMEMODE) & 4);
        u64 task = rq(main + OFF_TASK);
        if (watch && !paused && !inf && task && readable((void *)(task + OFF_CLOCK), 4)) {
            u32 *c = (u32 *)(task + OFF_CLOCK);
            long long was = *c, v = was + (fwd ? TS_STEP : -TS_STEP);
            if (v < TS_MIN) v = TS_MIN;
            if (v > 0x7fffffffLL) v = 0x7fffffffLL;
            if (v != was) {
                *c = (u32)v;
                long long s_ = v / 30; int day = (int)(s_ / 86400), h = (int)(s_ / 3600 % 24), m = (int)(s_ / 60 % 60);
                char st[16];
                if (g_skipmin % 60 == 0) snprintf(st, sizeof st, "%d HR", g_skipmin / 60); else snprintf(st, sizeof st, "%d MIN", g_skipmin);
                snprintf(g_tsMsg, sizeof g_tsMsg, "%s%s   SEPT %d  %d:%02d %s", fwd ? "+" : "-", st, 18 + day,
                         h % 12 ? h % 12 : 12, m, h < 12 ? "AM" : "PM");
                g_tsT = GetTickCount64() + 1800;
                logf_("time skip: %lld -> %lld", was, v);
            }
        }
    }
    if (g_tsT && GetTickCount64() < g_tsT && g_ready) {
        float px = g_H / 1080.0f * 44.0f;
        text((g_W - text_w(g_tsMsg, px)) * 0.5f, g_H * 0.12f, g_tsMsg, px, rgba(255, 214, 64, 255));
    }
}

/* Nick Dec 15: a party member handing Frank their healing item says so. The hand-over itself is in the exe
   (survivors.py pocket P4: Frank at 1/4 health -> pocket item into his inventory or at their feet); here: a party
   record's pocket (+0x7c) going from an item to empty while Frank is at or below 1/4 health shows
   "<name>: Frank, you're hurt! Take this." for 4 s. NOT confirmed in game yet. */
static char g_say[96], g_sayWho[48]; static unsigned long long g_sayUntil;
static void say_check(u64 main, u64 pl) {
    static u64 pRec[16]; static unsigned short pPk[16]; static int pn;
    int fhp = ri(pl + 0x12ec), fmax = ri(pl + 0x12e8);
    u64 rm = rq(g_base + RVA_RECMGR); if (!rm) return;
    unsigned cnt = 0; rd(rm + 0x48, &cnt, 4); if (cnt > 160) cnt = 160;
    u64 lst = rq(rm + 0x58); if (!lst) return;
    u64 nRec[16]; unsigned short nPk[16]; int nn = 0;
    for (unsigned i = 0; i < cnt && nn < 16; i++) {
        u64 r = rq(lst + i * 8); unsigned char b[0xa0];
        if (!r || !rd(r, b, sizeof b) || !(b[0x9a] & 0x40)) continue;
        unsigned short pk = *(unsigned short *)(b + 0x7c);
        for (int k = 0; k < pn; k++)
            if (pRec[k] == r && pPk[k] && !pk && fmax > 0 && fhp > 0 && fhp * 4 <= fmax) {
                char nm[48] = ""; rec_name(r, nm, sizeof nm);
                snprintf(g_sayWho, sizeof g_sayWho, "%s:", nm[0] ? nm : "Survivor");
                snprintf(g_say, sizeof g_say, "Frank, you're hurt! Take this.");
                g_sayUntil = GetTickCount64() + 4000;
                logf_("party hand-over: %s", g_say);
            }
        nRec[nn] = r; nPk[nn] = pk; nn++;
    }
    memcpy(pRec, nRec, sizeof nRec); memcpy(pPk, nPk, sizeof nPk); pn = nn;
    (void)main;
}
static void say_draw(void) {
    if (!g_sayUntil || GetTickCount64() > g_sayUntil) return;
    /* Nick Dec 16 (screenshot of Jeff's talk): the game's own conversation box: a wide see-through dark grey band near
       the bottom middle, the speaker's name in green with a colon, the line in white under it. */
    /* Dec 16 sizes from Nick's full screenshot (Carlito, 2000x1125): box 0.246W-0.754W from 0.72H, 3 rows to 0.8125H,
       text at 0.291W, rows 0.0293H apart, letters about 22 px high. */
    float px = g_H * 0.028f, lh = g_H * 0.0293f;
    float x0 = g_W * 0.246f, x1 = g_W * 0.754f, tx = g_W * 0.291f;
    float y0 = g_H * 0.72f, y1 = y0 + g_H * 0.0925f;
    rect(x0, y0, x1, y1, rgba(28, 28, 28, 150));
    text(tx, y0 + g_H * 0.008f, g_sayWho, px, rgba(40, 235, 40, 255));
    text(tx, y0 + g_H * 0.008f + lh, g_say, px, rgba(255, 255, 255, 255));
}

/* Title screen (Nick Dec 16): the game's task manager [0x141946fc0] +0x2f058 = current game task; the title task's
   vtable is cGametaskTitle 0x140d10648 (RTTI). Read live at the title screen 2026-12-16. Logo bottom right, two
   credit lines centred above Capcom's copyright line. */
#define RVA_TASKMGR  0x1946fc0
#define RVA_TITLEVT  0xd10648
static void build_title(void) {
    u64 tm = rq(g_base + RVA_TASKMGR); if (!tm) return;
    u64 t = rq(tm + 0x2f058); if (!t || rq(t) != g_base + RVA_TITLEVT) return;
    /* only on the main title menu: title task +0x7c is 0x40 there and 0x10 on the save-load screen (read live
       2026-12-16, Nick: the logo covered the load box). Other sub-screens: shown only if they also use 0x40. */
    /* Nick 2026-12-16 later: "they can stay on the entire time" with the logo bottom left under QUIT (his mock-up):
       so no main-menu-only gate any more (+0x7c = 0x40 main menu, 0x10 save-load screen, kept for reference). */
    /* Nick 2026-12-17 (clean test): the logo and credits covered the Graphics Settings rows, so main menu only again.
       Read live 2026-12-17 (main -> Options -> Graphics -> main): title task +0x68 is 1 on the main menu and 0 on the
       sub-screens, +0xa8 is 0 on the main menu and 2 on them. */
    if (ri(t + 0x68) != 1 || ri(t + 0xa8) != 0) return;
    float k = g_H / 1080.0f;
    if (g_lsrv && g_lw > 0) {
        float w = g_W * 0.227f, h = w * g_lh / g_lw, x0 = g_W * 0.019f, y1 = g_H * 0.96f, x1 = x0 + w, y0 = y1 - h;   /* Nick's mock-up */
        float X0 = x0 / g_W * 2 - 1, X1 = x1 / g_W * 2 - 1, Y0 = 1 - y0 / g_H * 2, Y1 = 1 - y1 / g_H * 2;
        u32 c = 0xffffffffu;
        Vtx a = {X0, Y0, 0, 0, c}, b = {X1, Y0, 1, 0, c}, d = {X0, Y1, 0, 1, c}, e = {X1, Y1, 1, 1, c};
        g_lv[0] = a; g_lv[1] = b; g_lv[2] = d; g_lv[3] = b; g_lv[4] = e; g_lv[5] = d; g_nlv = 6;
    }
    static const char *L1 = "DR: Mall Mayhem v" SC_VERSION "  -  fan-made game modifier and launcher  -  Made by RetroNick  -  RomToolKit.com";
    static const char *L2 = "Not affiliated with or endorsed by Capcom. Dead Rising is a trademark of Capcom.";
    float px = 20 * k; u32 col = rgba(200, 200, 200, 255);
    text(g_W * 0.5f - text_w(L1, px) * 0.5f, g_H * 0.855f, L1, px, col);
    text(g_W * 0.5f - text_w(L2, px) * 0.5f, g_H * 0.879f, L2, px, col);
}

static void build_frame(void) {
    g_nv = 0; g_niv = 0; g_nlv = 0; g_edge[0] = g_edge[1] = g_edge[2] = g_edge[3] = 0;
    u64 main = rq(g_base + RVA_MAIN); if (!main) return;
    u64 pl = rq(main + OFF_PLAYER);
    if (!pl) { build_title(); return; }
    if (rq(pl) != g_base + RVA_PLAYERVT) return;   /* only while playing */
    if (g_clock) build_clock(main);
    if (g_party) build_party(main);
    say_check(main, pl); say_draw();
    if (g_timeskip) time_skip(main);
}

static void draw(IDXGISwapChain *sc) {
    if (g_failed) return;
    if (!g_ready) {
        if (!init_d3d(sc)) { g_failed = 1; logf_("init failed: drawing turned off"); return; }
        g_ready = 1;
    }
    if (!g_rtv && !make_rtv(sc)) return;
    build_frame();
    if (!g_nv) return;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_state, &g_saved);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, g_v, g_nv * sizeof(Vtx));
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_vb, 0);
        UINT stride = sizeof(Vtx), off = 0;
        D3D11_VIEWPORT vp = {0, 0, g_W, g_H, 0, 1};
        float bf[4] = {0};
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
        ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend, bf, 0xffffffff);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_dss, 0);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, g_il);
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_vb, &stride, &off);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
        ID3D11DeviceContext_Draw(g_ctx, g_nv, 0);
        if (g_niv && g_isrv && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_ivb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, g_iv, g_niv * sizeof(Vtx));
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_ivb, 0);
            ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_ivb, &stride, &off);
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps2, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_isrv);
            ID3D11DeviceContext_Draw(g_ctx, g_niv, 0);
        }
        if (g_nlv && g_lsrv && g_lvb && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_lvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, g_lv, g_nlv * sizeof(Vtx));
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_lvb, 0);
            ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_lvb, &stride, &off);
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps2, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_lsrv);
            ID3D11DeviceContext_Draw(g_ctx, g_nlv, 0);
        }
    }
    /* Unbind the back buffer (and our textures) from our own context state before handing the game its state back:
       a view left bound in g_state keeps a reference to the back buffer, so the game's ResizeBuffers failed and a
       resolution change in the options stayed at the old size, stretched (Nick, Dec 17 clean test: 1920x1080 on a
       2560x1440 screen until the game was restarted). */
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    { ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none); }
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_saved, NULL);
    if (g_saved) { ID3DDeviceContextState_Release(g_saved); g_saved = NULL; }
}

/* test helper: when <game>\scoopclock_shot.req exists, the next frame (with the clock on it) is saved as
   scoopclock_shot.bmp, so full-screen pictures can be taken without screen capture. */
static void shot(IDXGISwapChain *sc) {
    static int n;
    if (++n % 15) return;
    char req[MAX_PATH], out[MAX_PATH];
    snprintf(req, sizeof req, "%s\\scoopclock_shot.req", g_dir);
    if (GetFileAttributesA(req) == INVALID_FILE_ATTRIBUTES || !g_dev) return;
    DeleteFileA(req);
    snprintf(out, sizeof out, "%s\\scoopclock_shot.bmp", g_dir);
    ID3D11Texture2D *bb = NULL, *st = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
    if (d.SampleDesc.Count != 1) { ID3D11Texture2D_Release(bb); logf_("shot: multisampled back buffer"); return; }
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            FILE *f = fopen(out, "wb");
            if (f) {
                int w = d.Width, h = d.Height, bgr = (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                unsigned int sz = 54 + w * h * 3 + h * ((4 - (w * 3) % 4) % 4);
                unsigned char hd[54] = {'B', 'M'};
                *(unsigned int *)(hd + 2) = sz; *(unsigned int *)(hd + 10) = 54; *(unsigned int *)(hd + 14) = 40;
                *(int *)(hd + 18) = w; *(int *)(hd + 22) = h; *(unsigned short *)(hd + 26) = 1; *(unsigned short *)(hd + 28) = 24;
                fwrite(hd, 1, 54, f);
                unsigned char *line = malloc(w * 3 + 4);
                for (int y = h - 1; y >= 0; y--) {
                    const unsigned char *src = (const unsigned char *)m.pData + (size_t)y * m.RowPitch;
                    for (int x = 0; x < w; x++) {
                        unsigned char r = src[x * 4], g = src[x * 4 + 1], b = src[x * 4 + 2];
                        if (bgr) { unsigned char t = r; r = b; b = t; }
                        line[x * 3] = b; line[x * 3 + 1] = g; line[x * 3 + 2] = r;
                    }
                    fwrite(line, 1, w * 3 + (4 - (w * 3) % 4) % 4, f);
                }
                free(line); fclose(f);
                logf_("shot saved %dx%d fmt %d", w, h, d.Format);
            }
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11Texture2D_Release(bb);
}

static HRESULT WINAPI hk_present(IDXGISwapChain *sc, UINT sync, UINT flags) {
    if (!(flags & DXGI_PRESENT_TEST)) { rc_reset(); draw(sc); shot(sc); }
    return o_present(sc, sync, flags);
}
static HRESULT WINAPI hk_resize(IDXGISwapChain *sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    if (g_rtv) { ID3D11RenderTargetView_Release(g_rtv); g_rtv = NULL; }
    HRESULT hr = o_resize(sc, n, w, h, f, fl);
    logf_("resize %ux%u -> %08lx", w, h, hr);
    return hr;
}

/* ------------------------------------------------------------------ hook install */
static DWORD WINAPI worker(LPVOID p) {
    (void)p;
    load_cfg();
    if (!load_font()) { logf_("font missing"); return 0; }
    if (!load_icons()) logf_("no item icons (scoopclock_icons.bin): party box shows text only");
    if (!load_logo()) logf_("no title logo (scoopclock_logo.bin)");
    HMODULE dxgi = NULL;
    for (int i = 0; i < 1200; i++) {             /* up to 10 minutes */
        Sleep(500);
        if (!dxgi) dxgi = GetModuleHandleA("dxgi.dll");
        u64 r = rq(g_base + RVA_SRENDER); if (!r) continue;
        u64 sc = rq(r + OFF_SWAP); if (!sc) continue;
        u64 vt = rq(sc); if (!vt) continue;
        MEMORY_BASIC_INFORMATION m;
        if (!dxgi || !VirtualQuery((void *)rq(vt + 8 * 8), &m, sizeof m) || m.AllocationBase != (void *)dxgi) {
            logf_("swap chain table not in dxgi yet"); continue;
        }
        void **tab = (void **)vt; DWORD old;
        if (!VirtualProtect(&tab[8], 6 * sizeof(void *), PAGE_READWRITE, &old)) { logf_("protect failed"); return 0; }
        o_present = (PresentFn)tab[8]; o_resize = (ResizeFn)tab[13];
        tab[8] = (void *)hk_present; tab[13] = (void *)hk_resize;
        VirtualProtect(&tab[8], 6 * sizeof(void *), old, &old);
        logf_("hooked present after %d tries", i + 1);
        return 0;
    }
    logf_("no swap chain found");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r) {
    (void)r;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        g_base = (u64)GetModuleHandleW(NULL);
        GetModuleFileNameA(h, g_dir, MAX_PATH);
        char *s = strrchr(g_dir, '\\'); if (s) *s = 0;
        char lp[MAX_PATH]; snprintf(lp, sizeof lp, "%s\\scoopclock.log", g_dir);
        g_log = fopen(lp, "w");
        logf_("loaded, exe base %llx", g_base);
        HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
