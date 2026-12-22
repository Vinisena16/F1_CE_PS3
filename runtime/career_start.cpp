// Career start experience (launcher: Mods > Career start, F1CE_CAREER_START; in the game: the row CAREER START under
// DIFFICULTY in Single Player > Career, hle_frontend.cpp kSettingsPatch). A new career begins from career.bin
// (offline.wad), the saved state of a brand-new career: 0x24E3D4 loads it through 0x25B6DC only when no save is pending
// (*0x10041F3C == 8; "continue" goes through 0x1EBF2C and the profile's copy). Its recruitment block holds three trial
// notices (type 0xB: Toro Rosso, Super Aguri, Midland) that expire 21 days after the start (2006-02-12 -> 03-05). A
// trial books the next pre-season trial date of the schedule; a passed one (0x2AC2B8) makes an offer through
// 0x2AC0B4(team, seat), the seat from the lap margin against the team's limits: 3 test driver, 2, or 1.
//
// After 0x25B6DC has loaded a new career, its start is rewritten:
//   legend   every race team offers seat 1, no trial
//   famous   every race team offers seat 2, no trial
//   rising   every race team offers a trial; a passed trial of the first season offers seat 2
//   pay      the teams of career.bin's trial notices offer seat 2, no trial
// The offers are the game's own: a contract {team hash, seat, start, expiry} with 0x2AC0B4's dates (start 0x28FA94: a
// few days before the next Grand Prix, also the offer's deadline; expiry 0x28F660: around the end of the season) in an
// offer notice (0x27FD9C, 0x1C bytes). Recruitment::Add 0x2901CC keys the notices by team and deletes the one a team
// had, so an offer replaces that team's trial notice. Accepting, the lock after a choice, emails and news stay the
// game's. A saved career keeps whatever it was started with.
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

#include "kernel.h"

namespace {
constexpr u32 kToc = 0x70F138;
constexpr u32 TEAMS = 0x1011087C;   // vector of team record pointers: +4 begin, +8 end; record +0x24 = id hash
constexpr u32 RACE_TEAMS = 11;
constexpr u32 CALENDAR = 0x10138F1C;      // +0 season (1-5)
constexpr u32 RECRUITMENT = 0x101392A4;   // +8 the notices' map head
constexpr u32 TRIAL_VTABLE = 0x10045D70;  // trial notice: +4 client {vtable, team hash}, +8 deadline
constexpr u32 kLoadCareer = 0x25B6DC, kNew = 0x1AC10, kContractStart = 0x28FA94, kContractExpiry = 0x28F660,
              kOfferNotice = 0x27FD9C, kTrialNotice = 0x2AD268, kAddNotice = 0x2901CC;

enum Mode { ORIGINAL, LEGEND, FAMOUS, RISING, PAY };
const char* const MODE_NAMES[] = {"original", "legend", "famous", "rising", "pay"};

Mode parse(const char* v) {
    const std::string s = v ? v : "";
    for (int n = LEGEND; n <= PAY; n++)
        if (s == MODE_NAMES[n]) return (Mode)n;
    return ORIGINAL;
}
int g_mode = -1;   // -1: F1CE_CAREER_START at the first use; then the career screen's row may change it

Mode mode() {
    if (g_mode < 0) g_mode = parse(getenv("F1CE_CAREER_START"));
    return (Mode)g_mode;
}

// Calls guest code at addr (not an OPD) and leaves the caller's registers as they were.
u64 call_code(PPUContext& c, u32 addr, std::initializer_list<u64> args) {
    const PPUContext saved = c;
    int i = 0;
    for (u64 a : args) c.r[3 + i++] = a;
    c.r[2] = kToc;
    call_indirect(c, addr);
    const u64 r = c.r[3];
    c = saved;
    return r;
}

// the teams of the trial notices; the map (Dinkumware): head +0 leftmost, node +0 left, +4 parent, +8 right, +0xC key,
// +0x10 notice, +0x15 nil flag
std::vector<u32> trial_teams() {
    std::vector<u32> teams;
    const u32 head = ld32(RECRUITMENT + 8);
    if (!head) return teams;
    for (u32 node = ld32(head); node != head;) {
        const u32 notice = ld32(node + 0x10);
        if (notice && ld32(notice) == TRIAL_VTABLE) teams.push_back(ld32(ld32(notice + 4) + 4));
        u32 next = ld32(node + 8);
        if (!ld8(next + 0x15)) {
            while (!ld8(ld32(next) + 0x15)) next = ld32(next);
        } else {
            for (next = ld32(node + 4); !ld8(next + 0x15) && node == ld32(next + 8); next = ld32(next + 4)) node = next;
        }
        node = next;
    }
    return teams;
}

std::vector<u32> race_teams(u32 first = 0) {
    std::vector<u32> teams;
    const u32 begin = ld32(TEAMS + 4), end = ld32(TEAMS + 8);
    for (u32 n = first; begin && begin + 4 * n < end && n < RACE_TEAMS; n++) teams.push_back(ld32(ld32(begin + 4 * n) + 0x24));
    return teams;
}

void rewrite_start(PPUContext& c, Mode m) {
    static u32 contract = 0;   // {team hash, seat, start, expiry} (main thread only)
    if (!contract) contract = mem::alloc(16);
    std::vector<u32> teams = m == PAY ? trial_teams() : race_teams();
    if (teams.empty() && m == PAY) {
        LOG_W("career start: career.bin has no trial notices, the last three teams offer instead");
        teams = race_teams(RACE_TEAMS - 3);
    }
    const u32 seat = m == LEGEND ? 1 : 2;
    for (u32 team : teams) {
        st32(contract, team);
        u32 notice;
        if (m == RISING) {
            notice = (u32)call_code(c, kNew, {0xC});
            call_code(c, kTrialNotice, {notice, contract});
        } else {
            st32(contract + 4, seat);
            call_code(c, kContractStart, {contract + 8, RECRUITMENT});
            call_code(c, kContractExpiry, {contract + 12, RECRUITMENT});
            notice = (u32)call_code(c, kNew, {0x1C});
            call_code(c, kOfferNotice, {notice, contract});
        }
        call_code(c, kAddNotice, {RECRUITMENT, notice});
    }
    if (m == RISING)
        LOG_I("career start: rising star, %zu teams offer a trial for seat 2", teams.size());
    else
        LOG_I("career start: %s, %zu teams offer seat %u (contract %08x..%08x)", MODE_NAMES[m], teams.size(), seat,
              ld32(contract + 8), ld32(contract + 12));
}
}  // namespace

// the row "CAREER START" of the career screen (Single Player > Career, kSettingsPatch): F1CE_SET:F1CE_CAREER_START
// (hle_settings.cpp), nullptr = the original; used by the next new career
void career_start_set(const char* v) { g_mode = parse(v); }

// hook at 0x25B6DC(career, path): a new career's state from career.bin (after it, the start is rewritten)
bool career_start_hook(PPUContext& c) {
    static bool inside = false;
    const Mode m = mode();
    if (inside || m == ORIGINAL) return false;
    inside = true;
    call_code(c, kLoadCareer, {c.r[3], c.r[4]});
    inside = false;
    rewrite_start(c, m);
    return true;
}

// hook at 0x2AC0B4(team, seat): the offer of a passed trial (0x2AC2B8)
bool career_trial_offer_hook(PPUContext& c) {
    if (mode() == RISING && ld32(CALENDAR) == 1 && (u32)c.r[4] != 2) {
        LOG_I("career start: trial passed, the offer of seat %u is for seat 2", (u32)c.r[4]);
        c.r[4] = 2;
    }
    return false;
}
