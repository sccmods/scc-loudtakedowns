// ConvictionLoudTakedowns - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe
// retail 1.04 and the Ubisoft Connect 2015 build). Addresses in comments are retail 1.04; the tables below give
// both builds (scc::VA). Any other build: nothing is patched.
//
// In combat, hand-to-hand takedowns with an UNSILENCED pistol can use the takedown animations in which Sam
// shoots the guard (the ones the game normally keeps for silenced guns).
//
// How the game picks a takedown clip (notes\non-lethal.md, "Move graph"):
//   UStealthKillState anim setup 0x75BB08 writes the move-graph variables of the takedown request. One of them
//   is anim variable 0xA4 "BulletCount":
//       0x75BB4B  mov eax,[esi+0x5C] ; mov edi,[eax+0x664]    player pawn -> current weapon
//       0x75BB5C  mov ecx,edi ; call 0x53ED04                 IsSilenced(weapon)
//       0x75BB65  je  -> BulletCount = 0
//       0x75BB6B  call [weapon vt+0x6F8]                      else BulletCount = rounds
//       0x75BBF5  push 0xA4 ; call 0x7645A5                   set anim variable BulletCount
//   0x53ED04 is true when weapon +0x854 bit 0x10 is set (built-in silencer) or the weapon carries an
//   ASuppressor attachment (weapon +0xDA0/+0xDA4 list, 0x53D62F). It is the only writer of BulletCount, so an
//   unsilenced gun always takes the graph's "0Bullet" branch (BulletCount 0..2: no shots), and the
//   "2BulletsAndOver" branch (BulletCount >= 3: Sam fires into the guard; anim event 6 fires the weapon
//   through vf+0x320) is reachable only with a silencer. That branch exists under Lethal / OneHanded /
//   Enemy2H and EnemyOther, standing and on stairs.
//
// The plugin redirects that one call (E8 at 0x75BB5E) to a stub that hands the takedown state (esi) to the
// hook. The hook calls the real 0x53ED04 first; if the gun is silenced nothing changes. If it isn't and the
// player is in combat (see [LoudTakedowns] Require), the hook answers "silenced" for this takedown only, so the
// game fills BulletCount with the real round count and its own graph chooses among its shooting clips. The
// shot is the gun's real, loud shot: it uses a round and makes gunfire noise, as any unsilenced shot does.
//
// Automatic guns (Skorpion): anim event 6 (0x75B851, the takedown shot) calls weapon StartFire vf+0x6C0(1, 1) at
// 0x75B974 and StopFire vf+0x6C4 right after. StartFire 0x541D71 fires one round through Fire vf+0x71C(1) only for
// fire mode +0x7EF == 0; any other mode just arms auto fire for the weapon tick, which StopFire cancels, so no
// round, no ammo used (Fire 0x53F641 is the only magazine decrement) and no shot noise. Vanilla never gets there
// (no silencer fits an automatic one-handed gun). The plugin chains that call: after StartFire it calls Fire(1)
// once for a gun it let shoot. In auto mode Fire starts the fire loop +0x89C, which StopFire ends with its tail +0x8A0.
//
// Require=Reinforcements (default): the current area's enemy reinforcements have been called in
// (notes\hunter-infiltration.md). Match manager [0x141E8FC], current black box 0x550A93(), its spawner
// 0x550EA7(mm, bb). The detection reinforcement code 0x6ADEB1 runs when spawner +0x38C has 0x400
// (m_bSpawnReinforcementsOnDetection) and the alarm [0x5817C7()+0x390] & 0x100000 is up, and sets +0x38C bit1.
// 0x6AD515 clears bit1 again after you vanish (only with reset-on-vanish 0x800, once the alarm is down). So
// "reinforcements active" = the spawner reinforces on detection and (bit1 or the alarm). An area whose spawner
// doesn't reinforce on detection (the story campaign has no spawner at all) uses NoReinforcements= instead.
//
// Require=Combat reads guard AI state (notes\smart-ai.md): LevelInfo (0x592735 GetLevelInfo) +0xC64 AI
// pawns -> pawn +0xA38 controller -> +0x5E8 UEWarriorPerception: +0x568 mode (2 = combat), +0xE8 enemy infos
// (0x30C each, +0xF8 actor, +0x159 stage: 4 REAL_LKP, 5 VISION).
//
// Co-op: the takedown is simulated on both machines; the answer only depends on synced game state, so it is the
// same on both as long as both players run the plugin (Conviction.Sync gives the guest the host's settings).
// With Coop=0 networked sessions keep vanilla behaviour. Its own INI watcher is off while networked.
//
// Every address is checked against its expected bytes first; on any mismatch nothing is patched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <share.h>
#include "scc.h"

