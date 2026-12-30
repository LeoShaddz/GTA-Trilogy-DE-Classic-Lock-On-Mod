// ClassicLockOnVC.asi - GTA Vice City: The Definitive Edition (ViceCity.exe 1.0.112.6680)
//
// Brings the San Andreas (classic PC) targeting markers to Vice City:
//  - lock-on: three rotating health-coloured triangles on the target,
//    with the short closing animation when the aim button is released;
//  - free aim: the health triangle above the pedestrian under the crosshair.
// Vice City has no leftover marker code, so everything is computed and drawn here.
// The plugin takes the place of the game's call to its crosshair routine.
#include <windows.h>
#include <stdint.h>

static float sinf_(float a) { float r; __asm__("fsin" : "=t"(r) : "0"(a)); return r; }
static float cosf_(float a) { float r; __asm__("fcos" : "=t"(r) : "0"(a)); return r; }
static float sqrt_(float a) { float r; __asm__("fsqrt" : "=t"(r) : "0"(a)); return r; }

// RVAs, valid for 1.0.112.6680 only (the functions are checked before patching)
enum : uint32_t {
    RVA_XHAIR_CALL = 0x10A5C65,  // call CHud::DrawCrossHairs, once per frame
    RVA_XHAIR      = 0x116CC00,
    RVA_PROJECT    = 0x117F7A0,  // world -> screen
    RVA_LOS        = 0x10DC220,  // CWorld::GetIsLineOfSightClear
    RVA_SUBMIT     = 0x0ACA5D0,  // draws the 4 vertices of an im2d primitive
    RVA_SCREEN_W   = 0x0BF9040,
    RVA_SCREEN_H   = 0x0BF90B0,
    RVA_RASTER     = 0x54588B0,  // current im2d raster
    RVA_PLAYERS    = 0x5247A90,  // CPlayerInfo, stride 0x1A8, first field = ped
    RVA_PLAYER_IDX = 0x508749B,
    RVA_PED_POOL   = 0x545DE38,  // { entries, flags, size }
    RVA_ACTIVE_CAM = 0x4E2A274,
    RVA_CAM_MODE   = 0x4E2A3B6,  // + active * 0x158
    RVA_CAM_FRONT  = 0x4E2A484,
    RVA_CAM_SOURCE = 0x4E2A490,
    CAM_STRIDE     = 0x158,
    RVA_NO_HUD_A   = 0x545894C,  // the two tests DrawCrossHairs makes first
    RVA_NO_HUD_B   = 0x545DB98,
};
// CPed
enum : uint32_t {
    PED_SIZE = 0xB78, PED_POS = 0x38, PED_STATE = 0x394, PED_HEALTH = 0x4E4,
    PED_WEAPONS = 0x5E8, PED_SLOT = 0x734, PED_TARGET = 0x738,
    STATE_DRIVING = 0x32, STATE_DIE = 0x36, STATE_DEAD = 0x37,
};

struct Vertex { float x, y, z, rhw; uint8_t r, g, b, a; float u, v; };

typedef bool (*ProjectFn)(const float* world, float* screen, float* w, float* h, int);
typedef bool (*LosFn)(const float* from, const float* to, bool buildings, bool vehicles,
                      bool peds, bool objects, bool dummies, bool seeThrough, bool someObjects);
typedef void (*SubmitFn)(void*, const Vertex*, int primitive);    // 4 = one quad
typedef int (*DimFn)();
typedef void (*VoidFn)();

static uint8_t* g_base;
static float    g_userScale;                 // 0 = automatic
static bool     g_hideDefinitive = true, g_freeAim = true, g_log;
static HMODULE  g_self;
static float    g_scrW, g_scrH;
static DWORD    g_triangleDelay = 5000;      // ms without the free aim triangle after a lock-on
static DWORD    g_blockUntil;                // 0 = triangle allowed

