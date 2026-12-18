/* Rogue Shop in game: the shop for Nick's "Dead Rising Rogue" mode (built on Infinity Mode).
 *
 * Loaded by the game itself: DR Creator's Rogue Shop tick patches one start-up instruction in DeadRising.exe
 * (0x1400aa88c, right after the Scoop Clock's loader) to LoadLibraryA("rogueshop.dll") from the game folder.
 *
 * What it does
 *  - Shop key (keyboard F2 or both stick clicks L3+R3 by default) opens a box on the game's picture, drawn with the
 *    game's HUD font, like the Scoop Clock. While it is open the game is paused through pause group 6
 *    (sMain+0x203d0): the game ORs groups 1-6 (+0x203bc..+0x203d0) into the pause mask +0x203b8 every frame
 *    (0x1400b7490) and a unit on move line N stops while mask & (0x80000000 >> N) (0x1400b7b2c). Group 6 is never set
 *    by the game (only cleared at start-up), so the shop owns it. Mask 0x7ffd5f50 = the one the game's own menus use.
 *  - Shop PP: every PP Frank earns while in Infinity (sScore [exe+0x1946950] +0x50 going up) is added to the shop's
 *    bank; buying spends the bank, never Frank's own PP or level.
 *  - Books: bought books always count as carried. The game asks 0x140075270(inventory, item id) "how many of this
 *    item"; at load this add-on puts a jump there to a small stub that answers 1 for owned books.
 *  - Start weapon: at the start of an Infinity run (clock less than 10 game minutes past the run's start time
 *    task+0x1ac), the chosen weapon is put into Frank's item list (inventory [exe+0x19462a0]: slots +0x11f0, 0x24 bytes,
 *    count byte +0x1454, room +0x1455; slot = id word, wear float, max wear float, ammo words).
 *  - Purchases are kept in <game>\rogue_progress.txt (not in the game save).
 * Test helpers: <game>\rogueshop_cmd.txt (one command a line: open close up down left right buy give reload bank=N),
 *  <game>\rogueshop_shot.req -> next frame saved as rogueshop_shot.bmp. Log: <game>\rogueshop.log.
 * Build: python tools/rogueshop_dll_build.py  (mingw-w64 gcc)
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>

typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define RVA_MAIN     0x1cf2aa0
#define OFF_PLAYER   0x20db8
#define OFF_TASK     0x20dc0
#define OFF_CLOCK    0x198
#define OFF_RUNSTART 0x1ac
#define RVA_PLAYERVT 0xcd60d8
#define OFF_MASK     0x203b8      /* combined pause mask (0x40: pause menu / game over) */
#define OFF_GROUP6   0x203d0      /* pause group 6: ours */
#define PAUSE_MASK   0x7ffd5f50
#define OFF_MODE     0x20e1c      /* & 4 = Infinity */
#define RVA_SCORE    0x1946950
#define RVA_INV      0x19462a0
#define RVA_SPAD     0x1CF3190
#define OFF_KEYS     0x1b4d8      /* 256 DirectInput key bytes, read by the game once a frame */
#define OFF_PADHELD  0x45c        /* pad n held mask at +0x45c + n*0x678 */
#define RVA_HAS      0x75270      /* 0x140075270 */
#define RVA_ROGUE    0x1d1aff8    /* byte: 1 = "DEAD RISING ROGUE" picked in the mode menu (rogue.py) */
#define RVA_TITLEBOX 0x1f1c100    /* shared with rogue.py's title menu box: 'RGUE', best level, bank, best time (s) */
#define RVA_RT_START 0x1d1afc0    /* realtime.py: u64 InterruptTime at run start */
#define RVA_RT_LATCH 0x1d1afcc    /* realtime.py: 0 while playing, minutes+1 once the end screen shows */
#define RVA_TITLEIO  0x1d1aff9    /* rogue.py's title menu (.data, RW): +0 HILITE (Rogue row lit), +1 GO (start Rogue), +2 BUSY (menu ignores input), +3 tick (menu frame count) */
#define RVA_SHOPMAGIC 0x1f1c184   /* 'SHOP' written by us: rogue.py then leaves Enter/click on the Rogue row to us */
#define RVA_PHUD     0x1f1c188    /* 'PHUD' written by us: rogue.py then leaves the HUD "PP x / y" line to us (Boss Hunt #17) */
#define RVA_HUDTICK  0x1d1afff    /* rogue.py: +1 every cockpit tick while the PP line should show */
#define RVA_LVTABLE  0x1192bf0    /* u32 PP total needed for the next level, by level (sScore +0x68); 0x140098420 = this - total */
#define RVA_SRENDER  0x1CF3268
#define OFF_SWAP     0x8618

static char g_dir[MAX_PATH];
static u64 g_base;
static FILE *g_log;

static void logf_(const char *fmt, ...) {
    if (!g_log) return;
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a); fputc('\n', g_log); fflush(g_log);
}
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

static int load_font(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\rogueshop_font.bin", g_dir);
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

static const char *SHADER =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float2 p : POSITION; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "struct P { float4 p : SV_POSITION; float2 uv : TEXCOORD; float4 c : COLOR; };\n"
    "P vs(V i) { P o; o.p = float4(i.p, 0, 1); o.uv = i.uv; o.c = i.c; return o; }\n"
    "Texture2D pic : register(t1);\n"
    "float4 ps(P i) : SV_TARGET {\n"
    "  if (i.uv.x >= 1.5) { float4 q = pic.Sample(s, float2(i.uv.x - 2, i.uv.y)); float g = dot(q.rgb, float3(0.3, 0.59, 0.11));\n"
    "    return float4(lerp(float3(g, g, g), q.rgb, i.c.r) * i.c.g, i.c.a); }\n"   /* hunt pictures: r = colour, g = light */
    "  float a = i.uv.x < 0 ? 1 : t.Sample(s, i.uv).r; return float4(i.c.rgb, i.c.a * a); }\n";

static void hunt_init_d3d(void);
static int g_hOpenAct, g_hTalkAct, g_hKey;   /* hunt.c (set by read_input) */
static u32 g_hPad;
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
    hunt_init_d3d();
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

/* ------------------------------------------------------------------ settings + wares */
typedef struct { int kind; int id; int price; int hp, ammo, unproven; int step; u32 rva; int power; char name[48]; char desc[260]; } Ware;
/* kind 0 book; 1 weapon damage upgrade (+1% power per buy; rva = the weapon's stats row hp/uses/power in the exe, power = the preset's value);
   2 life drain upgrade (hp = price step); 3 survivor guard (step = price step, hp = most % that can be bought) */
static u8 g_wlvl[512];                  /* weapon type damage upgrades bought (by type id): +1% power each */
typedef struct { int type; u32 rva; int power; } WRow;   /* one weapon of a type: its stats row (hp, uses, power) and preset power */
static WRow g_wrow[400]; static int g_nwrow;
#define WMAX 100
static Ware g_ware[80];
static int g_nware;
static int g_keyOpen = 0x3C;            /* F2 (DirectInput scan code) */
static u32 g_padOpen = 0x6;             /* L3 + R3 held together */
static int g_anyMode = 0;               /* 1: shop also outside Infinity (tests) */
static volatile int g_equalPP = 10000;  /* Rogue runs: PP every survivor gives on joining (0 = the game's own 5,000-30,000) */
static int g_drainBase = 20;            /* life lost per second in a Rogue run before any buys (plain Infinity: 10) */
static int g_drainBuys, g_lastRogue;    /* each buy takes 1 life/s off */
static int g_bestLevel, g_bestTime;     /* level the next Rogue run starts at; longest real time survived in seconds (0 none) */
static u8 g_snap[0x48]; static int g_snapOk;   /* sScore +0x38..+0x7f at the end of the last Rogue run (rogue.py restores it) */
static volatile float g_drainMul = 1.0f; /* read by the drain stubs */
static int g_rogueOnly = 0;             /* 1: only in Rogue runs (Infinity + Rogue byte), when the preset has the Rogue menu entry */

/* progress (rogue_progress.txt) */
static long long g_bank, g_earned;
static u8 g_own[512];                   /* owned wares by item id */
static u8 g_off[512];                   /* owned but switched off on the OWNED page (books, life drain) */
static int g_drainId;                   /* the life drain ware id */
/* Survivor guard (Boss Hunt shop boost, 2026-12-10): joined survivors take 1% less damage per buy. The exe side is
   bhfights.py part 6 (HP write 0x14014cfdb, Boss Hunt runs, followers = record state 2 only); it reads the % from
   RVA_GUARD = 0x47530000 | % ('SG'). 0 = no cut (none bought, or switched OFF on the OWNED page). */
#define RVA_GUARD 0x1f1c18c       /* .reloc tail, after 'PHUD' (WORKBOARD: survivor guard session) */
static int g_guardBuys, g_guardId;
static volatile u8 g_bookOn[512];       /* read by the book stub: 1 = owned book */
static int g_start;                     /* start weapon item id, 0 none */
static int g_dirty;
/* Rogue record per save slot (Nick 2026-12-09): rogue_progress_slot<N>.txt, N = the number the title menu prints under
   SLOT NO. = [[0x141959ea0]+0x130] (read by 0x14016f230, printed with "%d" at 0x140210d14). 0 = not known yet: nothing is saved. */
#define RVA_SLOTOBJ 0x1959ea0
static int g_slot;
/* Run seed (Boss Hunt list #1+2, Group B 2026-12-10): seed=<u32> in the slot's record. The exe's talk code (bosses.py 'set')
   reads it at RVA_SEED and hashes it with each survivor's class: same seed = same friendly/hostile people. A new seed is
   rolled when a Boss Hunt run ends, so the title shows the seed of the next run. Type a seed into the file to replay one. */
#define RVA_SEED 0x1f1c170        /* .reloc tail 0x141f1c160-0x183 (agreed with rogue.py's owner): +0 seed, +4 'SEED' */
static u32 g_seed;
static u32 new_seed(void) {
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    u32 v = (u32)GetTickCount64() * 2654435761u ^ (u32)q.QuadPart ^ (u32)(q.QuadPart >> 32) * 40503u ^ GetCurrentProcessId();
    v %= 1000000000u;                                                  /* 9 digits, shown as 123-456-789 */
    return v ? v : 1;
}
static void seed_text(char *b, size_t n) { snprintf(b, n, "SEED %03u-%03u-%03u", g_seed / 1000000u, g_seed / 1000u % 1000u, g_seed % 1000u); }
static void prog_path(char *p, size_t n, const char *ext) { snprintf(p, n, "%s\\rogue_progress_slot%d.%s", g_dir, g_slot, ext); }
static ULONGLONG g_lastSave;

/* ---- storage boxes (Freezer, Weapon Rack, ...): a general "container" kept in the Rogue record of the save slot.
   An entry is the game's own 0x24-byte item list record (the item manager [exe+0x19462a0] keeps Frank's carried items
   at +0x11f0, 0x24 each, count u8 +0x1454, room u8 +0x1455; 0x1400745b0 reads one, 0x1400755d0 adds one, the item
   cycle 0x1401f54f0.. moves them in and out of his hand). +0 u16 item id, +4 float durability left (repair.py). */
#define NBOX 4
#define BOXMAX 16
typedef struct { char name[24]; u32 kinds; int size; u32 area; float x, y, z, r; } BoxDef;
static BoxDef g_bdef[NBOX]; static int g_nbox;
static u8 g_bx[NBOX][BOXMAX][0x24]; static u8 g_bn[NBOX];
#define NITEM 320
static char g_iname[NITEM][24]; static u8 g_ikind[NITEM]; static short g_ihp[NITEM];   /* kind + 1 (0 = unknown) */

static Ware *ware_by_id(int id) { for (int i = 0; i < g_nware; i++) if (g_ware[i].id == id) return &g_ware[i]; return NULL; }

static void load_cfg(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\rogueshop.cfg", g_dir);
    FILE *f = fopen(p, "r"); if (!f) { logf_("no cfg"); return; }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "key=", 4)) g_keyOpen = atoi(line + 4) & 0xff;
        else if (!strncmp(line, "pad=", 4)) g_padOpen = (u32)strtoul(line + 4, NULL, 0);
        else if (!strncmp(line, "anymode=", 8)) g_anyMode = atoi(line + 8);
        else if (!strncmp(line, "rogueonly=", 10)) g_rogueOnly = atoi(line + 10);
        else if (!strncmp(line, "drainbase=", 10)) g_drainBase = atoi(line + 10);
        else if (!strncmp(line, "equalpp=", 8)) g_equalPP = atoi(line + 8);
        else if (line[0] == 'C' && line[1] == '|' && g_nbox < NBOX) {          /* C|name|kinds mask (hex)|size|area (hex)|x|y|z|radius */
            BoxDef *d = &g_bdef[g_nbox]; char nm[64] = {0}; unsigned km = 0, ar = 0; int sz = 0;
            if (sscanf(line + 2, "%63[^|]|%x|%d|%x|%f|%f|%f|%f", nm, &km, &sz, &ar, &d->x, &d->y, &d->z, &d->r) == 8 && sz > 0) {
                strncpy(d->name, nm, sizeof d->name - 1); d->kinds = km; d->size = sz > BOXMAX ? BOXMAX : sz; d->area = ar; g_nbox++; }
        }
        else if (line[0] == 'I' && line[1] == '|') {                         /* I|item id|game kind|full durability|name */
            int id = 0, k = 0, hp = 0; char nm[64] = {0};
            if (sscanf(line + 2, "%d|%d|%d|%63[^\n]", &id, &k, &hp, nm) >= 3 && id > 0 && id < NITEM) {
                g_ikind[id] = (u8)(k + 1); g_ihp[id] = (short)hp; strncpy(g_iname[id], nm, 23); }
        }
        else if (line[0] == 'R' && line[1] == '|' && g_nwrow < 400) {      /* R|type id|stats rva (hex)|power */
            WRow *r = &g_wrow[g_nwrow]; char *a = line + 2, *b2;
            r->type = (int)strtol(a, &b2, 10); if (*b2 != '|') continue;
            r->rva = (u32)strtoul(b2 + 1, &a, 16); if (*a != '|') continue;
            r->power = atoi(a + 1);
            if (r->type > 0 && r->type < 512 && r->rva && r->power > 0) g_nwrow++;
        }
        else if ((line[0] == 'B' || line[0] == 'W' || line[0] == 'U' || line[0] == 'G') && line[1] == '|' && g_nware < 80) {
            /* B|id|price|unproven|name|desc     W|id|price|hp|ammo|name|desc   (desc lines split by ~) */
            Ware *w = &g_ware[g_nware]; memset(w, 0, sizeof *w);
            char *fld[8]; int n = 0; char *s = line + 2;
            while (n < 8) { fld[n++] = s; char *b = strchr(s, '|'); if (!b) break; *b = 0; s = b + 1; }
            if (line[0] == 'B' && n >= 5) {
                w->kind = 0; w->id = atoi(fld[0]); w->price = atoi(fld[1]); w->unproven = atoi(fld[2]);
                strncpy(w->name, fld[3], sizeof w->name - 1); strncpy(w->desc, fld[4], sizeof w->desc - 1);
            } else if (line[0] == 'W' && n >= 5) {        /* W|type id|first price|price step|name|desc  (weapons of the type: R lines) */
                w->kind = 1; w->id = atoi(fld[0]); w->price = atoi(fld[1]); w->step = atoi(fld[2]);
                strncpy(w->name, fld[3], sizeof w->name - 1); strncpy(w->desc, fld[4], sizeof w->desc - 1);
            } else if (line[0] == 'U' && n >= 5) {        /* U|id|first price|price step per buy|name|desc */
                w->kind = 2; w->id = atoi(fld[0]); w->price = atoi(fld[1]); w->hp = atoi(fld[2]);
                strncpy(w->name, fld[3], sizeof w->name - 1); strncpy(w->desc, fld[4], sizeof w->desc - 1);
            } else if (line[0] == 'G' && n >= 6) {        /* G|id|first price|price step|most %|name|desc */
                w->kind = 3; w->id = atoi(fld[0]); w->price = atoi(fld[1]); w->step = atoi(fld[2]); w->hp = atoi(fld[3]);
                w->hp = w->hp < 1 ? 1 : w->hp > 90 ? 90 : w->hp;
                strncpy(w->name, fld[4], sizeof w->name - 1); strncpy(w->desc, fld[5], sizeof w->desc - 1);
            } else continue;
            if (w->id > 0 && w->id < 512) g_nware++;
        }
    }
    fclose(f);
    logf_("cfg: %d wares, key %d pad %x anymode %d rogueonly %d", g_nware, g_keyOpen, g_padOpen, g_anyMode, g_rogueOnly);
}