using scc::g_log;
using scc::IsGameProcess;
using scc::OpenLog;
using scc::Log;
using scc::CheckBytes;
using scc::VA;

namespace {

// ---------------------------------------------------------------------------------------------
// Game addresses (Conviction_game.exe, image base 0x400000, no ASLR): VA(retail 1.04, Ubisoft Connect 2015),
// 0 on any other build
// ---------------------------------------------------------------------------------------------
const DWORD SITE_IsSilencedCall = VA(0x0075BB5E, 0x0075BEB8);  // E8 rel32 -> IsSilenced in the StealthKill anim setup
const DWORD SITE_StartFire = VA(0x0075B974, 0x0075BCCE);       // FF 90 C0 06 00 00 call [eax+0x6C0] in anim event 6
const BYTE kStartFireCall[6] = {0xFF, 0x90, 0xC0, 0x06, 0x00, 0x00};
const DWORD FN_IsSilenced = VA(0x0053ED04, 0x0053F433);        // BOOL __thiscall(weapon)
const DWORD FN_GetLevelInfo = VA(0x00592735, 0x00592CA9);      // ALevelInfo* __cdecl()
const DWORD G_NetSession = VA(0x0142DFC4, 0x0142F084);         // != 0: networked lockstep session
const DWORD VT_LevelInfo = VA(0x01000FB4, 0x01000FEC);         // AEchelonLevelInfo
const DWORD VT_WarriorPerception = VA(0x0105094C, 0x010509B4);
const DWORD VT_UndercoverPerception = VA(0x01050B04, 0x01050B6C);

// Reinforcements (Deniable Ops spawners)
const DWORD G_MatchManager = VA(0x0141E8FC, 0x0141F9BC);       // AEMatchManager* (null outside co-op maps)
const DWORD FN_CurrentBlackBox = VA(0x00550A93, 0x005511D7);   // int __cdecl()
const DWORD FN_BlackBoxSpawner = VA(0x00550EA7, 0x005515E4);   // Actor* __thiscall(mm, int bb): this mode's spawner
const DWORD FN_AIManager = VA(0x005817C7, 0x00581D3F);         // [GetLevelInfo()+0x11B8]; +0x390 & 0x100000 = alarm
const DWORD FN_SpawnerSetEnabled = VA(0x006AFE7A, 0x006B011E); // vf+0x490 of every AECoopSpawner class
constexpr DWORD VSLOT_SetEnabled = 0x490;
constexpr DWORD AIM_Flags = 0x390;
constexpr DWORD AIM_Alarm = 0x100000;
constexpr DWORD SP_Flags = 0x38C;
constexpr DWORD SP_ReinforcementsSent = 0x2;
constexpr DWORD SP_ReinforceOnDetection = 0x400;
// AEMatchManager, CoopStory, FaceOff, Hunter, PureStealth, LastStand
const DWORD kMatchManagerVts[] = {VA(0x00FF1D64, 0x00FF1D9C), VA(0x00FF22F4, 0x00FF232C), VA(0x00FF2884, 0x00FF28BC),
                                  VA(0x00FF2E74, 0x00FF2EAC), VA(0x00FF3414, 0x00FF344C), VA(0x00FF39B4, 0x00FF39EC)};

constexpr DWORD ST_Pawn = 0x5C;        // takedown state -> player pawn
constexpr DWORD ST_Target = 0x120;     // takedown state -> victim
constexpr DWORD PAWN_Weapon = 0x664;
constexpr DWORD WPN_Magazine = 0x82C;  // rounds in the gun (log only)
constexpr DWORD WPN_FireMode = 0x7EF;  // BYTE, 0 = single shot
constexpr DWORD WPN_Flags854 = 0x854;  // & 0x4000 firing
constexpr DWORD WPN_Firing = 0x4000;
constexpr DWORD VSLOT_StartFire = 0x6C0;
constexpr DWORD VSLOT_Fire = 0x71C;
constexpr DWORD ACTOR_Flags64 = 0x64;  // & 0x100000 player pawn
constexpr DWORD ACTOR_Flags68 = 0x68;  // & 0x4000 is pawn
constexpr DWORD LI_Game = 0x7FC;
constexpr DWORD LI_AIPawns = 0xC64;
constexpr DWORD GI_Players = 0x3C0;
constexpr DWORD PC_Pawn = 0x388;
constexpr DWORD PAWN_Flags6A = 0x6A;   // bit0 perception off
constexpr DWORD PAWN_Controller = 0xA38;
constexpr DWORD CTRL_Pawn = 0x5D0;
constexpr DWORD CTRL_Perception = 0x5E8;
constexpr DWORD PER_Active = 0xA8;
constexpr DWORD PER_Enemies = 0xE8;
constexpr DWORD PER_Mode = 0x568;
constexpr DWORD ENEMY_Size = 0x30C;
constexpr DWORD ENEMY_Actor = 0xF8;
constexpr DWORD ENEMY_Stage = 0x159;
constexpr DWORD VSLOT_IsDead = 0x2D0;

struct Sig {
    DWORD va;            // address on the running build
    const char* hex;     // expected bytes (retail 1.04)
    const char* ubiHex;  // Ubisoft Connect 2015 bytes where they differ (call targets), else nullptr
    const char* what;
};
const Sig kSigs[] = {
    // weapon = [[state+0x5C]+0x664]; if IsSilenced(weapon) BulletCount = weapon->vf6F8()
    {VA(0x0075BB4B, 0x0075BEA5),
     "8B 46 5C 8B B8 64 06 00 00 3B FD 89 6C 24 10 74 19 8B CF E8 A1 31 DE FF 85 C0 74 0E 8B 07 8B CF "
     "FF 90 F8 06 00 00 89 44 24 10",
     "8B 46 5C 8B B8 64 06 00 00 3B FD 89 6C 24 10 74 19 8B CF E8 76 35 DE FF 85 C0 74 0E 8B 07 8B CF "
     "FF 90 F8 06 00 00 89 44 24 10",
     "StealthKill setup: IsSilenced -> BulletCount"},
    {VA(0x0075BBEF, 0x0075BF49), "FF 74 24 10 8B CF 68 A4 00 00 00 E8", nullptr,
     "StealthKill setup: set anim var 0xA4 BulletCount"},
    {VA(0x0075BB33, 0x0075BE8D), "8B 86 20 01 00 00", nullptr, "StealthKill state +0x120 target"},
    // anim event 6: weapon->StartFire(1, 1) (6-byte call chained at SITE_StartFire), then StopFire
    {VA(0x0075B96C, 0x0075BCC6), "8B 03 6A 01 6A 01 8B CB", nullptr, "StealthKill event 6: StartFire(1, 1)"},
    {VA(0x0075B97A, 0x0075BCD4), "8B 03 8B CB FF 90 C4 06 00 00 80 BB EF 07 00 00 00", nullptr,
     "StealthKill event 6: StopFire, fire mode"},
    // StartFire: if already firing or no owner, nothing; mode +0x7EF == 0 -> Fire(1), else arm auto fire
    {VA(0x00541DA9, 0x005423F4), "BB 00 40 00 00 85 CB 57 89 86 5C 08 00 00 0F 85", nullptr,
     "StartFire +0x854 0x4000 firing"},
    {VA(0x00541E49, 0x00542494), "80 BE EF 07 00 00 00 8B CE 75 0C 8B 06 6A 01 FF 90 1C 07 00 00", nullptr,
     "StartFire mode 0 -> Fire(1)"},
    {VA(0x0053F94F, 0x0054005E), "FF 8B 2C 08 00 00", nullptr, "Fire: magazine -1"},
    {FN_IsSilenced, "56 8B F1 F6 86 54 08 00 00 10 74 05 33 C0 40 5E C3", nullptr,
     "IsSilenced (+0x854 & 0x10 / ASuppressor)"},
    {FN_GetLevelInfo, "E8 29 05 20 00 85 C0 74 0C 8B 10 8B C8 FF 92 04 01 00 00",
     "E8 1E 02 20 00 85 C0 74 0C 8B 10 8B C8 FF 92 04 01 00 00 EB 02 33 C0 85 C0 74 06 8B 40 28 8B 00 C3",
     "GetLevelInfo"},
    {VA(0x006385AB, 0x0063876E), "8B 8E 68 0C 00 00", nullptr, "LevelInfo+0xC68 AI pawn count"},
    {VA(0x006385C1, 0x00638784), "8B 8E 64 0C 00 00", nullptr, "LevelInfo+0xC64 AI pawns"},
    {VA(0x006385CE, 0x00638791), "8B 81 38 0A 00 00", nullptr, "pawn+0xA38 controller"},
    {VA(0x006385D8, 0x0063879B), "8B 80 E8 05 00 00", nullptr, "controller+0x5E8 perception"},
    {VA(0x006385E2, 0x006387A5), "F6 80 A8 00 00 00 01", nullptr, "perception+0xA8 bit0 active"},
    {VA(0x005F452E, 0x005F46F1), "8B 81 68 05 00 00 C3", nullptr, "perception+0x568 mode"},
    {VA(0x006B6A00, 0x006B6EA0), "53 56 8B B1 EC 00 00 00 33 C0 85 F6 57 7E 1F 8B B9 E8 00 00 00 8D 97 F8 00 00 00",
     nullptr, "perception enemy infos +0xE8, 0x30C each, +0xF8 actor"},
    {VA(0x006B8FB7, 0x006B9457), "0F B6 80 59 01 00 00", nullptr, "enemy info +0x159 stage"},
    {VA(0x005915DD, 0x00591AF7), "8B 81 FC 07 00 00 05 C0 03 00 00 C3", nullptr, "LevelInfo+0x7FC game, +0x3C0 players"},
    {FN_CurrentBlackBox, "E8 CB 21 24 00 85 C0 74 0F E8 C2 21 24 00 8B 10",
     "E8 F0 1C 24 00 85 C0 74 0F E8 E7 1C 24 00 8B 10 8B C8 FF A2 C0 01 00 00", "GetCurrentBlackBox"},
    {FN_BlackBoxSpawner, "56 FF 74 24 08 8B F1 8B 8E 30 01 00 00 E8 9F 26",
     "56 FF 74 24 08 8B F1 8B 8E 30 01 00 00 E8 D6 24", "MM::GetBlackBoxSpawner"},
    {FN_AIManager, "E8 69 0F 01 00 85 C0 74 07 8B 80 B8 11 00 00 C3",
     "E8 65 0F 01 00 85 C0 74 07 8B 80 B8 11 00 00 C3", "GetAIManager"},
    {FN_SpawnerSetEnabled, "8D 81 8C 03 00 00 8B 10 33 54 24 04 83 E2 01 31", nullptr, "ECoopSpawner::SetEnabled"},
    // detection reinforcements 0x6ADEB1: needs +0x38C & 0x400, bit1 clear and the alarm; then sets bit1
    {VA(0x006ADEB5, 0x006AE159), "8B 86 8C 03 00 00 33 DB 66 A9 00 04 0F 84", nullptr,
     "spawner+0x38C 0x400 reinforce on detection"},
    {VA(0x006ADEC7, 0x006AE16B), "A8 02 0F 85", nullptr, "spawner+0x38C bit1 sent"},
    {VA(0x006ADEDC, 0x006AE180), "F7 80 90 03 00 00 00 00 10 00", nullptr, "AIManager+0x390 alarm"},
    {VA(0x006ADEF4, 0x006AE198), "83 8E 8C 03 00 00 02", nullptr, "spawner+0x38C |= 2"},
};

// ---------------------------------------------------------------------------------------------
// Config / log
// ---------------------------------------------------------------------------------------------
enum Require { REQ_Off, REQ_Combat, REQ_Target, REQ_Always, REQ_Reinforcements };

struct Config {
    int require = REQ_Reinforcements;
    int noReinforcements = REQ_Combat;  // used by Require=Reinforcements where the area has none
    int minStage = 4;  // 0 = combat mode is enough; 4 = the guard knows where you really are
    bool coop = false;
    bool log = true;
    bool liveReload = true;
};
Config g_cfg;
char g_dir[MAX_PATH];
char g_ini[MAX_PATH];
FILETIME g_iniTime = {};

const char* RequireName(int r) {
    switch (r) {
        case REQ_Off: return "Off";
        case REQ_Target: return "Target";
        case REQ_Always: return "Always";
        case REQ_Reinforcements: return "Reinforcements";
        default: return "Combat";
    }
}

bool IniTime(FILETIME& out) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(g_ini, GetFileExInfoStandard, &a)) return false;
    out = a.ftLastWriteTime;
    return true;
}