// ---------------------------------------------------------------- game data
// index in the ped pool, or -1 when the pointer is not a live ped
static int PedIndex(const uint8_t* ped)
{
    const uint8_t* pool = *(const uint8_t* const*)(g_base + RVA_PED_POOL);
    if (!ped || !pool) return -1;
    const uint8_t* entries = *(const uint8_t* const*)pool;
    const uint8_t* flags = *(const uint8_t* const*)(pool + 8);
    int size = *(const int*)(pool + 0x10);
    if (ped < entries) return -1;
    uint64_t off = (uint64_t)(ped - entries);
    if (off % PED_SIZE || off / PED_SIZE >= (uint64_t)size) return -1;
    int i = (int)(off / PED_SIZE);
    return (flags[i] & 0x80) ? -1 : i;
}
static uint8_t PedFlag(int i)
{
    const uint8_t* pool = *(const uint8_t* const*)(g_base + RVA_PED_POOL);
    return (*(const uint8_t* const*)(pool + 8))[i];
}
static const float* Pos(const uint8_t* ped) { return (const float*)(ped + PED_POS); }
static float HealthRatio(const uint8_t* ped)
{
    float r = *(const float*)(ped + PED_HEALTH) / 100.0f;
    if (!(r > 0.0f)) return 0.0f;
    return r > 1.0f ? 1.0f : r;
}
// same colour the San Andreas marker uses: green when healthy, red when hurt, black when dead
static void HealthColour(const uint8_t* ped, uint8_t& red, uint8_t& green)
{
    float r = HealthRatio(ped);
    red = r > 0.0f ? (uint8_t)((1.0f - r) * 255.0f) : 0;
    green = (uint8_t)(r * 255.0f);
}
static float Dist(const float* a, const float* b)
{
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrt_(x * x + y * y + z * z);
}

static int Weapon(const uint8_t* ped)
{
    int slot = *(const int8_t*)(ped + PED_SLOT);
    if (slot < 0 || slot > 9) return 0;
    return *(const int*)(ped + PED_WEAPONS + slot * 0x20);
}
static int CamIndex() { int i = g_base[RVA_ACTIVE_CAM]; return i < 3 ? i : 0; }
static int CamMode() { return *(const int16_t*)(g_base + RVA_CAM_MODE + CamIndex() * CAM_STRIDE); }

// The same camera modes for which the game itself shows a crosshair.
// Returns 0 = not aiming, 1 = crosshair at the screen centre, 2 = over-the-shoulder spot.
static int Aiming(const uint8_t* player)
{
    bool gun = Weapon(player) >= 17;                   // Colt 45 and up
    switch (CamMode()) {
        case 0x07: case 0x08: case 0x22: case 0x2D:    // sniper, rocket, M16 first person
            return 1;
        case 0x27: case 0x28: case 0x2A:               // aiming while able to walk
            return 2;
        case 0x0B: case 0x29:
            return gun ? 2 : 0;
    }
    return 0;
}

// ---------------------------------------------------------------- drawing
static bool Project(const float* world, float* screen)
{
    float w, h;
    return ((ProjectFn)(g_base + RVA_PROJECT))(world, screen, &w, &h, 1);
}

// p[0..2] = x,y pairs; alpha0 is used for the first corner, alpha for the other two
static void Triangle(const float (*p)[2], uint8_t r, uint8_t g, uint8_t b,
                     uint8_t alpha0, uint8_t alpha)
{
    int a = 1, c = 2;
    if ((p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) -
        (p[1][1] - p[0][1]) * (p[2][0] - p[0][0]) < 0.0f) { a = 2; c = 1; }
    const int order[4] = { 0, a, c, c };
    Vertex v[4];
    for (int i = 0; i < 4; ++i) {
        v[i].x = p[order[i]][0]; v[i].y = p[order[i]][1];
        v[i].z = 0.0f; v[i].rhw = 1.0f; v[i].u = 0.0f; v[i].v = 0.0f;
        v[i].r = r; v[i].g = g; v[i].b = b;
        v[i].a = order[i] == 0 ? alpha0 : alpha;
    }
    void** raster = (void**)(g_base + RVA_RASTER);
    void* old = *raster;
    *raster = nullptr;
    ((SubmitFn)(g_base + RVA_SUBMIT))(nullptr, v, 4);
    *raster = old;
}

// ---------------------------------------------------------------- lock-on marker
// Same numbers as CWeaponEffects in San Andreas.
struct Marker {
    bool  active;
    const uint8_t* ped;
    uint8_t flag;          // pool generation, to notice a reused slot
    float size, angle, pulse;
    DWORD releaseUntil;    // 0 = still locked
    int   lostFrames;
    uint8_t red, green;
    float pos[3];
};
static Marker g_marker;

