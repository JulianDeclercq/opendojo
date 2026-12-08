// Script control surface. See control.hpp for the command list.

#include "control.hpp"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "commands.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "players.hpp"
#include "slot.hpp"
#include "subsystems.hpp"

namespace opendojo::control {
namespace {

// GlobalPlayerHolder slots (players.hpp) and Irony's T8 Player fields.
constexpr std::uintptr_t HOLDER_P1 = 0x30;
constexpr std::uintptr_t HOLDER_P2 = 0x38;
constexpr std::uintptr_t OFF_CHARACTER_ID = 0x168;
constexpr std::uintptr_t OFF_ANIM_FRAME = 0x390;
constexpr std::uintptr_t OFF_ANIM_ID = 0x550;
constexpr std::uintptr_t OFF_ANIM_TOTAL = 0x5E0;

constexpr int POLL_EVERY = 30;            // Presents between command-file probes
constexpr unsigned MAX_HOLD_MS = 120000;  // a forgotten hold still ends

struct Arm {
    bool on = false;
    int who = 0;  // 0 p1, 1 p2, 2 cpu
    std::uint32_t frame = 0;
    bool any_anim = true;
    std::uint32_t anim = 0;
    unsigned ms = 5000;
    std::uint32_t prev_frame = 0xFFFFFFFFu;
};

int g_poll = 0;
unsigned g_seq = 0;
Arm g_arm;
int g_trace_who = 0;
int g_trace_left = 0;

std::filesystem::path game_dir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf).parent_path()
                                   : std::filesystem::path(L".");
}

std::filesystem::path file(const wchar_t* name) {
    return game_dir() / name;
}

struct PlayerRead {
    bool ok = false;
    std::uintptr_t addr = 0;
    std::uint32_t character = 0, anim_id = 0, anim_frame = 0, anim_total = 0;
};

std::uintptr_t player_addr(int who) {
    if (who == 2) return players::cpu_player_address();
    auto holder = players::holder_address();
    if (!holder) return 0;
    std::uint64_t p = 0;
    if (!memory::try_read_u64(holder + (who == 0 ? HOLDER_P1 : HOLDER_P2), &p)) return 0;
    return static_cast<std::uintptr_t>(p);
}

PlayerRead read_player(int who) {
    PlayerRead r;
    r.addr = player_addr(who);
    if (!r.addr) return r;
    r.ok = memory::try_read_u32(r.addr + OFF_CHARACTER_ID, &r.character) &&
           memory::try_read_u32(r.addr + OFF_ANIM_ID, &r.anim_id) &&
           memory::try_read_u32(r.addr + OFF_ANIM_FRAME, &r.anim_frame) &&
           memory::try_read_u32(r.addr + OFF_ANIM_TOTAL, &r.anim_total);
    return r;
}

bool parse_who(const std::string& s, int& out) {
    if (s == "p1")
        out = 0;
    else if (s == "p2")
        out = 1;
    else if (s == "cpu")
        out = 2;
    else
        return false;
    return true;
}

const char* who_name(int who) {
    return who == 0 ? "p1" : who == 1 ? "p2" : "cpu";
}

std::string describe_player(int who) {
    auto r = read_player(who);
    char buf[200];
    if (!r.ok) {
        std::snprintf(buf, sizeof(buf), "%s none", who_name(who));
    } else {
        const char* nm = players::character_name(r.character);
        std::snprintf(buf, sizeof(buf),
                      "%s %s(%u) anim_id=%u anim_frame=%u anim_total=%u addr=0x%llX", who_name(who),
                      nm ? nm : "unknown", r.character, r.anim_id, r.anim_frame, r.anim_total,
                      static_cast<unsigned long long>(r.addr));
    }
    return buf;
}

void write_reply(const std::string& cmd, const std::vector<std::string>& lines) {
    std::ofstream f(file(L"opendojo.reply"), std::ios::trunc);
    f << "#" << g_seq << " " << cmd << "\n";
    for (const auto& l : lines)
        f << l << "\n";
    f << "end\n";
}

void append_line(const std::wstring& name, const std::string& line) {
    std::ofstream f(file(name.c_str()), std::ios::app);
    f << line << "\n";
}

// Sleep in Present until `ms` passes or opendojo.release appears.
// Returns the milliseconds actually held.
unsigned do_hold(unsigned ms) {
    if (ms > MAX_HOLD_MS) ms = MAX_HOLD_MS;
    auto rel = file(L"opendojo.release");
    std::error_code ec;
    std::filesystem::remove(rel, ec);
    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        auto el = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
        if (el >= static_cast<long long>(ms)) return static_cast<unsigned>(el);
        if (std::filesystem::exists(rel, ec)) {
            std::filesystem::remove(rel, ec);
            return static_cast<unsigned>(el);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::vector<std::string> status_lines() {
    std::vector<std::string> out;
    out.push_back(std::string("in_practice=") + (subsystems::in_practice() ? "1" : "0"));
    out.push_back(describe_player(0));
    out.push_back(describe_player(1));
    auto cpu = players::detect_cpu();
    out.push_back(std::string("cpu_side=") +
                  (cpu.detected ? players::side_to_string(cpu.cpu_side) : "?"));
    for (std::size_t i = 0; i < slot::USER_SLOTS; ++i) {
        auto k = slot::kind(i);
        char buf[96];
        if (k == slot::Kind::MoveList) {
            std::snprintf(buf, sizeof(buf), "slot%zu movelist id=%u", i + 1,
                          slot::movelist_move_id(i));
        } else {
            std::snprintf(buf, sizeof(buf), "slot%zu %s events=%u", i + 1, slot::kind_name(k),
                          static_cast<unsigned>(slot::event_count(i)));
        }
        out.push_back(buf);
    }
    if (g_arm.on) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "armed %s frame=%u anim=%s ms=%u", who_name(g_arm.who),
                      g_arm.frame, g_arm.any_anim ? "any" : std::to_string(g_arm.anim).c_str(),
                      g_arm.ms);
        out.push_back(buf);
    }
    return out;
}