void LoadConfig() {
    char buf[64];
    auto parse = [](const char* s, int def) {
        if (_stricmp(s, "Off") == 0 || strcmp(s, "0") == 0) return (int)REQ_Off;
        if (_stricmp(s, "Combat") == 0) return (int)REQ_Combat;
        if (_stricmp(s, "Target") == 0) return (int)REQ_Target;
        if (_stricmp(s, "Always") == 0) return (int)REQ_Always;
        if (_stricmp(s, "Reinforcements") == 0) return (int)REQ_Reinforcements;
        return def;
    };
    GetPrivateProfileStringA("LoudTakedowns", "Require", "Reinforcements", buf, sizeof(buf), g_ini);
    g_cfg.require = parse(buf, REQ_Reinforcements);
    GetPrivateProfileStringA("LoudTakedowns", "NoReinforcements", "Combat", buf, sizeof(buf), g_ini);
    g_cfg.noReinforcements = parse(buf, REQ_Combat);
    if (g_cfg.noReinforcements == REQ_Reinforcements) g_cfg.noReinforcements = REQ_Combat;
    g_cfg.minStage = GetPrivateProfileIntA("LoudTakedowns", "MinStage", 4, g_ini);
    if (g_cfg.minStage < 0) g_cfg.minStage = 0;
    if (g_cfg.minStage > 5) g_cfg.minStage = 5;
    g_cfg.coop = GetPrivateProfileIntA("LoudTakedowns", "Coop", 0, g_ini) != 0;
    g_cfg.log = GetPrivateProfileIntA("LoudTakedowns", "Log", 1, g_ini) != 0;
    g_cfg.liveReload = GetPrivateProfileIntA("LoudTakedowns", "LiveReload", 1, g_ini) != 0;
    IniTime(g_iniTime);
}

