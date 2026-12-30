// ClassicLockOn.asi - GTA San Andreas: The Definitive Edition (SanAndreas.exe 1.0.112.6680)
//
// The Definitive Edition still computes the classic lock-on marker inside
// CWeaponEffects::Render (health colour, size, rotation, release animation),
// but no longer draws the three triangles when the target is on screen.
// This plugin hooks that spot and draws them with the game's own 2D triangle routine.
#include <windows.h>
#include <stdint.h>

// no C runtime: use the x87 instructions directly
static float sinf_(float a) { float r; __asm__("fsin" : "=t"(r) : "0"(a)); return r; }
static float cosf_(float a) { float r; __asm__("fcos" : "=t"(r) : "0"(a)); return r; }

// RVAs, valid for 1.0.112.6680 only (checked byte by byte before patching)
enum : uint32_t {
    RVA_HOOK        = 0x13FA078, // test ecx,ecx / jne ... in the on-screen branch
    RVA_HOOK_ZF     = 0x13FA080, // fall through (ecx == 0)
    RVA_HOOK_NZ     = 0x13FA401, // jne target
    RVA_TRIANGLE    = 0x12859A0, // 2D untextured triangle
    RVA_RADIUS      = 0x1252390, // CPlayerPed::GetWeaponRadiusOnScreen
    RVA_RASTER      = 0x5725698, // current im2d raster
    RVA_SCREEN_H    = 0x531B21C,
    RVA_PULSE       = 0x572C130, // per-marker radius offset, float[2]
    // CHud::DrawCrossHairs: the Definitive Edition tints its own crosshair on the target
    RVA_XHAIR       = 0x11B26B9, // cmp [rdi+0xA18],r15 / je
    RVA_XHAIR_TGT   = 0x11B26C2, // player has a target
    RVA_XHAIR_NOTGT = 0x11B26E8, // no target
    RVA_XHAIR_SKIP  = 0x11B38AC, // the routine's own "no crosshair" path
    RVA_MARKER      = 0x5685090, // marker 0: +0 active, +0x28 type (0 = triangles)
    // free aim triangle
    RVA_FX_CALL     = 0x1151C18, // call CWeaponEffects::Render, once per frame
    RVA_FX_RENDER   = 0x13F9AD0,
    RVA_PROJECT     = 0x1284C60, // world -> screen
    RVA_SUBMIT      = 0x0ADFCF0, // draws the 4 vertices of an im2d primitive
    RVA_VERTICES    = 0x570D4D0, // vertex buffer used by the 2D triangle routine
    RVA_PLAYER_PED  = 0x53EB720,
    RVA_CAMERA      = 0x53E23D0,
    RVA_ACTIVE_CAM  = 0x53E242B,
    // the game's own "is the player aiming?" test
    RVA_PAD         = 0x53E8810,
    RVA_GET_TARGET  = 0x115BF80, // CPad::GetTarget (aim button held)
    RVA_MOUSE_AIM   = 0x115C500, // same, keyboard and mouse
    RVA_INPUT_TABLE = 0x5726100,
    RVA_INPUT_INDEX = 0x5726120,
};

typedef void (*TriangleFn)(float, float, float, float, float, float, float,
                           uint8_t, uint8_t, uint8_t);
typedef float (*RadiusFn)(void* ped);

static uint8_t* g_base;
static float    g_userScale; // 0 = automatic
static bool     g_log;

typedef bool (*ProjectFn)(const float* world, float* screen, float* w, float* h, int, int);
typedef void (*SubmitFn)(void*, void* vertices);
typedef void (*VoidFn)();

static float sqrt_(float a) { float r; __asm__("fsqrt" : "=t"(r) : "0"(a)); return r; }