static void load_progress(void) {
    char p[MAX_PATH]; prog_path(p, sizeof p, "txt");
    memset(g_own, 0, sizeof g_own); memset(g_off, 0, sizeof g_off); memset(g_wlvl, 0, sizeof g_wlvl); g_bank = g_earned = 0; g_seed = 0; g_start = 0; g_drainBuys = 0; g_guardBuys = 0; g_bestLevel = 0; g_bestTime = 0; g_snapOk = 0;
    memset(g_bx, 0, sizeof g_bx); memset(g_bn, 0, sizeof g_bn);
    FILE *f = fopen(p, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!strncmp(line, "bank=", 5)) g_bank = _atoi64(line + 5);
            else if (!strncmp(line, "earned=", 7)) g_earned = _atoi64(line + 7);
            else if (!strncmp(line, "start=", 6)) g_start = atoi(line + 6);
            else if (!strncmp(line, "wdmg=", 5))
                for (char *t = strtok(line + 5, ","); t; t = strtok(NULL, ",")) { int id = atoi(t), lv = 0; char *c = strchr(t, ':'); if (c) lv = atoi(c + 1);
                    if (id > 0 && id < 512 && lv >= 0) g_wlvl[id] = (u8)(lv > WMAX ? WMAX : lv); }
            else if (!strncmp(line, "drainbuys=", 10)) g_drainBuys = atoi(line + 10);
            else if (!strncmp(line, "guardbuys=", 10)) g_guardBuys = atoi(line + 10);
            else if (!strncmp(line, "seed=", 5)) g_seed = (u32)(strtoul(line + 5, NULL, 10) % 1000000000u);
            else if (!strncmp(line, "bestlevel=", 10)) g_bestLevel = atoi(line + 10);
            else if (!strncmp(line, "besttime=", 9)) g_bestTime = atoi(line + 9);
            else if (!strncmp(line, "score=", 6) && strlen(line + 6) == 0x90) {
                for (int i = 0; i < 0x48; i++) { unsigned v; sscanf(line + 6 + i * 2, "%2x", &v); g_snap[i] = (u8)v; }
                g_snapOk = 1; }
            else if (!strncmp(line, "box", 3) && line[3] >= '1' && line[3] < '1' + NBOX && line[4] == '=') {
                int b = line[3] - '1', n = (int)strlen(line + 5) / 72;
                for (int e = 0; e < n && e < BOXMAX; e++) {
                    for (int i = 0; i < 0x24; i++) { unsigned v; sscanf(line + 5 + e * 72 + i * 2, "%2x", &v); g_bx[b][e][i] = (u8)v; }
                    if (*(u16 *)g_bx[b][e]) g_bn[b]++; else memset(g_bx[b][e], 0, 0x24); }
            }
            else if (!strncmp(line, "own=", 4))
                for (char *t = strtok(line + 4, ","); t; t = strtok(NULL, ",")) { int id = atoi(t); if (id > 0 && id < 512) g_own[id] = 1; }
            else if (!strncmp(line, "off=", 4))
                for (char *t = strtok(line + 4, ","); t; t = strtok(NULL, ",")) { int id = atoi(t); if (id > 0 && id < 512) g_off[id] = 1; }
        }
        fclose(f);
    }
    for (int i = 0; i < 512; i++) { Ware *w = g_own[i] ? ware_by_id(i) : NULL; g_bookOn[i] = (u8)(w && w->kind == 0 && !g_off[i]); }
    if (g_start && !g_own[g_start]) g_start = 0;
    for (int i = 0; i < g_nware; i++) if (g_ware[i].kind == 2) g_drainId = g_ware[i].id;
    for (int i = 0; i < g_nware; i++) if (g_ware[i].kind == 3) { g_guardId = g_ware[i].id; if (g_guardBuys > g_ware[i].hp) g_guardBuys = g_ware[i].hp; }
    if (g_guardBuys < 0) g_guardBuys = 0;
    if (!g_seed) { g_seed = new_seed(); g_dirty = 1; }                /* no seed yet in this slot: make one */
    logf_("progress: bank %lld earned %lld start %d seed %u", g_bank, g_earned, g_start, g_seed);
}

static void save_progress(void) {
    char p[MAX_PATH], t[MAX_PATH];
    if (g_slot <= 0) { g_dirty = 0; return; }                          /* slot not known yet */
    prog_path(p, sizeof p, "txt"); prog_path(t, sizeof t, "tmp");
    FILE *f = fopen(t, "w"); if (!f) { logf_("could not write progress"); return; }
    fprintf(f, "# Dead Rising Rogue shop progress (kept between runs; not part of the game save)\n");
    fprintf(f, "guardbuys=%d\n", g_guardBuys);
    fprintf(f, "bank=%lld\nearned=%lld\nstart=%d\ndrainbuys=%d\nbestlevel=%d\nbesttime=%d\nseed=%u\nown=", g_bank, g_earned, g_start, g_drainBuys, g_bestLevel, g_bestTime, g_seed);
    int first = 1;
    for (int i = 1; i < 512; i++) if (g_own[i]) { fprintf(f, first ? "%d" : ",%d", i); first = 0; }
    fprintf(f, "\noff="); first = 1;
    for (int i = 1; i < 512; i++) if (g_off[i]) { fprintf(f, first ? "%d" : ",%d", i); first = 0; }
    fprintf(f, "\nwdmg="); first = 1;
    for (int i = 1; i < 512; i++) if (g_wlvl[i]) { fprintf(f, first ? "%d:%d" : ",%d:%d", i, g_wlvl[i]); first = 0; }
    fprintf(f, "\n");
    for (int b = 0; b < NBOX; b++) if (g_bn[b]) {
        fprintf(f, "box%d=", b + 1);
        for (int e = 0; e < g_bn[b]; e++) for (int i = 0; i < 0x24; i++) fprintf(f, "%02x", g_bx[b][e][i]);
        fprintf(f, "\n"); }
    if (g_snapOk) { fprintf(f, "score="); for (int i = 0; i < 0x48; i++) fprintf(f, "%02x", g_snap[i]); fprintf(f, "\n"); }
    fclose(f);
    MoveFileExA(t, p, MOVEFILE_REPLACE_EXISTING);
    g_dirty = 0; g_lastSave = GetTickCount64();
}

/* ------------------------------------------------------------------ run seed for the exe's talk code */
static void fill_seed(void) {
    volatile u32 *b = (volatile u32 *)(g_base + RVA_SEED);
    if (!readable((void *)b, 8) || (b[0] == g_seed && b[1] == 0x44454553)) return;
    DWORD old;
    if (!VirtualProtect((void *)b, 8, PAGE_READWRITE, &old)) return;
    b[0] = g_seed; b[1] = 0x44454553;                                  /* 'SEED' */
    if (old != PAGE_READWRITE && old != PAGE_EXECUTE_READWRITE) VirtualProtect((void *)b, 8, old, &old);
}