bool Networked();

void MaybeReload() {
    // In a networked session only Conviction.Sync may change settings (both PCs at the same time).
    if (!g_cfg.liveReload || Networked()) return;
    FILETIME t;
    if (!IniTime(t) || CompareFileTime(&t, &g_iniTime) == 0) return;
    LoadConfig();
    Log("Settings reloaded: Require=%s NoReinforcements=%s MinStage=%d Coop=%d", RequireName(g_cfg.require),
        RequireName(g_cfg.noReinforcements), g_cfg.minStage, g_cfg.coop);
}

template <class T>
T& At(BYTE* p, DWORD off) {
    return *reinterpret_cast<T*>(p + off);
}

using IsSilencedFn = BOOL(__fastcall*)(BYTE* weapon, void*);
using IsDeadFn = int(__fastcall*)(BYTE* pawn, void*);
using GetLevelFn = BYTE*(__cdecl*)();

// Weapons whose current takedown was let shoot by this mod (set / cleared at each takedown setup).
constexpr int kForcedSlots = 4;
BYTE* g_forced[kForcedSlots];
int g_forcedNext = 0;

void SetForced(BYTE* weapon, bool on) {
    for (BYTE*& w : g_forced)
        if (w == weapon) {
            if (!on) w = nullptr;
            return;
        }
    if (!on) return;
    for (BYTE*& w : g_forced)
        if (!w) {
            w = weapon;
            return;
        }
    g_forced[g_forcedNext] = weapon;
    g_forcedNext = (g_forcedNext + 1) % kForcedSlots;
}