extern "C" void DrawMarker(const uint8_t* entry, uint64_t indexBytes,
                           const float* screen, void* const* playerSlot)
{
    // The game stops updating the marker when the target is released (e.g. the right
    // stick breaks the aim assist) but leaves it active, frozen in mid air.
    // Draw only while this player still has a target, or during the release animation.
    const uint8_t* owner = (const uint8_t*)*playerSlot;
    uint32_t timeout = *(const uint32_t*)(entry + 4);
    bool releasing = timeout != 0 && timeout != 0xFFFFFFFFu;
    if (!releasing && (!owner || !*(void* const*)(owner + 0xA18))) {
        // Also switch the marker off. Releasing the aim button later starts the game's
        // 400 ms closing animation even though the lock is long gone, which would
        // flash the marker again. A new lock turns it back on.
        *(uint8_t*)entry = 0;
        return;
    }

    const float cx = screen[0], cy = screen[1];
    float size  = *(const float*)(entry + 0x18);
    float angle = *(const float*)(entry + 0x1C);
    float pulse = *(const float*)(g_base + RVA_PULSE + indexBytes);

    float rIn  = size * 5.0f;
    float rOut = size * 25.0f;
    void* ped = *playerSlot;
    if (ped) {
        float spread = ((RadiusFn)(g_base + RVA_RADIUS))(ped);
        if (spread > 0.0f) {
            rIn  = spread * 30.0f;
            rOut = size * 20.0f + rIn;
        }
    }

    float scale = g_userScale;
    if (scale <= 0.0f) {
        int h = *(const int*)(g_base + RVA_SCREEN_H);
        scale = h > 0 ? h / 720.0f : 1.0f;
    }
    rIn  = (rIn  + pulse) * scale;
    rOut = (rOut + pulse) * scale;

    TriangleFn tri = (TriangleFn)(g_base + RVA_TRIANGLE);
    *(void**)(g_base + RVA_RASTER) = nullptr;

    const float deg = 0.0174532924f;
    for (int i = 0; i < 3; ++i) {
        float a = i * 120.0f * deg + angle;
        float x[3], y[3];
        x[0] = cx - sinf_(a) * rIn;               y[0] = cy - cosf_(a) * rIn;
        x[1] = cx - sinf_(a + 15.0f * deg) * rOut; y[1] = cy - cosf_(a + 15.0f * deg) * rOut;
        x[2] = cx - sinf_(a - 15.0f * deg) * rOut; y[2] = cy - cosf_(a - 15.0f * deg) * rOut;
        // black outline
        tri(x[0], y[0], x[1], y[1], x[2], y[2], 0.0f, 0, 0, 0);
        // health-coloured inner triangle
        float mx = (x[0] + x[1] + x[2]) / 3.0f, my = (y[0] + y[1] + y[2]) / 3.0f;
        for (int k = 0; k < 3; ++k) {
            x[k] = mx + (x[k] - mx) * 0.75f;
            y[k] = my + (y[k] - my) * 0.75f;
        }
        tri(x[0], y[0], x[1], y[1], x[2], y[2], 0.0f, entry[0x14], entry[0x15], entry[0x16]);
    }
}

// ---------------------------------------------------------------- free aim triangle
// Same as CPlayerPed::DrawTriangleForMouseRecruitPed in the classic PC game, which the
// Definitive Edition no longer has. The game still finds the ped under the crosshair
// (CPlayerPed +0xAD0); only the drawing was missing.
static const float* PedPosition(const uint8_t* ped)
{
    const uint8_t* matrix = *(const uint8_t* const*)(ped + 0x18);
    return (const float*)(matrix ? matrix + 0x30 : ped + 8);
}

// The game keeps the last ped under the crosshair for 1 s. This repeats the check it
// makes before looking for a ped, so the triangle goes away with the aim button.
static bool IsAiming(void* player)
{
    void* pad = g_base + RVA_PAD;
    void* input = *(void**)(g_base + RVA_INPUT_TABLE + *(int*)(g_base + RVA_INPUT_INDEX) * 8);
    if (input) {
        typedef int (*QueryFn)(void*);
        QueryFn usingMouse = (*(QueryFn**)input)[6];
        if (usingMouse(input) && ((bool (*)(void*))(g_base + RVA_MOUSE_AIM))(pad))
            return true;
    }
    return ((int (*)(void*, void*, int))(g_base + RVA_GET_TARGET))(pad, player, 0) != 0;
}