/* ------------------------------------------------------------------ title menu box block (read by rogue.py) */
static void fill_titlebox(void) {
    u8 *b = (u8 *)(g_base + RVA_TITLEBOX), want[0x60];
    memset(want, 0, sizeof want);
    *(u32 *)(want + 0) = 0x45554752; *(u32 *)(want + 4) = (u32)g_bestLevel;
    *(u32 *)(want + 8) = (u32)(g_bank > 0xffffffffLL ? 0xffffffffLL : g_bank); *(u32 *)(want + 0xc) = (u32)g_bestTime;
    if (g_snapOk) { *(u32 *)(want + 0x10) = 1; memcpy(want + 0x18, g_snap, 0x48); }
    if (!readable(b, sizeof want) || !memcmp(b, want, sizeof want)) return;
    DWORD old;
    if (!VirtualProtect(b, sizeof want, PAGE_READWRITE, &old)) return;
    memcpy(b, want, sizeof want);
    if (old != PAGE_READWRITE && old != PAGE_EXECUTE_READWRITE) VirtualProtect(b, sizeof want, old, &old);
}

static volatile u8 *g_tio;
static void titleio_init(void) {
    u8 *b = (u8 *)(g_base + RVA_TITLEIO), *m = (u8 *)(g_base + RVA_SHOPMAGIC); DWORD old;
    if (!readable(b, 4) || !readable(m, 4)) { logf_("title menu bytes not readable"); return; }
    if (!VirtualProtect(m, 4, PAGE_READWRITE, &old)) { logf_("title magic not writable"); return; }
    *(volatile u32 *)m = 0x504f4853;                         /* 'SHOP': rogue.py hands Enter on the Rogue row to us */
    VirtualProtect(m, 4, old, &old);
    b[1] = b[2] = 0;
    g_tio = b;
}

/* run end (death or the end screen): realtime.py's latch goes 0 -> non-zero. Keep sScore for the next Rogue run. */
static u32 g_lastLatch; static int g_endRogue;
static void watch_run_end(int rogueRun) {
    if (rogueRun) g_endRogue = 1;                 /* this run was a Rogue run (the end screen has no player) */
    u32 latch = *(volatile u32 *)(g_base + RVA_RT_LATCH);
    if (latch && !g_lastLatch && g_endRogue) {
        u64 sc = rq(g_base + RVA_SCORE);
        if (sc && readable((void *)(sc + 0x38), 0x48)) {
            memcpy(g_snap, (void *)(sc + 0x38), 0x48); g_snapOk = 1;
            g_bestLevel = *(u32 *)(g_snap + 0x30);              /* sScore +0x68 */
        }
        u64 start = *(volatile u64 *)(g_base + RVA_RT_START), now = *(volatile u64 *)0x7FFE0008ULL;
        int secs = (start && now > start) ? (int)((now - start) / 10000000ULL) : (int)(latch - 1) * 60;
        if (secs > g_bestTime) g_bestTime = secs;
        u32 was = g_seed; g_seed = new_seed();                         /* next run: new survivors */
        save_progress();
        logf_("run end: level %d, %d s (best %d s), snapshot %d, seed %u -> %u", g_bestLevel, secs, g_bestTime, g_snapOk, was, g_seed);
        g_endRogue = 0;
    }
    if (!latch && g_lastLatch) g_endRogue = 0;
    g_lastLatch = latch;
}