static float SpreadFor(int weapon)
{
    if (weapon < 17) return 0.0f;                       // melee: tight triangles
    if (weapon >= 19 && weapon <= 21) return 0.6f;      // shotguns
    if (weapon >= 22 && weapon <= 25) return 0.35f;     // sub-machine guns
    return 0.22f;
}

static void DrawLockOn(int weapon)
{
    Marker& m = g_marker;
    float screen[3];
    if (!Project(m.pos, screen)) return;
    if (screen[0] < 0.0f || screen[0] > g_scrW || screen[1] < 0.0f || screen[1] > g_scrH) return;

    float size = m.size;
    if (size > 1.2f) size = 1.2f;
    if (size < 0.3f) size = 0.3f;
    if (m.releaseUntil) { size *= 0.9f; m.pulse = 2.0f; m.angle += 0.75f; } // 2, not cumulative
    else m.angle += 0.05f;
    if (m.angle > 6.283f) m.angle = 0.0f;
    m.size = size;

    float rIn = size * 5.0f, rOut = size * 25.0f;
    float spread = SpreadFor(weapon);
    if (spread > 0.0f) { rIn = spread * 30.0f; rOut = size * 20.0f + rIn; }

    float scale = g_userScale > 0.0f ? g_userScale : g_scrH / 720.0f;
    rIn  = (rIn  + m.pulse) * scale;
    rOut = (rOut + m.pulse) * scale;

    const float deg = 0.0174532924f, cx = screen[0], cy = screen[1];
    for (int i = 0; i < 3; ++i) {
        float a = i * 120.0f * deg + m.angle;
        float p[3][2];
        p[0][0] = cx - sinf_(a) * rIn;               p[0][1] = cy - cosf_(a) * rIn;
        p[1][0] = cx - sinf_(a + 15.0f * deg) * rOut; p[1][1] = cy - cosf_(a + 15.0f * deg) * rOut;
        p[2][0] = cx - sinf_(a - 15.0f * deg) * rOut; p[2][1] = cy - cosf_(a - 15.0f * deg) * rOut;
        Triangle(p, 0, 0, 0, 255, 255);                        // black outline
        float mx = (p[0][0] + p[1][0] + p[2][0]) / 3.0f;
        float my = (p[0][1] + p[1][1] + p[2][1]) / 3.0f;
        for (int k = 0; k < 3; ++k) {
            p[k][0] = mx + (p[k][0] - mx) * 0.75f;
            p[k][1] = my + (p[k][1] - my) * 0.75f;
        }
        Triangle(p, m.red, m.green, 0, 255, 255);              // health colour
    }
}

static void UpdateMarkerTarget(const uint8_t* player, const uint8_t* ped)
{
    Marker& m = g_marker;
    const float* p = Pos(ped);
    m.pos[0] = p[0]; m.pos[1] = p[1]; m.pos[2] = p[2] + 0.3f;      // chest
    HealthColour(ped, m.red, m.green);
    if (!m.releaseUntil) m.size = 1.0f - Dist(Pos(player), p) * 0.02f;
}