static void DrawFreeAimTriangle()
{
    const uint8_t* player = *(const uint8_t* const*)(g_base + RVA_PLAYER_PED);
    if (!player || *(void* const*)(player + 0xA18)) return;          // locked on: other marker
    if ((*(const uint32_t*)(player + 0x634) & 0x100) && *(void* const*)(player + 0x7C8))
        return;                                                      // in a vehicle
    // fists and melee weapons (types 0-15) only lock on, so just the lock-on marker is used
    int slot = *(const int8_t*)(player + 0xA10);
    if (slot >= 0 && slot < 13 && *(const uint32_t*)(player + 0x7F0 + slot * 0x28) < 16) return;
    const uint8_t* target = *(const uint8_t* const*)(player + 0xAD0);
    if (!target || (target[0x6A] & 7) != 3) return;                  // peds only
    if (!IsAiming((void*)player)) return;                            // button released

    const float* me = PedPosition(player);
    const float* him = PedPosition(target);
    float dx = him[0] - me[0], dy = him[1] - me[1], dz = him[2] - me[2];
    float size = sqrt_(dx * dx + dy * dy + dz * dz) - 10.0f;
    if (size < 0.0f) size = 0.0f;
    size *= 0.02f;
    if (size > 1.0f) size = 1.0f;
    size = size * 0.825f + 0.175f;

    float ratio = *(const float*)(target + 0x76C) / *(const float*)(target + 0x770);
    if (!(ratio > 0.0f)) ratio = 0.0f;
    if (ratio > 1.0f) ratio = 1.0f;
    uint8_t red = ratio > 0.0f ? (uint8_t)((1.0f - ratio) * 255.0f) : 0;
    uint8_t green = (uint8_t)(ratio * 255.0f);

    const uint8_t* cam = g_base + RVA_CAMERA + g_base[RVA_ACTIVE_CAM] * 0x1B8;
    const float* front = (const float*)(cam + 0x298);
    const float* eye = (const float*)(cam + 0x2A4);
    float len = sqrt_(front[0] * front[0] + front[1] * front[1]);
    float rx = len > 0.0001f ? front[1] / len * size : size;
    float ry = len > 0.0001f ? -front[0] / len * size : 0.0f;

    // Grove Street members (ped type 7, the ones you can recruit) get it upside down
    bool grove = *(const int*)(target + 0x7E0) == 7;
    float tipZ = him[2] + (grove ? 1.0f : 1.0f + size);
    float baseZ = him[2] + (grove ? 1.0f + size : 1.0f);
    float world[3][3] = {
        { him[0], him[1], tipZ },
        { him[0] - rx, him[1] - ry, baseZ },
        { him[0] + rx, him[1] + ry, baseZ },
    };

    float screen[3][3];
    for (int i = 0; i < 3; ++i) {
        // pulled 1 m toward the camera, as the classic game does
        float vx = eye[0] - world[i][0], vy = eye[1] - world[i][1], vz = eye[2] - world[i][2];
        float d = sqrt_(vx * vx + vy * vy + vz * vz);
        if (d > 0.0f) { world[i][0] += vx / d; world[i][1] += vy / d; world[i][2] += vz / d; }
        float w, h;
        if (!((ProjectFn)(g_base + RVA_PROJECT))(world[i], screen[i], &w, &h, 1, 1)) return;
    }

    // keep the winding of the lock-on triangles
    int a = 1, b = 2;
    if ((screen[1][0] - screen[0][0]) * (screen[2][1] - screen[0][1]) -
        (screen[1][1] - screen[0][1]) * (screen[2][0] - screen[0][0]) < 0.0f) { a = 2; b = 1; }

    *(void**)(g_base + RVA_RASTER) = nullptr;
    // an empty triangle lets the game fill in depth for the vertex buffer
    ((TriangleFn)(g_base + RVA_TRIANGLE))(0, 0, 0, 0, 0, 0, 0.0f, 0, 0, 0);
    const int order[4] = { 0, a, b, b };
    for (int i = 0; i < 4; ++i) {
        uint8_t* v = g_base + RVA_VERTICES + i * 0x1C;
        *(float*)(v + 0) = screen[order[i]][0];
        *(float*)(v + 4) = screen[order[i]][1];
        v[0x10] = red; v[0x11] = green; v[0x12] = 0;
        v[0x13] = order[i] == 0 ? 255 : 0;       // classic: solid tip fading to the base
    }
    ((SubmitFn)(g_base + RVA_SUBMIT))(nullptr, g_base + RVA_VERTICES);
}

extern "C" void RenderEffects()
{
    ((VoidFn)(g_base + RVA_FX_RENDER))();
    DrawFreeAimTriangle();
}