/* ------------------------------------------------------------------ bought books: stub on 0x140075270 */
static void hook_books(void) {
    u8 *site = (u8 *)(g_base + RVA_HAS);
    static const u8 orig[7] = {0x48, 0x8b, 0x05, 0x29, 0xd8, 0xc7, 0x01};   /* mov rax, [rip -> main] */
    int chained = 0; u64 target = 0;
    if (!memcmp(site, orig, 7)) chained = 0;
    else if (site[0] == 0xE9) { chained = 1; target = (u64)(site + 5) + (long long)*(int *)(site + 1); }  /* DR Creator's fixed book list */
    else { logf_("books: unexpected bytes at the item check, bought books off"); return; }
    u8 *stub = NULL;
    for (u64 a = (g_base - 0x10000) & ~0xffffULL; a > g_base - 0x70000000ULL; a -= 0x10000) {
        stub = VirtualAlloc((void *)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (stub) break;
    }
    if (!stub) { logf_("books: no memory near the game"); return; }
    u8 *c = stub;
    /* Mode split (2026-12-13, WORKBOARD rule 8): bought books count only where the shop works: a Boss Hunt run
       (Infinity bit [main+0x20e1c]&4 AND Rogue byte), or any Infinity run when the preset has no Boss Hunt entry
       (rogueonly=0). 72 Hour and Overtime always run the game's own check. rax/r8/flags are free here. */
    u8 *jo[6]; int njo = 0;
    *c++ = 0x66; *c++ = 0x81; *c++ = 0xFA; *(u16 *)c = 0x200; c += 2;      /* cmp dx, 0x200 */
    *c++ = 0x73; jo[njo++] = c++;                                          /* jae orig */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = g_base + RVA_MAIN; c += 8;       /* mov rax, &main */
    *c++ = 0x48; *c++ = 0x8B; *c++ = 0x00;                                 /* mov rax, [rax] */
    *c++ = 0x48; *c++ = 0x85; *c++ = 0xC0;                                 /* test rax, rax */
    *c++ = 0x74; jo[njo++] = c++;                                          /* jz orig */
    *c++ = 0xF6; *c++ = 0x80; *(u32 *)c = OFF_MODE; c += 4; *c++ = 0x04;   /* test byte [rax+0x20e1c], 4 */
    *c++ = 0x74; jo[njo++] = c++;                                          /* jz orig (not Infinity) */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = (u64)&g_rogueOnly; c += 8;       /* mov rax, &g_rogueOnly */
    *c++ = 0x83; *c++ = 0x38; *c++ = 0x00;                                 /* cmp dword [rax], 0 */
    *c++ = 0x74; u8 *jany = c++;                                           /* je books (no Boss Hunt entry: Infinity is enough) */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = g_base + RVA_ROGUE; c += 8;      /* mov rax, &Rogue byte */
    *c++ = 0x80; *c++ = 0x38; *c++ = 0x00;                                 /* cmp byte [rax], 0 */
    *c++ = 0x74; jo[njo++] = c++;                                          /* je orig (plain Infinity) */
    *jany = (u8)(c - (jany + 1));
    *c++ = 0x0F; *c++ = 0xB7; *c++ = 0xC2;                                 /* books: movzx eax, dx */
    *c++ = 0x49; *c++ = 0xB8; *(u64 *)c = (u64)g_bookOn; c += 8;           /* mov r8, g_bookOn */
    *c++ = 0x41; *c++ = 0x80; *c++ = 0x3C; *c++ = 0x00; *c++ = 0x00;       /* cmp byte [r8+rax], 0 */
    *c++ = 0x74; jo[njo++] = c++;                                          /* je orig */
    *c++ = 0xB8; *(u32 *)c = 1; c += 4;                                    /* mov eax, 1 */
    *c++ = 0xC3;                                                           /* ret */
    u8 *o = c;
    for (int i = 0; i < njo; i++) *jo[i] = (u8)(o - (jo[i] + 1));
    if (!chained) {
        *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = g_base + RVA_MAIN; c += 8;   /* mov rax, &main */
        *c++ = 0x48; *c++ = 0x8B; *c++ = 0x00;                             /* mov rax, [rax] */
        target = (u64)(site + 7);
    }
    *c++ = 0xFF; *c++ = 0x25; *(u32 *)c = 0; c += 4; *(u64 *)c = target; c += 8;   /* jmp [rip] -> target */
    long long rel = (long long)stub - (long long)(site + 5);
    if (rel > 0x7fffffffLL || rel < -0x80000000LL) { logf_("books: stub too far"); return; }
    DWORD old;
    if (!VirtualProtect(site, 7, PAGE_EXECUTE_READWRITE, &old)) { logf_("books: protect failed"); return; }
    site[0] = 0xE9; *(int *)(site + 1) = (int)rel;
    if (!chained) { site[5] = 0x90; site[6] = 0x90; }
    VirtualProtect(site, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 7);
    logf_("books: stub at %p (%s)", stub, chained ? "after DR Creator's fixed list" : "plain");
}

/* ------------------------------------------------------------------ game state helpers */
static int rd(u64 a, void *o, size_t n) { if (!a || !readable((void *)a, n)) return 0; memcpy(o, (void *)a, n); return 1; }
static u32 ru(u64 a) { u32 v = 0; rd(a, &v, 4); return v; }

static void fmt_num(char *o, long long v) {
    char t[32]; snprintf(t, sizeof t, "%lld", v < 0 ? -v : v);
    int n = (int)strlen(t), k = 0; char *p = o; if (v < 0) *p++ = '-';
    for (int i = 0; i < n; i++) { *p++ = t[i]; k = n - i - 1; if (k && k % 3 == 0) *p++ = ','; }
    *p = 0;
}

/* ------------------------------------------------------------------ life drain (Rogue) */
static int cur_drain(int rogue) { int d = (rogue ? g_drainBase : 10) - ((g_drainId && g_off[g_drainId]) ? 0 : g_drainBuys); return d < 0 ? 0 : d; }   /* life per second */
static int ware_price(const Ware *w) {
    if (w->kind == 2) return w->price + w->hp * g_drainBuys;
    if (w->kind == 3) return w->price + w->step * g_guardBuys;
    if (w->kind == 1) return w->price + w->step * g_wlvl[w->id];
    return w->price;
}
static int type_pct(int type) { return g_off[type] ? 0 : g_wlvl[type]; }
static int row_pct(u32 rva) {                       /* a weapon in two types (Sickle, TV...) gets both types' % added */
    int pct = 0;
    for (int j = 0; j < g_nwrow; j++) if (g_wrow[j].rva == rva) pct += type_pct(g_wrow[j].type);
    return pct;
}
static int type_count(int type) { int n = 0; for (int j = 0; j < g_nwrow; j++) if (g_wrow[j].type == type) n++; return n; }
/* Rogue runs: write each upgraded weapon's power into the game's weapon stats rows (hp, uses, power as short, u16, u16);
   outside a Rogue run, the preset's own power. NOT CONFIRMED in game that the game reads power from these rows while
   playing (DR Creator's Weapons page patches the same rows in the exe file). */
static int g_powRogue = -1;
static void apply_power(int rogue) {
    static int dirty = 1;
    if (rogue != g_powRogue) { g_powRogue = rogue; dirty = 1; }
    if (!dirty) return;
    dirty = 0;
    int changed = 0;
    for (int i = 0; i < g_nwrow; i++) {
        WRow *r = &g_wrow[i]; int seen = 0;
        for (int j = 0; j < i; j++) if (g_wrow[j].rva == r->rva) { seen = 1; break; }
        if (seen) continue;
        u16 *pw = (u16 *)(g_base + r->rva + 4);
        long long want = rogue ? ((long long)r->power * (100 + row_pct(r->rva)) + 50) / 100 : r->power;
        if (want > 65535) want = 65535;
        if (!readable(pw, 2) || *pw == want) continue;
        DWORD old; if (!VirtualProtect(pw, 2, PAGE_READWRITE, &old)) continue;
        *pw = (u16)want; VirtualProtect(pw, 2, old, &old); changed++;
    }
    if (changed) logf_("weapon power: %d rows set (%s)", changed, rogue ? "Rogue run" : "preset values");
}
static void power_changed(void) { g_powRogue = -1; }
static int cur_guard(void) { return (!g_guardId || g_off[g_guardId]) ? 0 : g_guardBuys; }   /* % less damage for followers */
static void write_guard(void) {                     /* hand the % to bhfights.py's exe code (every frame, cheap) */
    static int last = -1;
    int pct = cur_guard(); if (pct > 90) pct = 90;
    if (pct == last) return;
    u8 *m = (u8 *)(g_base + RVA_GUARD); DWORD old;
    if (!readable(m, 4) || !VirtualProtect(m, 4, PAGE_READWRITE, &old)) { logf_("guard: not writable"); last = pct; return; }
    *(volatile u32 *)m = pct ? 0x47530000u | (u32)pct : 0;
    VirtualProtect(m, 4, old, &old);
    last = pct; logf_("survivor guard: %d%% less damage for followers", pct);
}
static void update_drain(int infinity, int rogue) {
    g_lastRogue = rogue;
    g_drainMul = infinity ? cur_drain(rogue) / 10.0f : 1.0f;    /* the game's own drain is 10 life/s */
}
/* The game adds a frame step ([exe+0x115d740]) to a counter and takes 1 life when it passes a limit. At both copies of
   that code (0x1401a81f5, 0x14027a1fa; which one is Frank's Infinity drain is not confirmed) the step load jumps to a
   stub that multiplies the step by g_drainMul when the object is Frank (vtable = uPlayer). */
static void hook_drain_site(u64 rva, const char *what) {
    u8 *site = (u8 *)(g_base + rva);
    if (site[0] != 0xF3 || site[1] != 0x0F || site[2] != 0x10 || site[3] != 0x05) { logf_("drain %s: unexpected bytes", what); return; }
    u64 step = (u64)(site + 8) + (long long)*(int *)(site + 4);
    u8 *stub = NULL;
    for (u64 a = (g_base - 0x20000) & ~0xffffULL; a > g_base - 0x70000000ULL; a -= 0x10000) {
        stub = VirtualAlloc((void *)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (stub) break;
    }
    if (!stub) { logf_("drain %s: no memory", what); return; }
    u8 *c = stub;
    *c++ = 0x50;                                                            /* push rax */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = step; c += 8;                     /* mov rax, &step */
    *c++ = 0xF3; *c++ = 0x0F; *c++ = 0x10; *c++ = 0x00;                     /* movss xmm0, [rax] */
    *c++ = 0x48; *c++ = 0x8B; *c++ = 0x03;                                  /* mov rax, [rbx] */
    *c++ = 0x51;                                                            /* push rcx */
    *c++ = 0x48; *c++ = 0xB9; *(u64 *)c = g_base + RVA_PLAYERVT; c += 8;    /* mov rcx, uPlayer vtable */
    *c++ = 0x48; *c++ = 0x39; *c++ = 0xC8;                                  /* cmp rax, rcx */
    *c++ = 0x59;                                                            /* pop rcx */
    *c++ = 0x75; u8 *jne = c++;                                             /* jne done */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = (u64)&g_drainMul; c += 8;         /* mov rax, &g_drainMul */
    *c++ = 0xF3; *c++ = 0x0F; *c++ = 0x59; *c++ = 0x00;                     /* mulss xmm0, [rax] */
    *jne = (u8)(c - (jne + 1));
    *c++ = 0x58;                                                            /* done: pop rax */
    *c++ = 0xFF; *c++ = 0x25; *(u32 *)c = 0; c += 4; *(u64 *)c = (u64)(site + 8); c += 8;   /* jmp back */
    long long rel = (long long)stub - (long long)(site + 5);
    if (rel > 0x7fffffffLL || rel < -0x80000000LL) { logf_("drain %s: stub too far", what); return; }
    DWORD old;
    if (!VirtualProtect(site, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9; *(int *)(site + 1) = (int)rel; site[5] = site[6] = site[7] = 0x90;
    VirtualProtect(site, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 8);
    logf_("drain %s: stub at %p", what, stub);
}

/* Rogue runs: the same join PP for every survivor. 0x14011dfcd `mov ebx,[rax+0x10]` reads the survivor's rescue PP
   (5,000-30,000 by story order); right after, the game adds 25% when Frank has book 0x11d, then pays it (0x1400975b0).
   We swap the read for our number while the Rogue byte is on, so books and bonuses still multiply it. */
static void hook_equal_pp(void) {
    u8 *site = (u8 *)(g_base + 0x11dfcd);
    static const u8 want[7] = {0x8B, 0x58, 0x10, 0x85, 0xDB, 0x74, 0x70};   /* mov ebx,[rax+10]; test ebx,ebx; je +0x70 */
    if (memcmp(site, want, 7)) { logf_("equal PP: unexpected bytes, skipped"); return; }
    u8 *stub = NULL;
    for (u64 a = (g_base - 0x20000) & ~0xffffULL; a > g_base - 0x70000000ULL; a -= 0x10000) {
        stub = VirtualAlloc((void *)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (stub) break;
    }
    if (!stub) { logf_("equal PP: no memory"); return; }
    u8 *c = stub;
    *c++ = 0x8B; *c++ = 0x58; *c++ = 0x10;                                  /* mov ebx, [rax+0x10] */
    *c++ = 0x85; *c++ = 0xDB;                                               /* test ebx, ebx */
    *c++ = 0x74; u8 *jz1 = c++;                                             /* jz skip (no PP: game skips) */
    *c++ = 0x50;                                                            /* push rax */
    /* Mode split (2026-12-13, WORKBOARD rule 8): the full Rogue test, Infinity bit too (the Rogue byte alone was used) */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = g_base + RVA_MAIN; c += 8;        /* mov rax, &main */
    *c++ = 0x48; *c++ = 0x8B; *c++ = 0x00;                                  /* mov rax, [rax] */
    *c++ = 0x48; *c++ = 0x85; *c++ = 0xC0;                                  /* test rax, rax */
    *c++ = 0x74; u8 *jz4 = c++;                                             /* jz keep */
    *c++ = 0xF6; *c++ = 0x80; *(u32 *)c = OFF_MODE; c += 4; *c++ = 0x04;    /* test byte [rax+0x20e1c], 4 */
    *c++ = 0x74; u8 *jz5 = c++;                                             /* jz keep (not Infinity) */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = g_base + RVA_ROGUE; c += 8;       /* mov rax, &Rogue byte */
    *c++ = 0x80; *c++ = 0x38; *c++ = 0x00;                                  /* cmp byte [rax], 0 */
    *c++ = 0x74; u8 *jz2 = c++;                                             /* jz keep */
    *c++ = 0x48; *c++ = 0xB8; *(u64 *)c = (u64)&g_equalPP; c += 8;          /* mov rax, &g_equalPP */
    *c++ = 0x83; *c++ = 0x38; *c++ = 0x00;                                  /* cmp dword [rax], 0 */
    *c++ = 0x74; u8 *jz3 = c++;                                             /* jz keep (setting off) */
    *c++ = 0x8B; *c++ = 0x18;                                               /* mov ebx, [rax] */
    *jz2 = (u8)(c - (jz2 + 1)); *jz3 = (u8)(c - (jz3 + 1)); *jz4 = (u8)(c - (jz4 + 1)); *jz5 = (u8)(c - (jz5 + 1));
    *c++ = 0x58;                                                            /* keep: pop rax */
    *c++ = 0xFF; *c++ = 0x25; *(u32 *)c = 0; c += 4; *(u64 *)c = g_base + 0x11dfd4; c += 8;    /* jmp 0x14011dfd4 */
    *jz1 = (u8)(c - (jz1 + 1));
    *c++ = 0xFF; *c++ = 0x25; *(u32 *)c = 0; c += 4; *(u64 *)c = g_base + 0x11e044; c += 8;    /* skip: jmp 0x14011e044 */
    long long rel = (long long)stub - (long long)(site + 5);
    if (rel > 0x7fffffffLL || rel < -0x80000000LL) { logf_("equal PP: stub too far"); return; }
    DWORD old;
    if (!VirtualProtect(site, 7, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9; *(int *)(site + 1) = (int)rel; site[5] = site[6] = 0x90;
    VirtualProtect(site, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 7);
    logf_("equal PP: stub at %p (%d PP per survivor in Rogue runs)", stub, g_equalPP);
}

/* ------------------------------------------------------------------ shop state */
static int g_open, g_closing, g_tab, g_sel[4], g_top[4];
#define OWNED 3
static char g_msg[96]; static u32 g_msgCol; static ULONGLONG g_msgUntil;
static u32 g_prevGroup6;
static u8 g_kprev[256]; static u32 g_pprev;
static ULONGLONG g_holdT[4]; static int g_holdOn[4];

static void say(const char *s, u32 col) { strncpy(g_msg, s, sizeof g_msg - 1); g_msgCol = col; g_msgUntil = GetTickCount64() + 3000; }

static int list_of(int tab, int *ids, int max) {     /* ware indexes shown on a page */
    int n = 0;
    if (tab < OWNED) { for (int i = 0; i < g_nware && n < max; i++) if (g_ware[i].kind == tab || (tab == 2 && g_ware[i].kind == 3)) ids[n++] = i; }
    else {
        for (int i = 0; i < g_nware && n < max; i++) if (g_ware[i].kind == 2 && g_drainBuys) ids[n++] = i;
        for (int i = 0; i < g_nware && n < max; i++) if (g_ware[i].kind == 3 && g_guardBuys) ids[n++] = i;
        for (int i = 0; i < g_nware && n < max; i++) if (g_ware[i].kind == 1 && g_wlvl[g_ware[i].id]) ids[n++] = i;
        for (int i = 0; i < g_nware && n < max; i++) if (g_ware[i].kind == 0 && g_own[g_ware[i].id]) ids[n++] = i;
    }
    return n;
}

static void shop_open(u64 main) {
    g_prevGroup6 = ru(main + OFF_GROUP6);
    *(volatile u32 *)(main + OFF_GROUP6) = g_prevGroup6 | PAUSE_MASK;
    g_open = 1; g_closing = 0; g_msg[0] = 0;
    logf_("open (group6 was %x)", g_prevGroup6);
}
static void shop_unpause(u64 main) {
    if (main) *(volatile u32 *)(main + OFF_GROUP6) = g_prevGroup6;
    g_open = 0; g_closing = 0;
    logf_("closed");
}

/* cash register sound on a purchase (Nick 2026-12-10): rogueshop_buy.wav, cut by rogueshop.py from the game's own
   Cash Register item sounds when the preset is installed. Read into memory when the game starts: building a preset
   with the shop off deletes the file, also while the game is running, and then a buy was silent. */
static u8 *g_buyWav;
static void buy_sound_load(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\rogueshop_buy.wav", g_dir);
    FILE *f = fopen(p, "rb");
    long n = 0;
    if (f && !fseek(f, 0, SEEK_END)) n = ftell(f);
    if (n > 44 && n < 4000000) {
        u8 *m = (u8 *)malloc(n);
        if (m && !fseek(f, 0, SEEK_SET) && fread(m, 1, n, f) == (size_t)n) g_buyWav = m; else free(m);
    }
    if (f) fclose(f);
    if (g_buyWav) logf_("buy sound loaded, %ld bytes", n); else logf_("buy sound file missing or unreadable");
}
static void cha_ching(void) {
    if (!g_buyWav) buy_sound_load();
    if (!g_buyWav) return;
    int ok = PlaySoundA((LPCSTR)g_buyWav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    logf_(ok ? "buy sound played" : "buy sound did not play");
}

static void buy(int wi) {
    Ware *w = &g_ware[wi];
    char b[96], n[32];
    if (g_tab == OWNED) {                                           /* owned page: pick the start weapon */
        {                                                    /* books and life drain: switch on / off */
            if (w->kind == 2) g_drainId = w->id;
            g_off[w->id] ^= 1;
            if (w->kind == 0) g_bookOn[w->id] = !g_off[w->id];
            save_progress();
            snprintf(b, sizeof b, "%s%s: %s", w->kind == 2 ? "Life drain upgrade" : w->kind == 3 ? "Survivor guard" : w->name, w->kind == 1 ? " damage" : "", g_off[w->id] ? "OFF" : "ON");
            if (w->kind == 1) power_changed();
            say(b, g_off[w->id] ? rgba(200, 200, 200, 255) : rgba(120, 220, 120, 255)); logf_("toggle %d -> %s", w->id, g_off[w->id] ? "off" : "on");
        }
        return;
    }
    if (w->kind == 2) {                                         /* life drain: repeat buys, 1 life/s each */
        int p = ware_price(w);
        if (!cur_drain(g_lastRogue)) { say("Frank no longer loses life over time", rgba(200, 200, 200, 255)); return; }
        if (g_bank < p) { fmt_num(n, p - g_bank); snprintf(b, sizeof b, "Not enough PP (%s more)", n); say(b, rgba(255, 90, 80, 255)); return; }
        g_bank -= p; g_drainBuys++; save_progress(); cha_ching();
        int d = cur_drain(g_lastRogue);
        if (d) snprintf(b, sizeof b, "Life drain now %d per second", d); else snprintf(b, sizeof b, "No more life drain!");
        say(b, rgba(120, 220, 120, 255)); logf_("drain buy %d for %d, bank %lld", g_drainBuys, p, g_bank);
        return;
    }
    if (w->kind == 3) {                                         /* survivor guard: repeat buys, 1% each, up to w->hp */
        int p = ware_price(w);
        if (g_guardBuys >= w->hp) { snprintf(b, sizeof b, "Survivor guard is at the most (%d%%)", w->hp); say(b, rgba(200, 200, 200, 255)); return; }
        if (g_bank < p) { fmt_num(n, p - g_bank); snprintf(b, sizeof b, "Not enough PP (%s more)", n); say(b, rgba(255, 90, 80, 255)); return; }
        g_bank -= p; g_guardBuys++; save_progress(); cha_ching();
        snprintf(b, sizeof b, "Joined survivors now take %d%% less damage", g_guardBuys);
        say(b, rgba(120, 220, 120, 255)); logf_("guard buy %d for %d, bank %lld", g_guardBuys, p, g_bank);
        return;
    }
    if (w->kind == 1) {                                         /* weapon damage: repeat buys, +1% each */
        int p = ware_price(w);
        if (g_wlvl[w->id] >= WMAX) { say("This weapon is at the most damage (+100%)", rgba(200, 200, 200, 255)); return; }
        if (g_bank < p) { fmt_num(n, p - g_bank); snprintf(b, sizeof b, "Not enough PP (%s more)", n); say(b, rgba(255, 90, 80, 255)); return; }
        g_bank -= p; g_wlvl[w->id]++; save_progress(); power_changed(); cha_ching();
        snprintf(b, sizeof b, "%s: +%d%% damage", w->name, g_wlvl[w->id]);
        say(b, rgba(120, 220, 120, 255)); logf_("damage buy %d -> +%d%% for %d, bank %lld", w->id, g_wlvl[w->id], p, g_bank);
        return;
    }
    if (g_own[w->id]) { say("You already own it", rgba(200, 200, 200, 255)); return; }
    if (g_bank < w->price) { fmt_num(n, w->price - g_bank); snprintf(b, sizeof b, "Not enough PP (%s more)", n); say(b, rgba(255, 90, 80, 255)); return; }
    g_bank -= w->price; g_own[w->id] = 1;
    if (w->kind == 0) { g_bookOn[w->id] = 1; snprintf(b, sizeof b, "Bought %s - on from now", w->name); }
    else snprintf(b, sizeof b, "Bought %s", w->name);
    save_progress();
    cha_ching();
    say(b, rgba(120, 220, 120, 255));
    logf_("buy %d for %d, bank %lld", w->id, w->price, g_bank);
}

/* ------------------------------------------------------------------ start weapon */
static int give_weapon(int id) {
    Ware *w = ware_by_id(id);
    u64 inv = rq(g_base + RVA_INV);
    if (!w || !inv || !readable((void *)(inv + 0x11f0), 0x24 * 16 + 0x80)) { logf_("give %d: no inventory", id); return 0; }
    u8 *cnt = (u8 *)(inv + 0x1454), cap = *(u8 *)(inv + 0x1455);
    if (*cnt >= cap || *cnt >= 15) { logf_("give %d: item list full (%d/%d)", id, *cnt, cap); return 0; }
    u8 *s = (u8 *)(inv + 0x11f0 + *cnt * 0x24);
    memset(s, 0, 0x24);
    *(u16 *)s = (u16)id;
    *(float *)(s + 4) = (float)w->hp; *(float *)(s + 8) = (float)w->hp;
    if (w->ammo > 1) { *(u16 *)(s + 0xc) = (u16)w->ammo; *(u16 *)(s + 0xe) = (u16)w->ammo; }
    (*cnt)++;
    logf_("give %d into slot %d (count now %d of %d)", id, *cnt - 1, *cnt, cap);
    return 1;
}

static u32 g_runSeen = 0xffffffff, g_lastClock; static int g_given; static ULONGLONG g_validSince;
static void start_weapon(u64 main, int ok) {
    if (!ok) { g_validSince = 0; return; }
    ULONGLONG now = GetTickCount64();
    if (!g_validSince) g_validSince = now;
    u64 task = rq(main + OFF_TASK); if (!task) return;
    u32 clock = ru(task + OFF_CLOCK), rs = ru(task + OFF_RUNSTART);
    if (rs != g_runSeen || clock + 3600 < g_lastClock) {
        logf_("run start %u (clock %u)", rs, clock);
        g_given = 0; g_runSeen = rs;
    }
    g_lastClock = clock;
    if (g_given) return;
    if (clock < rs || clock - rs >= 18000) { g_given = 1; return; }      /* only in the first 10 game minutes */
    if (now - g_validSince < 3000) return;                               /* let the game finish setting Frank up */
    g_given = 1;                                                         /* start weapon dropped (Nick 2026-12-08): damage upgrades instead */
}

/* ------------------------------------------------------------------ shop PP from Frank's PP */
static u32 g_lastPP; static int g_ppValid;
static void track_pp(int ok) {
    if (!ok) { g_ppValid = 0; return; }
    u64 sc = rq(g_base + RVA_SCORE); if (!sc) { g_ppValid = 0; return; }
    u32 pp = ru(sc + 0x50);
    if (!g_ppValid) { g_lastPP = pp; g_ppValid = 1; return; }
    if (pp > g_lastPP) {
        u32 d = pp - g_lastPP;
        if (d < 5000000) { g_bank += d; g_earned += d; g_dirty = 1; logf_("pp +%u -> bank %lld", d, g_bank); }
    }
    g_lastPP = pp;
}

/* ------------------------------------------------------------------ test commands */
static char g_cmds[16][32]; static int g_ncmd, g_icmd;
static void read_cmds(void) {
    static int n; if (++n % 10) return;
    if (g_icmd < g_ncmd) return;
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\rogueshop_cmd.txt", g_dir);
    FILE *f = fopen(p, "r"); if (!f) return;
    g_ncmd = g_icmd = 0; char line[64];
    while (g_ncmd < 16 && fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n ")] = 0; if (line[0]) strncpy(g_cmds[g_ncmd++], line, 31); }
    fclose(f); DeleteFileA(p);
}

/* ------------------------------------------------------------------ input */
enum { A_OPEN = 1, A_UP = 2, A_DOWN = 4, A_LEFT = 8, A_RIGHT = 16, A_BUY = 32, A_CLOSE = 64 };
static int held_ui(const u8 *k, u32 pad, int which) {
    switch (which) {
    case 0: return (k[0xC8] | k[0x11]) & 0x80 || (pad & 0x10);    /* up: arrow, W, d-pad */
    case 1: return (k[0xD0] | k[0x1F]) & 0x80 || (pad & 0x40);    /* down: arrow, S, d-pad */
    case 2: return (k[0xCB] | k[0x1E]) & 0x80 || (pad & 0x180);   /* left: arrow, A, d-pad, LB */
    case 3: return (k[0xCD] | k[0x20]) & 0x80 || (pad & 0x220);   /* right: arrow, D, d-pad, RB */
    }
    return 0;
}
static int g_bTalk;
static int read_input(int *anyHeld) {
    int act = 0; g_bTalk = 0;
    u64 sp = rq(g_base + RVA_SPAD);
    u8 k[256]; u32 pad = 0;
    if (!sp || !rd(sp + OFF_KEYS, k, 256)) memset(k, 0, 256);
    for (int n = 0; sp && n < 4; n++) pad |= ru(sp + OFF_PADHELD + n * 0x678);
#define KE(sc) ((k[sc] & 0x80) && !(g_kprev[sc] & 0x80))
#define PE(m) ((pad & (m)) == (m) && (g_pprev & (m)) != (m))
    if (KE(g_keyOpen) || (g_padOpen && PE(g_padOpen))) act |= A_OPEN;
    if (KE(0x1C) || KE(0x12) || PE(0x4000)) act |= A_BUY;                  /* Enter, E, A */
    if (KE(0x0E) || KE(0x01) || PE(0x2000)) act |= A_CLOSE;                /* Backspace, Esc, B */
    if (KE(g_hKey) || (g_hPad && PE(g_hPad))) g_hOpenAct = 1;              /* hunt list key */
    if (KE(0x12) || PE(0x2000)) { g_hTalkAct = 1; g_bTalk = 1; }           /* talk: E, B (also opens a storage box) */
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < 4; i++) {
        int h = held_ui(k, pad, i);
        if (h && !g_holdOn[i]) { act |= (A_UP << i); g_holdT[i] = now + 350; }
        else if (h && now >= g_holdT[i]) { act |= (A_UP << i); g_holdT[i] = now + 110; }
        g_holdOn[i] = h;
    }
    *anyHeld = (k[0x1C] | k[0x12] | k[0x0E] | k[0x01] | k[g_keyOpen] | k[g_hKey & 0xff]) & 0x80 || (pad & (0x6000 | g_padOpen | g_hPad));
    memcpy(g_kprev, k, 256); g_pprev = pad;
    return act;
}

/* ------------------------------------------------------------------ drawing the shop */
static void text_r(float xr, float y, const char *s, float px, u32 c) { text(xr - text_w(s, px), y, s, px, c); }
static void frame_box(float x0, float y0, float x1, float y1, float t, u32 c) {
    rect(x0, y0, x1, y0 + t, c); rect(x0, y1 - t, x1, y1, c); rect(x0, y0, x0 + t, y1, c); rect(x1 - t, y0, x1, y1, c);
}

static void draw_shop(void) {
    float s = g_H / 1080.0f, W = 1180 * s, H = 800 * s;
    float x0 = (g_W - W) / 2, y0 = (g_H - H) / 2, x1 = x0 + W, y1 = y0 + H, pad = 34 * s;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(150, 150, 150, 255),
        green = rgba(120, 220, 120, 255), red = rgba(255, 110, 90, 255);
    char b[128], n[32];
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 120));
    rect(x0, y0, x1, y1, rgba(12, 12, 16, 232));
    frame_box(x0, y0, x1, y1, 3 * s, gold);
    text(x0 + pad, y0 + 22 * s, g_tab == OWNED ? "OWNED ITEMS" : "BOSS HUNT SHOP", 46 * s, gold);
    fmt_num(n, g_bank); snprintf(b, sizeof b, "%s PP", n);
    text_r(x1 - pad, y0 + 26 * s, b, 40 * s, white);
    text_r(x1 - pad - text_w(b, 40 * s) - 16 * s, y0 + 36 * s, "SHOP", 26 * s, grey);
    const char *tabs[4] = {"BOOKS", "WEAPONS", "UPGRADES", "OWNED"};
    float tx = x0 + pad, ty = y0 + 92 * s;
    for (int i = 0; i < 4; i++) {
        float tw = text_w(tabs[i], 32 * s);
        text(tx, ty, tabs[i], 32 * s, i == g_tab ? gold : grey);
        if (i == g_tab) rect(tx, ty + 40 * s, tx + tw, ty + 43 * s, gold);
        tx += tw + 48 * s;
    }
    rect(x0 + pad, ty + 50 * s, x1 - pad, ty + 51.5f * s, rgba(255, 200, 60, 90));

    int ids[80]; int cnt = list_of(g_tab, ids, 80);
    int rows = 8; float ry = ty + 64 * s, rh = 46 * s;
    if (g_sel[g_tab] >= cnt) g_sel[g_tab] = cnt ? cnt - 1 : 0;
    if (g_sel[g_tab] < g_top[g_tab]) g_top[g_tab] = g_sel[g_tab];
    if (g_sel[g_tab] >= g_top[g_tab] + rows) g_top[g_tab] = g_sel[g_tab] - rows + 1;
    if (!cnt) text(x0 + pad, ry + 8 * s, g_tab == OWNED ? "Nothing owned yet. Buy books and weapons with your shop PP." : "Nothing for sale.", 28 * s, grey);
    for (int r = 0; r < rows && g_top[g_tab] + r < cnt; r++) {
        int i = g_top[g_tab] + r; Ware *w = &g_ware[ids[i]];
        float y = ry + r * rh; int sel = i == g_sel[g_tab];
        if (sel) rect(x0 + pad - 10 * s, y - 4 * s, x1 - pad + 10 * s, y + rh - 6 * s, rgba(255, 200, 60, 45));
        if (w->kind == 2) { int d = cur_drain(g_lastRogue);
            if (d) snprintf(b, sizeof b, "%sLife drain: %d per second", sel ? "> " : "  ", d);
            else snprintf(b, sizeof b, "%sLife drain: none", sel ? "> " : "  "); }
        else if (w->kind == 3) snprintf(b, sizeof b, "%sSurvivor guard: %d%% less damage", sel ? "> " : "  ", g_guardBuys);
        else if (w->kind == 1 && g_wlvl[w->id]) snprintf(b, sizeof b, "%s%s  +%d%%", sel ? "> " : "  ", w->name, g_wlvl[w->id]);
        else snprintf(b, sizeof b, "%s%s", sel ? "> " : "  ", w->name);
        text(x0 + pad, y, b, 30 * s, sel ? gold : white);
        if (g_tab == OWNED) {
            if (g_off[w->id]) text_r(x1 - pad, y, "OFF", 28 * s, red);
            else if (w->kind == 1) { snprintf(b, sizeof b, "ON  +%d%% damage", g_wlvl[w->id]); text_r(x1 - pad, y, b, 28 * s, green); }
            else if (w->kind == 2) { snprintf(b, sizeof b, "ON  -%d per second", g_drainBuys); text_r(x1 - pad, y, b, 28 * s, green); }
            else if (w->kind == 3) { snprintf(b, sizeof b, "ON  -%d%% damage", g_guardBuys); text_r(x1 - pad, y, b, 28 * s, green); }
            else text_r(x1 - pad, y, "ON", 28 * s, green);
        } else if (w->kind == 2 && !cur_drain(g_lastRogue)) text_r(x1 - pad, y, "DONE", 28 * s, green);
        else if (w->kind == 1 && g_wlvl[w->id] >= WMAX) text_r(x1 - pad, y, "MAX", 28 * s, green);
        else if (w->kind == 3 && g_guardBuys >= w->hp) text_r(x1 - pad, y, "MAX", 28 * s, green);
        else if (w->kind == 0 && g_own[w->id]) text_r(x1 - pad, y, "OWNED", 28 * s, green);
        else { int pr = ware_price(w); fmt_num(n, pr); snprintf(b, sizeof b, "%s PP", n); text_r(x1 - pad, y, b, 28 * s, g_bank >= pr ? white : red); }
    }
    if (g_top[g_tab] > 0) text_r(x1 - pad, ry - 30 * s, "more above", 20 * s, grey);
    if (g_top[g_tab] + rows < cnt) text_r(x1 - pad, ry + rows * rh - 8 * s, "more below", 20 * s, grey);

    float dy = ry + rows * rh + 16 * s;
    rect(x0 + pad, dy - 8 * s, x1 - pad, dy - 6.5f * s, rgba(255, 200, 60, 90));
    if (cnt) {
        Ware *w = &g_ware[ids[g_sel[g_tab]]];
        char d[260]; strncpy(d, w->desc, sizeof d - 1); d[sizeof d - 1] = 0;
        float ly = dy; int ln = 0;
        for (char *t = strtok(d, "~"); t && ln < 4; t = strtok(NULL, "~"), ln++) { text(x0 + pad, ly, t, 25 * s, rgba(215, 215, 215, 255)); ly += 31 * s; }
        if (w->kind == 1 && g_tab != OWNED) {
            snprintf(b, sizeof b, "Now +%d%% for %d weapons of this type. Each buy: +1%%. Boss Hunt runs only.", g_wlvl[w->id], type_count(w->id));
            text(x0 + pad, ly, b, 25 * s, grey);
        }
        if (w->unproven) text_r(x1 - pad, dy, "NOT CONFIRMED", 22 * s, red);
    }
    if (g_msg[0] && GetTickCount64() < g_msgUntil) text(x0 + pad, y1 - 92 * s, g_msg, 28 * s, g_msgCol);
    text(x0 + pad, y1 - 46 * s, g_tab == OWNED ? "Up/Down choose   Left/Right page   Enter or A: switch on/off   Backspace or B: close"
                                           : "Up/Down choose   Left/Right page   Enter or A: buy   Backspace or B: close", 22 * s, grey);
}

#include "hunt.c"
#include "pausemenu.c"   /* Boss Hunt pause menu (Group C session): CASE FILE / BUILD / title */
#include "srprops.c"     /* Security Room Freezer + gun rack objects, Boss Hunt only (fix chat local_8e481f25) */

/* ------------------------------------------------------------------ storage boxes: screen */
static int g_box = -1, g_bcol, g_bsel[2];
static u8 *inv_list(int *cnt, int *room) {
    u64 inv = rq(g_base + RVA_INV);
    if (!inv || !readable((void *)(inv + 0x11cc), 0x1456 - 0x11cc)) return NULL;
    *cnt = *(u8 *)(inv + 0x1454); *room = *(u8 *)(inv + 0x1455);
    if (*cnt > 16) *cnt = 16;
    return (u8 *)inv;
}
static const char *iname(int id, char *buf) {
    if (id > 0 && id < NITEM && g_iname[id][0]) return g_iname[id];
    snprintf(buf, 24, "Item %d", id); return buf;
}
static int box_takes(int b, int id) {
    int k = (id > 0 && id < NITEM) ? g_ikind[id] : 0;
    return k && (g_bdef[b].kinds >> (k - 1) & 1);
}
/* why an item does not go in box b (UX pass 2026-12-10, fix chat local_8e481f25): name where it does go */
static void box_why(int b, int id, char *m, int n) {
    int k = (id > 0 && id < NITEM) ? g_ikind[id] : 0, other = -1;
    for (int i = 0; i < g_nbox; i++) if (i != b && k && (g_bdef[i].kinds >> (k - 1) & 1)) other = i;
    if (k == 8) snprintf(m, n, "Books stay with Frank.");
    else if (other >= 0) snprintf(m, n, "That goes in the %s.", g_bdef[other].name);
    else snprintf(m, n, "The %s only takes %s.", g_bdef[b].name, g_bdef[b].kinds == 0x20 ? "food and drinks" : "weapons");
}
static int fit_from(int b, u8 *inv, int cnt, int i) {   /* first of Frank's items from i on (wrapping) that fits box b, or -1 */
    for (int j = 0; inv && j < cnt; j++) { int x = (i + j) % cnt; if (box_takes(b, *(u16 *)(inv + 0x11f0 + x * 0x24))) return x; }
    return -1;
}
static int box_near(u64 pl) {
    u64 ap = rq(g_base + RVA_AREA);
    u32 area = ap ? (ru(ap + 0x40) & 0xffff) : 0;
    float pos[3]; if (!rd(pl + 0x40, pos, 12)) return -1;
    int best = -1; float bd = 0;                                          /* the nearest box Frank is in reach of */
    for (int b = 0; b < g_nbox; b++) {
        BoxDef *d = &g_bdef[b]; float dx = pos[0] - d->x, dz = pos[2] - d->z, dd = dx * dx + dz * dz;
        if (area == d->area && dd < d->r * d->r && pos[1] > d->y - 250 && pos[1] < d->y + 250 && (best < 0 || dd < bd)) { best = b; bd = dd; }
    }
    return best;
}
static void box_store(int b) {           /* Frank's chosen carried item -> box */
    int cnt, room; u8 *inv = inv_list(&cnt, &room); char nb[24], m[96];
    if (!inv || g_bsel[1] >= cnt) return;
    u8 *sl = inv + 0x11f0 + g_bsel[1] * 0x24; int id = *(u16 *)sl;
    if (!box_takes(b, id)) { box_why(b, id, m, sizeof m); say(m, rgba(255, 110, 90, 255)); return; }
    if (g_bn[b] >= g_bdef[b].size) { snprintf(m, sizeof m, "The %s is full. Take something out first.", g_bdef[b].name); say(m, rgba(255, 110, 90, 255)); return; }
    memcpy(g_bx[b][g_bn[b]++], sl, 0x24);
    memmove(sl, sl + 0x24, (cnt - 1 - g_bsel[1]) * 0x24);                /* close the gap like the game's own list shifts */
    memset(inv + 0x11f0 + (cnt - 1) * 0x24, 0, 0x24);
    *(u8 *)(inv + 0x1454) = (u8)(cnt - 1); *(u16 *)(inv + 0x11cc) = 0;
    g_dirty = 1; save_progress();
    snprintf(m, sizeof m, "Put in: %s", iname(id, nb)); say(m, rgba(120, 220, 120, 255));
    { int f = fit_from(b, inv, cnt - 1, g_bsel[1] < cnt - 1 ? g_bsel[1] : 0); if (f >= 0) g_bsel[1] = f; else if (g_bn[b]) g_bcol = 0; }
    logf_("box %d: stored %d (slot %d), box %d/%d, list %d", b, id, g_bsel[1], g_bn[b], g_bdef[b].size, cnt - 1);
}
static void box_take(int b) {            /* box -> a free spot in Frank's items (same check as the game: count < room) */
    int cnt, room; u8 *inv = inv_list(&cnt, &room); char nb[24], m[96];
    if (!inv || g_bsel[0] >= g_bn[b]) return;
    if (cnt >= room || cnt >= 16) { say("Frank's items are full. Put something in first.", rgba(255, 110, 90, 255)); return; }
    u8 *e = g_bx[b][g_bsel[0]]; int id = *(u16 *)e;
    memcpy(inv + 0x11f0 + cnt * 0x24, e, 0x24);
    *(u8 *)(inv + 0x1454) = (u8)(cnt + 1);
    memmove(e, e + 0x24, (g_bn[b] - 1 - g_bsel[0]) * 0x24); g_bn[b]--; memset(g_bx[b][g_bn[b]], 0, 0x24);
    g_dirty = 1; save_progress();
    snprintf(m, sizeof m, "Took out: %s", iname(id, nb)); say(m, rgba(120, 220, 120, 255));
    if (!g_bn[b]) g_bcol = 1;                                             /* box empty: back to Frank's side */
    logf_("box %d: took %d into list slot %d, box %d/%d", b, id, cnt, g_bn[b], g_bdef[b].size);
}
static void item_line(float x, float y, float xr, const u8 *e, int sel, float s, u32 col) {
    char b[96], nb[24]; int id = *(u16 *)e; float dur = *(const float *)(e + 4);
    snprintf(b, sizeof b, "%s%s", sel ? "> " : "  ", iname(id, nb));
    text(x, y, b, 28 * s, col);
    int hp = (id > 0 && id < NITEM) ? g_ihp[id] : 0;
    if (hp > 1 && dur > 0 && dur <= hp * 2 && g_ikind[id] != 6) {    /* durability left, not for food (kind 5) */ snprintf(b, sizeof b, "%d%%", (int)(dur * 100 / hp + 0.5f)); text_r(xr, y + 2 * s, b, 24 * s, rgba(150, 150, 150, 255)); }
}
static void draw_box(u64 pl) {
    int b = g_box; BoxDef *d = &g_bdef[b];
    float s = g_H / 1080.0f, W = 1180 * s, H = 800 * s;
    float x0 = (g_W - W) / 2, y0 = (g_H - H) / 2, x1 = x0 + W, y1 = y0 + H, pad = 34 * s, mid = (x0 + x1) / 2;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(150, 150, 150, 255);
    char t[96], nb[24];
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 120));
    rect(x0, y0, x1, y1, rgba(12, 12, 16, 232));
    frame_box(x0, y0, x1, y1, 3 * s, gold);
    for (char *c = t, *n = d->name; (*c = (char)toupper((unsigned char)*n)) != 0; c++, n++) ;
    text(x0 + pad, y0 + 22 * s, t, 46 * s, gold);
    text_r(x1 - pad, y0 + 34 * s, d->kinds == 0x20 ? "food and drinks only" : "weapons (no food, no books)", 26 * s, grey);
    float ty = y0 + 92 * s;
    snprintf(t, sizeof t, "STORED  %d / %d", g_bn[b], d->size); text(x0 + pad, ty, t, 32 * s, g_bcol == 0 ? gold : grey);
    int cnt = 0, room = 0; u8 *inv = inv_list(&cnt, &room);
    snprintf(t, sizeof t, "FRANK'S ITEMS  %d / %d", cnt, room); text(mid + pad, ty, t, 32 * s, g_bcol == 1 ? gold : grey);
    rect(x0 + pad, ty + 50 * s, x1 - pad, ty + 51.5f * s, rgba(255, 200, 60, 90));
    rect(mid - 1 * s, ty + 60 * s, mid + 1 * s, y1 - 120 * s, rgba(255, 200, 60, 60));
    float ry = ty + 64 * s, rh = 44 * s;
    if (g_bsel[0] >= g_bn[b]) g_bsel[0] = g_bn[b] ? g_bn[b] - 1 : 0;
    if (g_bsel[1] >= cnt) g_bsel[1] = cnt ? cnt - 1 : 0;
    for (int i = 0; i < d->size; i++) {
        float y = ry + i * rh * (10.0f / (d->size > 10 ? d->size : 10));
        int sel = g_bcol == 0 && i == g_bsel[0];
        if (sel && i < g_bn[b]) rect(x0 + pad - 10 * s, y - 4 * s, mid - pad + 10 * s, y + rh - 6 * s, rgba(255, 200, 60, 45));
        if (i < g_bn[b]) item_line(x0 + pad, y, mid - pad, g_bx[b][i], sel, s, sel ? gold : white);
        else text(x0 + pad, y, "  - empty -", 26 * s, rgba(90, 90, 90, 255));
    }
    for (int i = 0; inv && i < cnt; i++) {
        float y = ry + i * rh; u8 *e = inv + 0x11f0 + i * 0x24; int sel = g_bcol == 1 && i == g_bsel[1];
        int ok = box_takes(b, *(u16 *)e);
        if (sel) rect(mid + pad - 10 * s, y - 4 * s, x1 - pad + 10 * s, y + rh - 6 * s, rgba(255, 200, 60, 45));
        item_line(mid + pad, y, x1 - pad, e, sel, s, sel ? gold : ok ? white : grey);
    }
    if (inv && !cnt) text(mid + pad, ry, "  Nothing carried.", 26 * s, grey);
    else if (inv && fit_from(b, inv, cnt, 0) < 0) text(mid + pad, ry + cnt * rh + 8 * s, "  Nothing here goes in this box.", 24 * s, grey);
    u64 held = rq(pl + 0x1230);
    if (held && readable((void *)(held + 0x36fc), 2)) {
        snprintf(t, sizeof t, "In hand: %s (not in this list: switch items to put it in)", iname(*(u16 *)(held + 0x36fc), nb));
        text(mid + pad, y1 - 140 * s, t, 22 * s, grey);
    }
    if (g_msg[0] && GetTickCount64() < g_msgUntil) text(x0 + pad, y1 - 92 * s, g_msg, 28 * s, g_msgCol);
    text(x0 + pad, y1 - 46 * s, g_bcol == 0 ? "Up/Down choose   Left/Right other side   E, Enter or A: take out   B, Esc or Backspace: close"
                                            : "Up/Down choose   Left/Right other side   E, Enter or A: put in   B, Esc or Backspace: close", 22 * s, grey);
}
static void draw_box_prompt(int b) {
    float s = g_H / 1080.0f; char t[96];
    snprintf(t, sizeof t, "E / B: open the %s  (%d / %d inside)", g_bdef[b].name, g_bn[b], g_bdef[b].size);
    float w = text_w(t, 30 * s), x = (g_W - w) / 2, y = g_H - 190 * s;
    rect(x - 18 * s, y - 10 * s, x + w + 18 * s, y + 46 * s, rgba(12, 12, 16, 200));
    text(x, y, t, 30 * s, rgba(255, 200, 60, 255));
}
static void box_keys(int act) {
    int cnt = 0, room = 0; inv_list(&cnt, &room);
    int n = g_bcol == 0 ? g_bn[g_box] : cnt;
    if (act & (A_LEFT | A_RIGHT)) {
        g_bcol ^= 1; g_msg[0] = 0;
        if (g_bcol == 1) { u8 *inv = inv_list(&cnt, &room); int f = fit_from(g_box, inv, cnt, g_bsel[1]); if (f >= 0) g_bsel[1] = f; }
        return; }
    if ((act & A_UP) && n) g_bsel[g_bcol] = (g_bsel[g_bcol] + n - 1) % n;
    if ((act & A_DOWN) && n) g_bsel[g_bcol] = (g_bsel[g_bcol] + 1) % n;
    if (act & A_BUY) { if (g_bcol == 0) box_take(g_box); else box_store(g_box); }
}

/* ------------------------------------------------------------------ title menu: SHOP or START on the Rogue row */
static int g_title, g_tsel, g_tWait;     /* g_title: 0 off, 1 choice box, 2 shop; g_tWait: let go of the keys before handing back */
static void shop_keys(int act);
static void draw_choice(void) {
    float s = g_H / 1080.0f, W = 600 * s, H = 300 * s, x0 = (g_W - W) / 2, y0 = (g_H - H) / 2;
    u32 gold = rgba(255, 200, 60, 255), white = rgba(240, 240, 240, 255), grey = rgba(150, 150, 150, 255);
    rect(0, 0, g_W, g_H, rgba(0, 0, 0, 120));
    rect(x0, y0, x0 + W, y0 + H, rgba(12, 12, 16, 235));
    frame_box(x0, y0, x0 + W, y0 + H, 3 * s, gold);
    text(x0 + 34 * s, y0 + 24 * s, "DEAD RISING: BOSS HUNT", 36 * s, gold);
    const char *opt[2] = {"SHOP", "START"};
    for (int i = 0; i < 2; i++) {
        float y = y0 + 96 * s + i * 62 * s;
        if (i == g_tsel) rect(x0 + 24 * s, y - 6 * s, x0 + W - 24 * s, y + 50 * s, rgba(255, 200, 60, 45));
        char b[32]; snprintf(b, sizeof b, "%s%s", i == g_tsel ? "> " : "  ", opt[i]);
        text(x0 + 40 * s, y, b, 40 * s, i == g_tsel ? gold : white);
    }
    char n[32], b[64]; fmt_num(n, g_bank); snprintf(b, sizeof b, "%s shop PP", n);
    text(x0 + 34 * s, y0 + H - 48 * s, b, 24 * s, grey);
    seed_text(b, sizeof b); text_r(x0 + W - 34 * s, y0 + H - 48 * s, b, 24 * s, grey);
}
static void draw_seed_line(void) {         /* Boss Hunt row lit on the title menu: the next run's seed, bottom centre */
    float s = g_H / 1080.0f; char b[48]; seed_text(b, sizeof b);
    float w = text_w(b, 28 * s), x = (g_W - w) / 2, y = g_H - 70 * s;
    rect(x - 16 * s, y - 8 * s, x + w + 16 * s, y + 40 * s, rgba(12, 12, 16, 200));
    text(x, y, b, 28 * s, rgba(255, 200, 60, 255));
}
/* ------------------------------------------------------------------ HUD PP line right of the life blocks (Boss Hunt #17) */
/* Spot from Nick's screenshot, HUD virtual 1280x720 scaled by window height (NOT CONFIRMED on a live screenshot yet):
   life panel ends x 301, row 1 y 52-77. Box: x 310, y 51, height 28, black see-through, thin gold edge. */
static u8 g_hudLast; static int g_hudAge = 99;
static void pphud_init(void) {
    u8 *m = (u8 *)(g_base + RVA_PHUD); DWORD old;
    if (!readable(m, 4) || !VirtualProtect(m, 4, PAGE_READWRITE, &old)) { logf_("phud magic not writable"); return; }
    *(volatile u32 *)m = 0x44554850;                         /* 'PHUD' */
    VirtualProtect(m, 4, old, &old);
}
static void draw_pphud(void) {
    u8 t = *(volatile u8 *)(g_base + RVA_HUDTICK);
    if (t != g_hudLast) { g_hudLast = t; g_hudAge = 0; } else if (g_hudAge < 99) g_hudAge++;
    if (g_hudAge >= 10) return;
    u64 sc = rq(g_base + RVA_SCORE); if (!sc || !readable((void *)(sc + 0x50), 0x1c)) return;
    u32 pp = ru(sc + 0x50), lv = ru(sc + 0x68);
    char b[80], n1[32], n2[32];
    fmt_num(n1, pp);
    if (lv >= 50 || lv < 1) snprintf(b, sizeof b, "PP %s / MAX", n1);
    else { fmt_num(n2, ru(g_base + RVA_LVTABLE + 4ULL * lv)); snprintf(b, sizeof b, "PP %s / %s", n1, n2); }
    float s = g_H / 720.0f, px = 20 * s, pad = 8 * s;
    float x0 = 310 * s, y0 = 51 * s, y1 = y0 + 28 * s, x1 = x0 + text_w(b, px) + 2 * pad;
    rect(x0, y0, x1, y1, rgba(0, 0, 0, 150));
    frame_box(x0, y0, x1, y1, s < 1 ? 1 : s, rgba(255, 200, 60, 140));
    text(x0 + pad, y0 + (28 * s - px) / 2, b, px, rgba(255, 255, 255, 255));
}
static u8 g_lastTick; static int g_tickAge = 99;
static int rogue_lit(void) {               /* HILITE is stale once the menu stops running (tick stops) */
    u8 t = g_tio[3];
    if (t != g_lastTick) { g_lastTick = t; g_tickAge = 0; } else if (g_tickAge < 99) g_tickAge++;
    return g_tio[0] && g_tickAge < 10;
}
static void title_frame(int act, int anyHeld) {
    if (!g_tio) return;
    int lit = rogue_lit();
    if (g_tWait) { if (!anyHeld) { g_tWait = 0; g_tio[2] = 0; } return; }
    if (!g_title) {
        volatile u8 *click = (volatile u8 *)(g_base + RVA_TITLEIO + 5);    /* rogue.py: 1 = left click on the Rogue row (0x141d1affe) */
        int clicked = *click == 1;
        if (clicked) *click = 0;
        if ((lit && (act & A_BUY)) || (clicked && g_tickAge < 10)) { g_title = 1; g_tsel = 0; g_tio[2] = 1; g_lastRogue = 1; logf_("title: choice box (%s)", clicked ? "click" : "key"); }
        else { if (lit) draw_seed_line(); return; }
        act = 0;
    }
    g_tio[2] = 1;
    if (!lit && g_title == 1) { g_title = 0; g_tWait = 1; return; }      /* the menu moved on */
    if (g_title == 2) {
        if (act & A_CLOSE) { g_title = 1; return; }
        shop_keys(act); draw_shop(); return;
    }
    if (act & (A_UP | A_DOWN)) g_tsel ^= 1;
    if (act & A_CLOSE) { g_title = 0; g_tWait = 1; logf_("title: cancelled"); return; }
    if (act & A_BUY) {
        if (g_tsel == 0) { g_title = 2; g_tab = 0; g_msg[0] = 0; logf_("title: shop"); }
        else { g_title = 0; g_tio[2] = 0; g_tio[1] = 1; logf_("title: start"); return; }   /* BUSY 0 in the same frame, or the menu never reads GO */
    }
    draw_choice();
}

/* ------------------------------------------------------------------ each frame */
static void frame(void) {
    g_nv = 0;
    read_cmds();
    int anyHeld = 0, act = read_input(&anyHeld);
    const char *hcmd = NULL;
    if (g_icmd < g_ncmd) {
        const char *c = g_cmds[g_icmd++]; hcmd = c;
        logf_("cmd %s", c);
        if (!strcmp(c, "open")) act |= A_OPEN; else if (!strcmp(c, "close")) act |= A_CLOSE;
        else if (!strcmp(c, "up")) act |= A_UP; else if (!strcmp(c, "down")) act |= A_DOWN;
        else if (!strcmp(c, "left")) act |= A_LEFT; else if (!strcmp(c, "right")) act |= A_RIGHT;
        else if (!strcmp(c, "buy")) act |= A_BUY;
        else if (!strcmp(c, "give")) { if (g_start) give_weapon(g_start); }   /* test only */
        else if (!strcmp(c, "reload")) load_progress();
        else if (!strcmp(c, "hilite")) { if (g_tio) { g_tio[0] = 1; g_tio[3]++; } }
        else if (!strncmp(c, "bank=", 5)) { g_bank = _atoi64(c + 5); save_progress(); }
    }
    u64 main = rq(g_base + RVA_MAIN);
    u64 pl = main ? rq(main + OFF_PLAYER) : 0;
    int valid = pl && rq(pl) == g_base + RVA_PLAYERVT;
    int inf = main && (ru(main + OFF_MODE) & 4);
    int rogue = inf && *(volatile u8 *)(g_base + RVA_ROGUE);
    /* follow the save slot only while rogue.py's title mode menu is running (its tick moved in the last 10 frames): the slot is
       chosen on the title screen before a mode is picked, so a run (loads, end screen) keeps the slot it started with */
    if (!valid && !g_open && g_tio && g_tickAge < 10) {
        u64 so = rq(g_base + RVA_SLOTOBJ);
        int sl = (so && readable((void *)(so + 0x130), 4)) ? (int)ru(so + 0x130) : 0;
        if (sl >= 1 && sl <= 99 && sl != g_slot) {
            if (g_dirty) save_progress();
            g_slot = sl; load_progress();
            logf_("save slot %d: bank %lld, level %d", g_slot, g_bank, g_bestLevel);
        }
    }
    watch_run_end(rogue && valid);
    fill_titlebox();
    fill_seed();
    srp_frame(main, pl, valid && rogue);
    write_guard();
    if (inf && g_rogueOnly && !rogue) inf = 0;
    update_drain(inf, rogue);   /* after the rogueonly line (mode split 2026-12-13): plain Infinity keeps the game's own drain */
    track_pp(valid && (inf || g_anyMode));
    start_weapon(main, valid && inf);
    apply_power(inf && *(volatile u8 *)(g_base + RVA_ROGUE));
    if (g_dirty && GetTickCount64() - g_lastSave > 2000) save_progress();

    if (!g_open && hunt_frame(main, valid && inf, act, anyHeld, hcmd)) return;
    if (!g_open && pm_frame(main, valid && rogue, act, anyHeld)) return;
    if (!g_open && valid) draw_pphud();
    if (!valid) { if (g_open) shop_unpause(main); title_frame(act, anyHeld); return; }
    if (g_title || g_tWait) { g_title = 0; g_tWait = 0; if (g_tio) g_tio[2] = 0; }
    if (!(inf || g_anyMode)) { if (g_open) shop_unpause(main); return; }
    u32 others = ru(main + 0x203bc) | ru(main + 0x203c0) | ru(main + 0x203c4) | ru(main + 0x203c8) | ru(main + 0x203cc);
    if (!g_open) {
        int nb = g_nbox ? box_near(pl) : -1;
        if (nb >= 0 && !(others & 0x40)) {
            if (g_bTalk) {
                shop_open(main); g_box = nb; g_bsel[0] = g_bsel[1] = 0; g_msg[0] = 0;
                int cnt = 0, room = 0; u8 *inv = inv_list(&cnt, &room); int f = fit_from(nb, inv, cnt, 0);
                g_bcol = (f >= 0 || !g_bn[nb]) ? 1 : 0; if (f >= 0) g_bsel[1] = f;      /* Frank's side if he has something for it */
                logf_("box %d open, side %d", nb, g_bcol); draw_box(pl); return; }
            if (!(act & A_OPEN)) { draw_box_prompt(nb); return; }
        }
        if ((act & A_OPEN) && !(others & 0x40)) { shop_open(main); g_box = -1; }
        else return;
        act = 0;
    }
    if (g_box >= 0) {
        if (g_closing) { if (!anyHeld) { shop_unpause(main); g_box = -1; } else draw_box(pl); return; }
        if (act & (A_CLOSE | A_OPEN)) { g_closing = 1; if (!anyHeld) { shop_unpause(main); g_box = -1; } return; }
        box_keys(act); draw_box(pl); return;
    }
    if (g_closing) { if (!anyHeld) shop_unpause(main); else draw_shop(); return; }
    if (act & (A_CLOSE | A_OPEN)) { g_closing = 1; if (!anyHeld) shop_unpause(main); return; }
    shop_keys(act);
    draw_shop();
}

static void shop_keys(int act) {
    int ids[80]; int cnt = list_of(g_tab, ids, 80);
    if (act & A_LEFT) g_tab = (g_tab + 3) % 4;
    if (act & A_RIGHT) g_tab = (g_tab + 1) % 4;
    if (act & (A_LEFT | A_RIGHT)) { cnt = list_of(g_tab, ids, 80); g_msg[0] = 0; }
    if ((act & A_UP) && cnt) g_sel[g_tab] = (g_sel[g_tab] + cnt - 1) % cnt;
    if ((act & A_DOWN) && cnt) g_sel[g_tab] = (g_sel[g_tab] + 1) % cnt;
    if ((act & A_BUY) && cnt && g_sel[g_tab] < cnt) buy(ids[g_sel[g_tab]]);
}

static void draw(IDXGISwapChain *sc) {
    if (g_failed) return;
    if (!g_ready) {
        if (!init_d3d(sc)) { g_failed = 1; logf_("init failed: drawing turned off"); return; }
        g_ready = 1;
    }
    if (!g_rtv && !make_rtv(sc)) return;
    frame();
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
        if (g_picSrv) ID3D11DeviceContext_PSSetShaderResources(g_ctx, 1, 1, &g_picSrv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
        ID3D11DeviceContext_Draw(g_ctx, g_nv, 0);
    }
    ID3D11DeviceContext1_SwapDeviceContextState(g_ctx1, g_saved, NULL);
    if (g_saved) { ID3DDeviceContextState_Release(g_saved); g_saved = NULL; }
}

/* test helper: <game>\rogueshop_shot.req -> the next frame is saved as rogueshop_shot.bmp */
static void shot(IDXGISwapChain *sc) {
    static int n;
    if (++n % 15) return;
    char req[MAX_PATH], out[MAX_PATH];
    snprintf(req, sizeof req, "%s\\rogueshop_shot.req", g_dir);
    if (GetFileAttributesA(req) == INVALID_FILE_ATTRIBUTES || !g_dev) return;
    DeleteFileA(req);
    snprintf(out, sizeof out, "%s\\rogueshop_shot.bmp", g_dir);
    ID3D11Texture2D *bb = NULL, *st = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
    if (d.SampleDesc.Count != 1) { ID3D11Texture2D_Release(bb); return; }
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            FILE *f = fopen(out, "wb");
            if (f) {
                int w = d.Width, h = d.Height, bgr = (d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                int padb = (4 - (w * 3) % 4) % 4;
                unsigned int sz = 54 + (w * 3 + padb) * h;
                unsigned char hd[54] = {'B', 'M'};
                *(unsigned int *)(hd + 2) = sz; *(unsigned int *)(hd + 10) = 54; *(unsigned int *)(hd + 14) = 40;
                *(int *)(hd + 18) = w; *(int *)(hd + 22) = h; *(unsigned short *)(hd + 26) = 1; *(unsigned short *)(hd + 28) = 24;
                fwrite(hd, 1, 54, f);
                unsigned char *line = calloc(1, w * 3 + 4);
                for (int y = h - 1; y >= 0; y--) {
                    const unsigned char *src = (const unsigned char *)m.pData + (size_t)y * m.RowPitch;
                    for (int x = 0; x < w; x++) {
                        unsigned char r = src[x * 4], g = src[x * 4 + 1], b = src[x * 4 + 2];
                        if (bgr) { unsigned char t = r; r = b; b = t; }
                        line[x * 3] = b; line[x * 3 + 1] = g; line[x * 3 + 2] = r;
                    }
                    fwrite(line, 1, w * 3 + padb, f);
                }
                free(line); fclose(f);
                logf_("shot saved %dx%d", w, h);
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
    return o_resize(sc, n, w, h, f, fl);
}

/* ------------------------------------------------------------------ hook install
   The Scoop Clock add-on (loaded just before us) only hooks while the table entry is still dxgi's own, so when it is
   loaded we wait for its hook first and then hook on top of it (our Present calls its Present). */
static void *owner_of(void *p) { MEMORY_BASIC_INFORMATION m; return (p && VirtualQuery(p, &m, sizeof m)) ? m.AllocationBase : NULL; }
static DWORD WINAPI worker(LPVOID p) {
    (void)p;
    if (!load_font()) { logf_("font missing"); return 0; }
    HMODULE dxgi = NULL, sclk = GetModuleHandleA("scoopclock.dll");
    int waited = 0;
    for (int i = 0; i < 1200; i++) {             /* up to 10 minutes */
        Sleep(500);
        if (!dxgi) dxgi = GetModuleHandleA("dxgi.dll");
        if (!sclk) sclk = GetModuleHandleA("scoopclock.dll");
        u64 r = rq(g_base + RVA_SRENDER); if (!r) continue;
        u64 sc = rq(r + OFF_SWAP); if (!sc) continue;
        u64 vt = rq(sc); if (!vt) continue;
        void *own = owner_of((void *)rq(vt + 8 * 8));
        if (!dxgi || !own) continue;
        if (sclk && own != (void *)sclk && waited < 40) { waited++; continue; }   /* let the Scoop Clock hook first (20 s max) */
        if (!sclk && own != (void *)dxgi && waited < 10) { waited++; continue; }
        void **tab = (void **)vt; DWORD old;
        if (!VirtualProtect(&tab[8], 6 * sizeof(void *), PAGE_READWRITE, &old)) { logf_("protect failed"); return 0; }
        o_present = (PresentFn)tab[8]; o_resize = (ResizeFn)tab[13];
        tab[8] = (void *)hk_present; tab[13] = (void *)hk_resize;
        VirtualProtect(&tab[8], 6 * sizeof(void *), old, &old);
        logf_("hooked present after %d tries (%s)", i + 1, own == (void *)sclk ? "on top of the Scoop Clock" : own == (void *)dxgi ? "dxgi" : "other");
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
        char lp[MAX_PATH]; snprintf(lp, sizeof lp, "%s\\rogueshop.log", g_dir);
        g_log = fopen(lp, "w");
        logf_("loaded, exe base %llx", g_base);
        load_cfg();
        buy_sound_load();
        load_progress();
        hunt_load();
        fill_titlebox();
    fill_seed();
        titleio_init();
        pphud_init();
        hook_books();
        hook_drain_site(0x1a81f5, "A");
        hook_drain_site(0x27a1fa, "B");
        hook_equal_pp();
        HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
