/* Security Room props (Boss Hunt fix chat local_8e481f25, 2026-12-10): a real Freezer and a real gun rack stand in the
   Security Room, in Boss Hunt only. Included from rogueshop.c; srp_frame() is called once per Present.

   Models (features/srprops.py, data/srprops): cut from the game's own room models (Seon's freezer aisle s500/s500_3/s500_5,
   Huntin' Shack wall rifles s402) and converted with DR Model Swap. They are NEW files model\om\om0249\om0249 (freezer) and
   model\om\om024a\om024a (gun rack), added to arcromarea136.arc only, so they are loaded with the Security Room and nothing
   else in the game uses them. In other modes nothing creates them.

   How the object is made (all read from DeadRising.exe, md5 015aec72...):
     0x1401967f0  uOm121 create: allocates 0x13d0, base ctor 0x14018cc30, vtable 0x140ceb688, model om0121 (that model is in
                  arcromarea136.arc). uOm121 overrides only its destructor and its type method (vtable +0x20 returns its DTI);
                  every other method is the plain base object's (vt.py check of all 42 uOm classes), so it is a static model.
     0x14014d630  (obj, path): loads the rModel by path (0x14063bc60(sResource, DTI 0x141cf2fd0, path, 1)) and calls
                  vtable +0x70 (set model). Every uOm constructor uses it with its own fixed path.
     0x14063ea00 / 0x14063eb90  get / set rotation (float[4], [1] = turn around the up axis), as 0x14014d1a0 does.
     0x1406300b0  (sUnit [exe+0x1cf2620], line, obj): adds the object to the scene. Line 9 = the game's usual object line
                  (84 call sites) and the line DeadRisingEx's spawn_object uses.
     +0x40 / +0x1000  position (both written by 0x14014d1a0).
   NOT CONFIRMED (needs Nick's in-game look): that the objects show, that the game removes them when Frank leaves the area
   (sUnit line 9 is rebuilt on area load in the game's own code paths, not proven for these), that Present runs on the game
   thread (the frame-dip CPU sample above says the shop's Present time is on the game thread), collision (none expected:
   Frank can walk through them). */
#include <math.h>
#define SRP_NEW121   0x1967f0
#define SRP_SETMODEL 0x14d630
#define SRP_GETROT   0x63ea00
#define SRP_SETROT   0x63eb90
#define SRP_ADDUNIT  0x6300b0
#define SRP_LOADRES  0x63bc60
#define SRP_RELRES   0x631150
#define SRP_SUNIT    0x1cf2620
#define SRP_SRES     0x1cf27f8
#define SRP_DTIMODEL 0x1cf2fd0
#define SRP_VT121    0xceb688
#define SRP_AREA     0x120          /* Security Room area word (rogueshop.py SECURITY_ROOM) */
#define SRP_N        4

typedef u64 (*srp_new_t)(void);
typedef void (*srp_setmodel_t)(u64 obj, const char *path);
typedef void (*srp_rot_t)(u64 obj, float *v);
typedef char (*srp_add_t)(u64 sunit, u32 line, u64 obj);
typedef u64 (*srp_load_t)(u64 sres, u64 dti, const char *path, u32 flags);
typedef void (*srp_rel_t)(u64 res);

typedef struct { char path[64]; float x, y, z, yaw, hx, hz, h; } SrpDef;     /* yaw in degrees; hx/hz half footprint, h height */
static SrpDef g_srp[SRP_N];
static int g_nsrp = -1, g_srpDone, g_srpStable;
static u64 g_srpPl;

static void srp_load(void) {
    char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\rogueshop_props.cfg", g_dir);
    g_nsrp = 0;
    FILE *f = fopen(p, "r"); if (!f) { logf_("props: no rogueshop_props.cfg"); return; }
    char line[256];
    while (fgets(line, sizeof line, f) && g_nsrp < SRP_N) {        /* P|model path|x|y|z|yaw degrees */
        if (line[0] != 'P' || line[1] != '|') continue;
        SrpDef *d = &g_srp[g_nsrp]; char *s = line + 2, *e = strchr(s, '|');
        if (!e || e - s >= (int)sizeof d->path) continue;
        memcpy(d->path, s, e - s); d->path[e - s] = 0;
        d->hx = d->hz = d->h = 0;
        if (sscanf(e + 1, "%f|%f|%f|%f|%f|%f|%f", &d->x, &d->y, &d->z, &d->yaw, &d->hx, &d->hz, &d->h) >= 4) g_nsrp++;
    }
    fclose(f);
    logf_("props: %d in the cfg", g_nsrp);
}