bool IsForced(BYTE* weapon) {
    for (BYTE* w : g_forced)
        if (w == weapon) return true;
    return false;
}

bool IsDead(BYTE* pawn) {
    auto vt = *reinterpret_cast<DWORD**>(pawn);
    return reinterpret_cast<IsDeadFn>(vt[VSLOT_IsDead / 4])(pawn, nullptr) != 0;
}

bool Networked() {
    __try {
        return *reinterpret_cast<volatile DWORD*>(G_NetSession) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---------------------------------------------------------------------------------------------
// Combat test
// ---------------------------------------------------------------------------------------------
constexpr int kMaxPlayers = 4;

int Players(BYTE* level, BYTE** out) {
    BYTE* game = At<BYTE*>(level, LI_Game);
    if (!game) return 0;
    BYTE** pcs = At<BYTE**>(game, GI_Players);
    int n = At<int>(game, GI_Players + 4);
    int k = 0;
    for (int i = 0; pcs && i < n && i < 8 && k < kMaxPlayers; ++i) {
        BYTE* pawn = pcs[i] ? At<BYTE*>(pcs[i], PC_Pawn) : nullptr;
        if (!pawn || !(At<DWORD>(pawn, ACTOR_Flags64) & 0x100000)) continue;
        out[k++] = pawn;
    }
    return k;
}

// Perception of a living, active guard, or nullptr.
BYTE* GuardPerception(BYTE* pawn) {
    if (!pawn || !(At<WORD>(pawn, ACTOR_Flags68) & 0x4000)) return nullptr;
    if (At<DWORD>(pawn, ACTOR_Flags64) & 0x100000) return nullptr;  // a player
    BYTE* ctrl = At<BYTE*>(pawn, PAWN_Controller);
    if (!ctrl || At<BYTE*>(ctrl, CTRL_Pawn) != pawn) return nullptr;
    BYTE* per = At<BYTE*>(ctrl, CTRL_Perception);
    if (!per) return nullptr;
    DWORD vt = *reinterpret_cast<DWORD*>(per);
    if (vt != VT_WarriorPerception && vt != VT_UndercoverPerception) return nullptr;
    if (!(At<BYTE>(per, PER_Active) & 1) || (At<BYTE>(pawn, PAWN_Flags6A) & 1)) return nullptr;
    if (IsDead(pawn)) return nullptr;
    return per;
}

// Highest awareness stage the guard has toward any player.
int StageTowardPlayers(BYTE* per, BYTE* const* players, int np) {
    BYTE* arr = At<BYTE*>(per, PER_Enemies);
    int n = At<int>(per, PER_Enemies + 4);
    if (!arr || n <= 0 || n > 64) return 0;
    int best = 0;
    for (int i = 0; i < n; ++i) {
        BYTE* e = arr + i * ENEMY_Size;
        BYTE* actor = At<BYTE*>(e, ENEMY_Actor);
        for (int p = 0; p < np; ++p)
            if (actor == players[p]) {
                int st = At<BYTE>(e, ENEMY_Stage);
                if (st > best) best = st;
            }
    }
    return best;
}

bool InCombat(BYTE* per, BYTE* const* players, int np, int* stageOut) {
    if (At<int>(per, PER_Mode) != 2) return false;
    int st = StageTowardPlayers(per, players, np);
    if (stageOut) *stageOut = st;
    return st >= g_cfg.minStage;
}

// Why the takedown may shoot (for the log), or nullptr.
// Reinforcement state of the current area: -1 = the area has no detection reinforcements (story campaign,
// a spawner without m_bSpawnReinforcementsOnDetection), 0 = not called in, 1 = called in.
int Reinforcements(char* buf, size_t bufLen) {
    BYTE* mm = *reinterpret_cast<BYTE**>(G_MatchManager);
    if (!mm) return -1;
    DWORD vt = *reinterpret_cast<DWORD*>(mm);
    bool known = false;
    for (DWORD v : kMatchManagerVts) known |= v == vt;
    if (!known) return -1;
    int bb = reinterpret_cast<int(__cdecl*)()>(FN_CurrentBlackBox)();
    if (bb < 0) return -1;
    BYTE* sp = reinterpret_cast<BYTE*(__fastcall*)(BYTE*, void*, int)>(FN_BlackBoxSpawner)(mm, nullptr, bb);
    if (!sp) return -1;
    if ((*reinterpret_cast<DWORD**>(sp))[VSLOT_SetEnabled / 4] != FN_SpawnerSetEnabled) return -1;
    DWORD flags = At<DWORD>(sp, SP_Flags);
    if (!(flags & SP_ReinforceOnDetection)) return -1;
    BYTE* aim = reinterpret_cast<BYTE*(__cdecl*)()>(FN_AIManager)();
    bool alarm = aim && (At<DWORD>(aim, AIM_Flags) & AIM_Alarm);
    bool sent = (flags & SP_ReinforcementsSent) != 0;
    snprintf(buf, bufLen, "area %d: reinforcements %s, alarm %s", bb, sent ? "called in" : "not called",
             alarm ? "up" : "down");
    return (sent || alarm) ? 1 : 0;
}

const char* CombatReason(BYTE* state, int require, char* buf, size_t bufLen) {
    if (require == REQ_Always) return "Require=Always";
    BYTE* level = reinterpret_cast<GetLevelFn>(FN_GetLevelInfo)();
    if (!level || *reinterpret_cast<DWORD*>(level) != VT_LevelInfo) return nullptr;
    BYTE* players[kMaxPlayers];
    int np = Players(level, players);
    if (np == 0) return nullptr;

    BYTE* victim = At<BYTE*>(state, ST_Target);
    int stage = 0;
    if (BYTE* per = GuardPerception(victim))
        if (InCombat(per, players, np, &stage)) {
            snprintf(buf, bufLen, "the guard taken down is in combat (stage %d)", stage);
            return buf;
        }
    if (require == REQ_Target) return nullptr;

    BYTE** pawns = At<BYTE**>(level, LI_AIPawns);
    int count = At<int>(level, LI_AIPawns + 4);
    for (int i = 0; pawns && i < count && i < 1024; ++i) {
        BYTE* pawn = pawns[i];
        if (pawn == victim) continue;
        BYTE* per = GuardPerception(pawn);
        if (per && InCombat(per, players, np, &stage)) {
            snprintf(buf, bufLen, "guard %p is in combat (stage %d)", pawn, stage);
            return buf;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------
// Hook
// ---------------------------------------------------------------------------------------------
int g_takedowns = 0;

BOOL Decide(BYTE* weapon, BYTE* state, BOOL silenced);

BOOL __fastcall Hook_IsSilenced(BYTE* weapon, BYTE* state) {
    BOOL silenced = reinterpret_cast<IsSilencedFn>(FN_IsSilenced)(weapon, nullptr);
    BOOL r = Decide(weapon, state, silenced);
    SetForced(weapon, r && !silenced);
    return r;
}

BOOL Decide(BYTE* weapon, BYTE* state, BOOL silenced) {
    __try {
        MaybeReload();
        ++g_takedowns;
        int rounds = At<int>(weapon, WPN_Magazine);
        if (silenced) {
            Log("Takedown #%d: weapon %p is silenced (%d rounds): vanilla", g_takedowns, weapon, rounds);
            return silenced;
        }
        if (g_cfg.require == REQ_Off) {
            Log("Takedown #%d: unsilenced weapon %p, Require=Off: no shots", g_takedowns, weapon);
            return silenced;
        }
        if (Networked() && !g_cfg.coop) {
            Log("Takedown #%d: networked session and Coop=0: vanilla", g_takedowns);
            return silenced;
        }
        BYTE* pawn = At<BYTE*>(state, ST_Pawn);
        if (!pawn || At<BYTE*>(pawn, PAWN_Weapon) != weapon) return silenced;  // not the case we know
        char buf[96];
        const char* why = nullptr;
        int require = g_cfg.require;
        if (require == REQ_Reinforcements) {
            int r = Reinforcements(buf, sizeof(buf));
            if (r == 1) {
                why = buf;
            } else if (r == 0) {
                Log("Takedown #%d: unsilenced weapon %p (%d rounds), %s: no shots", g_takedowns, weapon, rounds, buf);
                return silenced;
            } else {
                require = g_cfg.noReinforcements;  // this map / area has no reinforcements
                if (require == REQ_Off) {
                    Log("Takedown #%d: unsilenced weapon %p, no reinforcements here, NoReinforcements=Off: no shots",
                        g_takedowns, weapon);
                    return silenced;
                }
            }
        }
        if (!why) why = CombatReason(state, require, buf, sizeof(buf));
        if (!why) {
            Log("Takedown #%d: unsilenced weapon %p (%d rounds), not in combat (%s): no shots", g_takedowns, weapon,
                rounds, RequireName(require));
            return silenced;
        }
        Log("Takedown #%d: unsilenced weapon %p (%d rounds), %s: shooting takedowns allowed%s", g_takedowns,
            weapon, rounds, why, rounds < 3 ? " (but under 3 rounds the game picks a no-shot clip)" : "");
        return TRUE;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return silenced;
    }
}

// Called in place of 0x53ED04 at 0x75BB5E: ecx = weapon, esi = the StealthKill state (callee-saved there).
__declspec(naked) void Stub_IsSilenced() {
    __asm {
        mov edx, esi
        jmp Hook_IsSilenced
    }
}

// Chained in place of "call [eax+0x6C0]" (weapon StartFire(1, 1)) in the takedown shot event.
using StartFireFn = void(__fastcall*)(BYTE* weapon, void*, int, int);
StartFireFn g_startFireNext = nullptr;

void __fastcall Hook_StartFire(BYTE* weapon, void*, int a, int b) {
    bool wasFiring = (At<DWORD>(weapon, WPN_Flags854) & WPN_Firing) != 0;
    if (g_startFireNext)
        g_startFireNext(weapon, nullptr, a, b);
    else
        reinterpret_cast<StartFireFn>((*reinterpret_cast<DWORD**>(weapon))[VSLOT_StartFire / 4])(weapon, nullptr, a, b);
    // Auto mode: StartFire only armed auto fire (StopFire comes next), so fire the round here.
    if (!IsForced(weapon) || At<BYTE>(weapon, WPN_FireMode) == 0 || wasFiring ||
        !(At<DWORD>(weapon, WPN_Flags854) & WPN_Firing))
        return;
    int before = At<int>(weapon, WPN_Magazine);
    reinterpret_cast<void(__fastcall*)(BYTE*, void*, int)>((*reinterpret_cast<DWORD**>(weapon))[VSLOT_Fire / 4])(
        weapon, nullptr, 1);
    Log("Takedown shot: automatic weapon %p fired one round (%d -> %d)", weapon, before, At<int>(weapon, WPN_Magazine));
}

bool PatchCall(DWORD site, void* target) {
    auto p = reinterpret_cast<BYTE*>(site);
    DWORD old;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    p[0] = 0xE8;
    *reinterpret_cast<INT32*>(p + 1) = (INT32)(reinterpret_cast<DWORD>(target) - (site + 5));
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    return true;
}

bool Install() {
    bool ok = true;
    bool ubi = scc::GameBuild() == scc::BUILD_UBI2015;
    for (const Sig& s : kSigs)
        if (!s.va || !CheckBytes(s.va, ubi && s.ubiHex ? s.ubiHex : s.hex)) {
            Log("Signature mismatch at %08lX (%s)", s.va, s.what);
            ok = false;
        }
    if (!ok) return false;
    int r = scc::ChainCall6(reinterpret_cast<BYTE*>(SITE_StartFire), kStartFireCall,
                            reinterpret_cast<void*>(&Hook_StartFire), reinterpret_cast<void**>(&g_startFireNext));
    if (r == 0) Log("Unexpected bytes at %08lX (takedown StartFire); automatic guns will not fire", SITE_StartFire);
    else if (r < 0) Log("Write failed at %08lX (takedown StartFire)", SITE_StartFire);
    else if (g_startFireNext) Log("Takedown StartFire call chained to a hook another mod put there");
    return PatchCall(SITE_IsSilencedCall, reinterpret_cast<void*>(&Stub_IsSilenced));
}

}  // namespace

// Re-reads this mod's INI and applies every setting that can change while the game runs.
// Called by Conviction.Sync on the game thread, outside a running co-op match. Returns 1.
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_ini[0]) return 1;  // not running in Conviction_game.exe
    LoadConfig();
    Log("Settings reloaded (Conviction.Sync): Require=%s NoReinforcements=%s MinStage=%d Coop=%d",
        RequireName(g_cfg.require), RequireName(g_cfg.noReinforcements), g_cfg.minStage, g_cfg.coop);
    return 1;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);

    if (!IsGameProcess()) return TRUE;

    GetModuleFileNameA(module, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) *slash = '\0';
    snprintf(g_ini, sizeof(g_ini), "%s\\ConvictionLoudTakedowns.ini", g_dir);
    LoadConfig();
    if (g_cfg.log) {
        g_log = OpenLog(g_dir, "ConvictionLoudTakedowns");
    }
    Log("ConvictionLoudTakedowns 3 loaded: Require=%s NoReinforcements=%s MinStage=%d Coop=%d",
        RequireName(g_cfg.require), RequireName(g_cfg.noReinforcements), g_cfg.minStage, g_cfg.coop);
    int build = scc::GameBuild();
    Log("Game build: %s", scc::BuildName(build));
    if (build == scc::BUILD_UNKNOWN) {
        Log("Unsupported game build; nothing was changed");
        return TRUE;
    }
    if (!Install()) {
        Log("Unsupported game build; nothing was changed");
        return TRUE;
    }
    Log("Hooks installed (IsSilenced call 0x%08lX in the takedown setup)", SITE_IsSilencedCall);
    return TRUE;
}