void run_command(const std::string& line) {
    std::istringstream ss(line);
    std::vector<std::string> t;
    for (std::string w; ss >> w;)
        t.push_back(w);
    if (t.empty() || t[0][0] == '#') return;
    ++g_seq;
    OPENDOJO_LOG("control: #%u %s", g_seq, line.c_str());
    const auto& c = t[0];
    std::vector<std::string> out;

    if (c == "ping") {
        out.push_back(std::string("ok opendojo ") + OPENDOJO_DLL_VERSION);
    } else if (c == "status") {
        out = status_lines();
    } else if (c == "load" && t.size() >= 2) {
        std::filesystem::path p(t[1]);
        if (p.is_relative()) p = commands::drills_dir() / p;
        auto mode = (t.size() >= 3 && t[2] == "append") ? commands::LoadMode::AppendToFree
                                                        : commands::LoadMode::ReplaceAll;
        auto r = commands::load_drill(p, mode);
        out.push_back(std::string(r.ok ? "ok " : "err ") + r.message);
    } else if (c == "movelist" && t.size() >= 3) {
        int s = std::atoi(t[1].c_str());
        auto id = static_cast<std::uint32_t>(std::strtoul(t[2].c_str(), nullptr, 0));
        if (s < 1 || s > static_cast<int>(slot::USER_SLOTS)) {
            out.push_back("err slot must be 1-8");
        } else {
            auto st = slot::set_movelist(static_cast<std::size_t>(s - 1), id);
            out.push_back(std::string(st == slot::WriteStatus::Ok ? "ok " : "err ") +
                          slot::describe(st));
        }
    } else if (c == "hold" && t.size() >= 2) {
        auto ms = static_cast<unsigned>(std::strtoul(t[1].c_str(), nullptr, 10));
        out.push_back("holding " + describe_player(0));
        out.push_back(describe_player(1));
        write_reply(line, out);
        unsigned held = do_hold(ms);
        out.push_back("released after " + std::to_string(held) + " ms");
    } else if (c == "hold_at" && t.size() >= 3 && parse_who(t[1], g_arm.who)) {
        g_arm.frame = static_cast<std::uint32_t>(std::strtoul(t[2].c_str(), nullptr, 10));
        g_arm.any_anim = !(t.size() >= 4 && t[3] != "any");
        g_arm.anim =
            g_arm.any_anim ? 0 : static_cast<std::uint32_t>(std::strtoul(t[3].c_str(), nullptr, 0));
        g_arm.ms = t.size() >= 5 ? static_cast<unsigned>(std::strtoul(t[4].c_str(), nullptr, 10))
                                 : 5000;
        g_arm.prev_frame = 0xFFFFFFFFu;
        g_arm.on = true;
        out.push_back("armed");
    } else if (c == "hold_off") {
        g_arm.on = false;
        out.push_back("ok");
    } else if (c == "trace" && t.size() >= 3 && parse_who(t[1], g_trace_who)) {
        g_trace_left = std::atoi(t[2].c_str());
        std::error_code ec;
        std::filesystem::remove(file(L"opendojo.trace"), ec);
        out.push_back("tracing to opendojo.trace");
    } else {
        out.push_back("err unknown or incomplete command");
    }
    write_reply(line, out);
}

void poll_file() {
    auto cmd = file(L"opendojo.cmd");
    std::error_code ec;
    if (!std::filesystem::exists(cmd, ec)) return;
    auto done = file(L"opendojo.cmd.done");
    std::filesystem::remove(done, ec);
    std::filesystem::rename(cmd, done, ec);
    if (ec) return;  // still being written; next poll
    std::ifstream f(done);
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        run_command(line);
    }
}

void check_arm() {
    auto r = read_player(g_arm.who);
    if (!r.ok) return;
    bool anim_ok = g_arm.any_anim || r.anim_id == g_arm.anim;
    // Fire on the crossing (previous frame below target), so a hold_at armed
    // in the middle of a later frame waits for the next play of the move.
    bool crossed = g_arm.prev_frame != 0xFFFFFFFFu && g_arm.prev_frame < g_arm.frame &&
                   r.anim_frame >= g_arm.frame;
    g_arm.prev_frame = anim_ok ? r.anim_frame : 0xFFFFFFFFu;
    if (!anim_ok || !crossed) return;
    g_arm.on = false;
    ++g_seq;
    std::vector<std::string> out{"holding " + describe_player(0), describe_player(1)};
    write_reply("hold_at fired", out);
    OPENDOJO_LOG("control: hold_at fired (%s frame %u)", who_name(g_arm.who), r.anim_frame);
    unsigned held = do_hold(g_arm.ms);
    out.push_back("released after " + std::to_string(held) + " ms");
    write_reply("hold_at fired", out);
}

}  // namespace

void tick() {
    if (++g_poll >= POLL_EVERY) {
        g_poll = 0;
        poll_file();
    }
    if (g_arm.on) check_arm();
    if (g_trace_left > 0) {
        --g_trace_left;
        auto r = read_player(g_trace_who);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%llu %u %u",
                      static_cast<unsigned long long>(GetTickCount64()), r.anim_id, r.anim_frame);
        append_line(L"opendojo.trace", buf);
    }
}

}  // namespace opendojo::control