static int srp_have(const char *path) {            /* is the model loaded (the Security Room arc is in)? */
    u64 sres = rq(g_base + SRP_SRES);
    if (!sres) return 0;
    u64 r = ((srp_load_t)(g_base + SRP_LOADRES))(sres, g_base + SRP_DTIMODEL, path, 1);
    if (!r) return 0;
    ((srp_rel_t)(g_base + SRP_RELRES))(r);
    return 1;
}

static void srp_spawn(const SrpDef *d, const float *ppos) {
    u64 sunit = rq(g_base + SRP_SUNIT);
    if (!sunit) { logf_("props: no sUnit"); return; }
    if (!srp_have(d->path)) { logf_("props: %s is not loaded, left out", d->path); return; }
    u64 o = ((srp_new_t)(g_base + SRP_NEW121))();
    if (!o || rq(o) != g_base + SRP_VT121) { logf_("props: create failed (%llx)", o); return; }
    ((srp_setmodel_t)(g_base + SRP_SETMODEL))(o, d->path);
    float pos[4] = { d->x, d->y, d->z, ppos[3] };
    memcpy((void *)(o + 0x40), pos, 16);
    memcpy((void *)(o + 0x1000), pos, 16);
    float rot[4]; memset(rot, 0, sizeof rot);
    ((srp_rot_t)(g_base + SRP_GETROT))(o, rot);
    rot[1] = d->yaw * 3.14159265f / 180.0f;
    ((srp_rot_t)(g_base + SRP_SETROT))(o, rot);
    char ok = ((srp_add_t)(g_base + SRP_ADDUNIT))(sunit, 9, o);
    logf_("props: %s at %.0f %.0f %.0f turn %.0f -> obj %llx, added %d", d->path, d->x, d->y, d->z, d->yaw, o, ok);
}

/* Solid props (Nick 2026-12-10: "it also has no collision you just walk right through it"). The room's own collision is
   in scroll\stage1\s136\atari136 (SBC1, not documented anywhere); until that can be edited, Frank is pushed back out of
   each prop's footprint every frame (only Frank: zombies and survivors still pass through). Frank's position = player +0x40.
   NOT CONFIRMED that the game keeps a position written there (it may snap back for a frame). */
#define SRP_FRANK_R 35.0f
static void srp_push(u64 pl) {
    float p[3]; if (!rd(pl + 0x40, p, 12)) return;
    for (int i = 0; i < g_nsrp; i++) {
        const SrpDef *d = &g_srp[i];
        if (d->hx <= 0 || d->hz <= 0 || p[1] < d->y - 100 || p[1] > d->y + d->h) continue;
        float a = d->yaw * 3.14159265f / 180.0f, c = cosf(a), sn = sinf(a), dx = p[0] - d->x, dz = p[2] - d->z;
        float lx = dx * c - dz * sn, lz = dx * sn + dz * c;              /* into the prop's own axes (local +z -> sin,0,cos) */
        float ex = d->hx + SRP_FRANK_R, ez = d->hz + SRP_FRANK_R, ox = ex - fabsf(lx), oz = ez - fabsf(lz);
        if (ox <= 0 || oz <= 0) continue;                                 /* not touching */
        if (ox < oz) lx = lx < 0 ? -ex : ex; else lz = lz < 0 ? -ez : ez;  /* out by the shortest way */
        p[0] = d->x + lx * c + lz * sn; p[2] = d->z - lx * sn + lz * c;
        *(float *)(pl + 0x40) = p[0]; *(float *)(pl + 0x48) = p[2];
    }
}

/* ok = Boss Hunt run with Frank in control. Once per Security Room visit, after the area has been steady for 30 frames. */
static void srp_frame(u64 main, u64 pl, int ok) {
    if (g_nsrp < 0) srp_load();
    u64 ap = ok ? rq(g_base + RVA_AREA) : 0;
    u32 area = ap ? (ru(ap + 0x40) & 0xffff) : 0;
    if (!ok || area != SRP_AREA || pl != g_srpPl) {               /* left, loading, or a new Frank: next visit spawns again */
        g_srpDone = 0; g_srpStable = 0; g_srpPl = pl;
        return;
    }
    if (g_srpDone) { if (!(ru(main + OFF_MASK) & 0x40)) srp_push(pl); return; }
    if (!g_nsrp || ++g_srpStable < 30) return;
    if (ru(main + OFF_MASK) & 0x40) return;                         /* not while the pause menu / game over is up */
    float ppos[4]; if (!rd(pl + 0x40, ppos, 16)) return;
    g_srpDone = 1;
    for (int i = 0; i < g_nsrp; i++) srp_spawn(&g_srp[i], ppos);
}