// ---------------------------------------------------------------- patching
static uint8_t* AllocNear(uint8_t* target)
{
    SYSTEM_INFO si; GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t t = (uintptr_t)target & ~(gran - 1);
    for (uintptr_t d = gran; d < 0x70000000; d += gran) {
        void* p = VirtualAlloc((void*)(t - d), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return (uint8_t*)p;
        p = VirtualAlloc((void*)(t + d), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return (uint8_t*)p;
    }
    return nullptr;
}

struct Code {
    uint8_t* p;
    void put(const char* s, int n) { for (int i = 0; i < n; ++i) *p++ = (uint8_t)s[i]; }
    void u64(uint64_t v) { for (int i = 0; i < 8; ++i) *p++ = (uint8_t)(v >> (8 * i)); }
    void jmpAbs(const void* to) { put("\xFF\x25\x00\x00\x00\x00", 6); u64((uint64_t)to); }
};
#define E(s) c.put(s, sizeof(s) - 1)

static void BuildStub(uint8_t* mem)
{
    Code c{mem};
    E("\x9C");                                  // pushfq
    E("\x50\x51\x52\x41\x50\x41\x51\x41\x52\x41\x53"); // push rax,rcx,rdx,r8-r11
    E("\x48\x89\xE0");                          // mov rax,rsp
    E("\x48\x83\xE4\xF0");                      // and rsp,-16
    E("\x48\x81\xEC\x90\x00\x00\x00");          // sub rsp,0x90
    E("\x48\x89\x44\x24\x20");                  // mov [rsp+20],rax
    E("\x0F\x11\x44\x24\x30\x0F\x11\x4C\x24\x40\x0F\x11\x54\x24\x50"); // save xmm0-2
    E("\x0F\x11\x5C\x24\x60\x0F\x11\x64\x24\x70");                     // xmm3-4
    E("\x0F\x11\xAC\x24\x80\x00\x00\x00");                             // xmm5
    E("\x48\x89\xD9");                          // mov rcx,rbx      (entry)
    E("\x4C\x89\xF2");                          // mov rdx,r14      (index*4)
    E("\x4C\x8D\x80\xB8\x00\x00\x00");          // lea r8,[rax+0xB8] (game rsp+0x78: screen xy)
    E("\x4D\x89\xE9");                          // mov r9,r13       (player slot)
    E("\x48\xB8"); c.u64((uint64_t)&DrawMarker);
    E("\xFF\xD0");                              // call rax
    E("\x0F\x10\x44\x24\x30\x0F\x10\x4C\x24\x40\x0F\x10\x54\x24\x50");
    E("\x0F\x10\x5C\x24\x60\x0F\x10\x64\x24\x70");
    E("\x0F\x10\xAC\x24\x80\x00\x00\x00");
    E("\x48\x8B\x64\x24\x20");                  // mov rsp,[rsp+20]
    E("\x41\x5B\x41\x5A\x41\x59\x41\x58\x5A\x59\x58"); // pop r11-r8,rdx,rcx,rax
    E("\x9D");                                  // popfq
    E("\x85\xC9");                              // test ecx,ecx   (original)
    E("\x74\x0E");                              // jz +14
    c.jmpAbs(g_base + RVA_HOOK_NZ);
    c.jmpAbs(g_base + RVA_HOOK_ZF);
}

static void BuildCrosshairStub(uint8_t* mem)
{
    Code c{mem};
    E("\x48\x83\xBF\x18\x0A\x00\x00\x00");  // cmp qword [rdi+0xA18],0
    E("\x74\x26");                              // je  original
    E("\x50");                                  // push rax
    E("\x48\xB8"); c.u64((uint64_t)(g_base + RVA_MARKER));
    E("\x80\x38\x00");                          // cmp byte [rax],0       (marker active?)
    E("\x74\x15");                              // je  pop
    E("\x80\x78\x28\x00");                      // cmp byte [rax+0x28],0  (triangle type?)
    E("\x75\x0F");                              // jne pop
    E("\x58");                                  // pop rax
    c.jmpAbs(g_base + RVA_XHAIR_SKIP);
    E("\x58");                                  // pop: pop rax
    // original: cmp [rdi+0xA18],r15 / je
    E("\x4C\x39\xBF\x18\x0A\x00\x00");
    E("\x74\x0E");
    c.jmpAbs(g_base + RVA_XHAIR_TGT);
    c.jmpAbs(g_base + RVA_XHAIR_NOTGT);
}

// overwrite len bytes (>= 5) at 'at' with a jump to 'to'
static bool Redirect(uint8_t* at, const uint8_t* to, int len)
{
    DWORD old;
    if (!VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    at[0] = 0xE9;
    *(int32_t*)(at + 1) = (int32_t)(to - (at + 5));
    for (int i = 5; i < len; ++i) at[i] = 0x90;
    VirtualProtect(at, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, len);
    return true;
}

static void Log(HMODULE self, const char* msg)
{
    if (!g_log) return;
    char path[MAX_PATH]; DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    if (n < 4) return;
    lstrcpyA(path + n - 3, "log");
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, msg, lstrlenA(msg), &w, 0); CloseHandle(f);
}

static bool Same(const uint8_t* a, const char* b, int n)
{
    for (int i = 0; i < n; ++i) if (a[i] != (uint8_t)b[i]) return false;
    return true;
}

static void Install(HMODULE self)
{
    char ini[MAX_PATH]; DWORD n = GetModuleFileNameA(self, ini, MAX_PATH);
    if (n < 4) return;
    lstrcpyA(ini + n - 3, "ini");
    g_log = GetPrivateProfileIntA("ClassicLockOn", "Log", 0, ini) != 0;
    if (!GetPrivateProfileIntA("ClassicLockOn", "Enabled", 1, ini)) {
        Log(self, "Disabled in the ini.\r\n");
        return;
    }
    int percent = GetPrivateProfileIntA("ClassicLockOn", "ScalePercent", 0, ini);
    g_userScale = percent > 0 ? percent / 100.0f : 0.0f;

    g_base = (uint8_t*)GetModuleHandleA(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(g_base + ((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    uint8_t* hook = g_base + RVA_HOOK;

    if (nt->OptionalHeader.SizeOfImage <= RVA_PULSE ||
        !Same(hook, "\x85\xC9\x0F\x85\x81\x03\x00\x00", 8) ||
        !Same(g_base + RVA_TRIANGLE, "\x0F\xB6\x44\x24\x40\xF3\x0F\x11", 8) ||
        !Same(g_base + RVA_RADIUS, "\x40\x53\x48\x83\xEC\x20\x48\x0F", 8)) {
        Log(self, "Unsupported SanAndreas.exe (expected 1.0.112.6680). Nothing was changed.\r\n");
        return;
    }

    uint8_t* stub = AllocNear(hook);
    DWORD prot;
    if (stub) {
        // write all the trampolines first, then make the page executable and read-only
        BuildStub(stub);
        BuildCrosshairStub(stub + 0x800);
        Code t{stub + 0xC00};
        t.jmpAbs((const void*)&RenderEffects);
    }
    if (!stub || !VirtualProtect(stub, 0x1000, PAGE_EXECUTE_READ, &prot) || !Redirect(hook, stub, 8)) {
        Log(self, "Could not patch the game (memory allocation or protection failed).\r\n");
        return;
    }
    bool ok = true;

    if (GetPrivateProfileIntA("ClassicLockOn", "HideDefinitiveMarker", 1, ini)) {
        uint8_t* x = g_base + RVA_XHAIR;
        uint8_t* xstub = stub + 0x800;
        if (Same(x, "\x4C\x39\xBF\x18\x0A\x00\x00\x74\x26", 9)) {
            ok = Redirect(x, xstub, 9) && ok;
        } else ok = false;
    }

    if (GetPrivateProfileIntA("ClassicLockOn", "FreeAimTriangle", 1, ini)) {
        uint8_t* call = g_base + RVA_FX_CALL;
        uint8_t* cstub = stub + 0xC00;
        DWORD old;
        if (call[0] == 0xE8 &&
            *(int32_t*)(call + 1) == (int32_t)(RVA_FX_RENDER - (RVA_FX_CALL + 5)) &&
            Same(g_base + RVA_PROJECT, "\x48\x8B\xC4\x48\x89\x58\x08\x48", 8) &&
            Same(g_base + RVA_GET_TARGET, "\x48\x89\x5C\x24\x08\x48\x89\x6C", 8) &&
            Same(g_base + RVA_MOUSE_AIM, "\x48\x89\x74\x24\x18\x41\x56\x48", 8) &&
            Same(g_base + RVA_SUBMIT, "\x48\x89\x5C\x24\x08\x55\x48\x8D", 8) &&
            VirtualProtect(call, 5, PAGE_EXECUTE_READWRITE, &old)) {
            *(int32_t*)(call + 1) = (int32_t)(cstub - (call + 5));
            VirtualProtect(call, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), call, 5);
        } else ok = false;
    }

    Log(self, ok ? "ClassicLockOn 1.4.2 installed.\r\n"
                 : "ClassicLockOn 1.4.2 installed, but part of it did not match this game build.\r\n");
}

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); Install(h); }
    return TRUE;
}