// ---------------------------------------------------------------- new aim press
// The camera can go back to an aiming mode for some seconds after the button is released,
// so the triangle is held back after a lock-on. A new press of an aim button (right mouse,
// LT or RB) ends that wait early.
struct PadState { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
typedef DWORD (WINAPI *PadFn)(DWORD, PadState*);

static bool AimButtonPressed()      // true only on the frame the button goes down
{
    static PadFn pad;
    static bool loaded, before;
    if (!loaded) {
        loaded = true;
        HMODULE x = LoadLibraryA("xinput1_3.dll");
        if (!x) x = LoadLibraryA("xinput1_4.dll");
        if (x) pad = (PadFn)GetProcAddress(x, "XInputGetState");
    }
    bool down = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    static PadState s;
    if (pad && pad(0, &s) == 0 && (s.lt > 60 || (s.buttons & 0x0200))) down = true;
    bool pressed = down && !before;
    before = down;
    return pressed;
}

// returns true while the player has a locked target
static bool LockOn(const uint8_t* player, int aiming)
{
    Marker& m = g_marker;
    const uint8_t* target = *(const uint8_t* const*)(player + PED_TARGET);
    int i = PedIndex(target);
    if (i >= 0 && target != player) {
        if (!m.active || m.ped != target || m.releaseUntil) { m.angle = 0.0f; m.pulse = 0.0f; }
        m.active = true; m.ped = target; m.flag = PedFlag(i);
        m.releaseUntil = 0; m.lostFrames = 0; m.pulse = 0.0f;
        g_blockUntil = 0;
        UpdateMarkerTarget(player, target);
        DrawLockOn(Weapon(player));
        return true;
    }
    if (!m.active) return false;

    int j = PedIndex(m.ped);
    if (j < 0 || PedFlag(j) != m.flag) { m.active = false; return false; }
    DWORD now = GetTickCount();
    if (!m.releaseUntil) {
        if (aiming) {
            // Lock dropped but still aiming (right stick in aim assist): no marker and no
            // closing animation later. A few frames are allowed for the camera to follow
            // a button release.
            if (++m.lostFrames > 4) m.active = false;
            return false;
        }
        m.releaseUntil = now + 400;
        g_blockUntil = now + g_triangleDelay;
        if (!g_blockUntil) g_blockUntil = 1;
        if (!m.releaseUntil) m.releaseUntil = 1;
    }
    if ((int32_t)(now - m.releaseUntil) >= 0) { m.active = false; return false; }
    UpdateMarkerTarget(player, m.ped);
    DrawLockOn(Weapon(player));
    return false;
}

// ---------------------------------------------------------------- free aim triangle
static float SegmentDistance(float px, float py, const float* a, const float* b)
{
    float dx = b[0] - a[0], dy = b[1] - a[1];
    float len = dx * dx + dy * dy;
    float t = len > 0.0001f ? ((px - a[0]) * dx + (py - a[1]) * dy) / len : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float x = a[0] + dx * t - px, y = a[1] + dy * t - py;
    return sqrt_(x * x + y * y);
}

// the nearest visible pedestrian under the crosshair
static const uint8_t* PedUnderCrosshair(const uint8_t* player, int aiming)
{
    const uint8_t* pool = *(const uint8_t* const*)(g_base + RVA_PED_POOL);
    if (!pool) return nullptr;
    const uint8_t* entries = *(const uint8_t* const*)pool;
    const uint8_t* flags = *(const uint8_t* const*)(pool + 8);
    int size = *(const int*)(pool + 0x10);
    const float* eye = (const float*)(g_base + RVA_CAM_SOURCE + CamIndex() * CAM_STRIDE);
    float cx = g_scrW * (aiming == 2 ? 0.53f : 0.5f);
    float cy = g_scrH * (aiming == 2 ? 0.4f : 0.5f);
    float minRadius = 6.0f * g_scrH / 720.0f;

    const uint8_t* best = nullptr;
    float bestDist = 70.0f;
    for (int i = 0; i < size; ++i) {
        if (flags[i] & 0x80) continue;
        const uint8_t* ped = entries + (size_t)i * PED_SIZE;
        if (ped == player) continue;
        uint32_t state = *(const uint32_t*)(ped + PED_STATE);
        if (state == STATE_DIE || state == STATE_DEAD || state == STATE_DRIVING) continue;
        if (!(*(const float*)(ped + PED_HEALTH) > 0.0f)) continue;
        const float* p = Pos(ped);
        float d = Dist(Pos(player), p);
        if (!(d < bestDist)) continue;

        float feet[3] = { p[0], p[1], p[2] - 0.9f }, head[3] = { p[0], p[1], p[2] + 0.75f };
        float sf[3], sh[3];
        if (!Project(feet, sf) || !Project(head, sh)) continue;
        float dx = sh[0] - sf[0], dy = sh[1] - sf[1];
        float radius = sqrt_(dx * dx + dy * dy) * 0.2f;
        if (radius < minRadius) radius = minRadius;
        if (SegmentDistance(cx, cy, sf, sh) > radius) continue;

        LosFn clear = (LosFn)(g_base + RVA_LOS);
        if (!clear(eye, p, true, true, false, true, false, true, false) &&
            !clear(eye, head, true, true, false, true, false, true, false))
            continue;                                            // behind a wall
        best = ped;
        bestDist = d;
    }
    return best;
}

static void DrawFreeAimTriangle(const uint8_t* player, const uint8_t* target)
{
    const float* him = Pos(target);
    float size = Dist(Pos(player), him) - 10.0f;
    if (size < 0.0f) size = 0.0f;
    size *= 0.02f;
    if (size > 1.0f) size = 1.0f;
    size = size * 0.825f + 0.175f;

    uint8_t red, green;
    HealthColour(target, red, green);

    const float* front = (const float*)(g_base + RVA_CAM_FRONT + CamIndex() * CAM_STRIDE);
    const float* eye = (const float*)(g_base + RVA_CAM_SOURCE + CamIndex() * CAM_STRIDE);
    float len = sqrt_(front[0] * front[0] + front[1] * front[1]);
    float rx = len > 0.0001f ? front[1] / len * size : size;
    float ry = len > 0.0001f ? -front[0] / len * size : 0.0f;

    // apex above, base just over the head (San Andreas inverts it only for gang members
    // who can be recruited, which Vice City does not have)
    float world[3][3] = {
        { him[0], him[1], him[2] + 1.0f + size },
        { him[0] - rx, him[1] - ry, him[2] + 1.0f },
        { him[0] + rx, him[1] + ry, him[2] + 1.0f },
    };

    float screen[3][2];
    for (int i = 0; i < 3; ++i) {
        float vx = eye[0] - world[i][0], vy = eye[1] - world[i][1], vz = eye[2] - world[i][2];
        float d = sqrt_(vx * vx + vy * vy + vz * vz);
        if (d > 0.0f) { world[i][0] += vx / d; world[i][1] += vy / d; world[i][2] += vz / d; }
        float s[3];
        if (!Project(world[i], s)) return;
        screen[i][0] = s[0]; screen[i][1] = s[1];
    }
    Triangle(screen, red, green, 0, 255, 0);              // solid tip fading to the base
}

// ---------------------------------------------------------------- once per frame
static void Log(const char* msg)
{
    if (!g_log) return;
    static bool started;
    static int lines;
    if (lines > 3000) return;
    ++lines;
    char path[MAX_PATH]; DWORD n = GetModuleFileNameA(g_self, path, MAX_PATH);
    if (n < 4) return;
    lstrcpyA(path + n - 3, "log");
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, 0,
                           started ? OPEN_ALWAYS : CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return;
    started = true;
    SetFilePointer(f, 0, 0, FILE_END);
    DWORD w; WriteFile(f, msg, lstrlenA(msg), &w, 0); CloseHandle(f);
}

static void LogState(int mode, int weapon, bool locked, bool underCrosshair)
{
    static int last = -1;
    int key = (mode << 16) | (weapon << 4) | (locked ? 2 : 0) | (underCrosshair ? 1 : 0);
    if (key == last) return;
    last = key;
    char line[128];
    wsprintfA(line, "camera=%d weapon=%d locked=%d pedUnderCrosshair=%d\r\n",
              mode, weapon, (int)locked, (int)underCrosshair);
    Log(line);
}

extern "C" void CrossHairs()
{
    const uint8_t* player = *(const uint8_t* const*)(g_base + RVA_PLAYERS +
                                                     g_base[RVA_PLAYER_IDX] * 0x1A8);
    bool hud = !g_base[RVA_NO_HUD_A] && g_base[RVA_NO_HUD_B] != 1;
    if (!hud || PedIndex(player) < 0) {
        g_marker.active = false;
        ((VoidFn)(g_base + RVA_XHAIR))();
        return;
    }

    int aiming = Aiming(player);
    bool locked = *(const uint8_t* const*)(player + PED_TARGET) != nullptr &&
                  PedIndex(*(const uint8_t* const*)(player + PED_TARGET)) >= 0;

    // the sniper / rocket sights stay as they are
    // Only the crosshair is hidden: the game routine also prints other HUD text, so it is
    // still called, with the camera mode looking like "not aiming" for that one call.
    if (locked && g_hideDefinitive && aiming != 1) {
        int16_t* mode = (int16_t*)(g_base + RVA_CAM_MODE + CamIndex() * CAM_STRIDE);
        int16_t saved = *mode;
        *mode = 4;
        ((VoidFn)(g_base + RVA_XHAIR))();
        *mode = saved;
    } else {
        ((VoidFn)(g_base + RVA_XHAIR))();
    }

    g_scrW = (float)((DimFn)(g_base + RVA_SCREEN_W))();
    g_scrH = (float)((DimFn)(g_base + RVA_SCREEN_H))();

    bool newPress = AimButtonPressed();
    LockOn(player, aiming);
    if (g_blockUntil && !g_marker.active &&
        (newPress || (int32_t)(GetTickCount() - g_blockUntil) >= 0))
        g_blockUntil = 0;

    const uint8_t* under = nullptr;
    if (g_freeAim && !locked && !g_marker.active && !g_blockUntil && aiming &&
        *(const uint32_t*)(player + PED_STATE) != STATE_DRIVING) {
        under = PedUnderCrosshair(player, aiming);
        if (under) DrawFreeAimTriangle(player, under);
    }
    if (g_log) LogState(CamMode(), Weapon(player), locked, under != nullptr);
}

// ---------------------------------------------------------------- patching
static uint8_t* AllocNear(uint8_t* target)
{
    SYSTEM_INFO si; GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t t = (uintptr_t)target & ~(gran - 1);
    for (uintptr_t d = gran; d < 0x70000000; d += gran) {
        void* p = VirtualAlloc((void*)(t - d), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
        p = VirtualAlloc((void*)(t + d), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
    }
    return nullptr;
}

static bool Same(const uint8_t* a, const char* b, int n)
{
    for (int i = 0; i < n; ++i) if (a[i] != (uint8_t)b[i]) return false;
    return true;
}

static void Install(HMODULE self)
{
    g_self = self;
    char ini[MAX_PATH]; DWORD n = GetModuleFileNameA(self, ini, MAX_PATH);
    if (n < 4) return;
    lstrcpyA(ini + n - 3, "ini");
    g_log = GetPrivateProfileIntA("ClassicLockOn", "Log", 0, ini) != 0;
    if (!GetPrivateProfileIntA("ClassicLockOn", "Enabled", 1, ini)) {
        Log("Disabled in the ini.\r\n");
        return;
    }
    int percent = GetPrivateProfileIntA("ClassicLockOn", "ScalePercent", 0, ini);
    g_userScale = percent > 0 ? percent / 100.0f : 0.0f;
    g_hideDefinitive = GetPrivateProfileIntA("ClassicLockOn", "HideDefinitiveMarker", 1, ini) != 0;
    g_freeAim = GetPrivateProfileIntA("ClassicLockOn", "FreeAimTriangle", 1, ini) != 0;
    g_triangleDelay = GetPrivateProfileIntA("ClassicLockOn", "TriangleDelayAfterLockMs", 5000, ini);

    g_base = (uint8_t*)GetModuleHandleA(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    uint8_t* call = g_base + RVA_XHAIR_CALL;

    if (nt->OptionalHeader.SizeOfImage <= RVA_NO_HUD_B ||
        call[0] != 0xE8 ||
        *(int32_t*)(call + 1) != (int32_t)(RVA_XHAIR - (RVA_XHAIR_CALL + 5)) ||
        !Same(g_base + RVA_XHAIR, "\x40\x55\x48\x8D\xAC\x24\x50\xFE", 8) ||
        !Same(g_base + RVA_PROJECT, "\x48\x8B\xC4\x48\x89\x58\x08\x48\x89\x68\x10", 11) ||
        !Same(g_base + RVA_LOS, "\x48\x8B\xC4\x48\x89\x58\x10\x44\x88\x40\x18", 11) ||
        !Same(g_base + RVA_SUBMIT, "\x48\x89\x5C\x24\x08\x55\x48\x8D", 8) ||
        !Same(g_base + RVA_SCREEN_W, "\x40\x53\x48\x83\xEC\x30", 6) ||
        !Same(g_base + RVA_SCREEN_H, "\x40\x53\x48\x83\xEC\x20", 6)) {
        Log("Unsupported ViceCity.exe (expected 1.0.112.6680). Nothing was changed.\r\n");
        return;
    }

    uint8_t* stub = AllocNear(call);
    DWORD old;
    if (!stub || !VirtualProtect(call, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Log("Could not patch the game (memory allocation or protection failed).\r\n");
        return;
    }
    // jmp [rip+0] ; address
    stub[0] = 0xFF; stub[1] = 0x25; stub[2] = stub[3] = stub[4] = stub[5] = 0;
    *(uint64_t*)(stub + 6) = (uint64_t)&CrossHairs;
    *(int32_t*)(call + 1) = (int32_t)(stub - (call + 5));
    VirtualProtect(call, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    Log("ClassicLockOnVC 1.4 installed.\r\n");
}

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); Install(h); }
    return TRUE;
}
