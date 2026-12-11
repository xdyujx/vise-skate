// vise-skate test bridge: pipe worker + tick queue. See test_bridge.hpp and docs/testing.md.

#include "test_bridge.hpp"
#include "test_bridge_core.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace testbridge {
namespace {

constexpr const wchar_t* kPipe = L"\\\\.\\pipe\\vise-skate-test";
constexpr size_t kMaxLine = 1 << 20;

struct Req {
    std::string line, reply;
    bool done = false;
};

const vise_host_api_v1* g_host = nullptr;
bool g_on = false;
std::mutex g_mu;
std::condition_variable g_cv;
std::deque<std::shared_ptr<Req>> g_q;
std::atomic<bool> g_stop{false}, g_exited{false};
std::thread g_th;
// tick thread only
PadOverride g_pad;
ULONGLONG g_pad_until = 0;

void blog(vise_log_level_t lvl, const std::string& s) {
    if (g_host) vise::Host(g_host).log(lvl, "[skate] test bridge: " + s);
}

std::string error_reply(const std::string& e) { return "{\"ok\":false,\"error\":\"" + escape(e) + "\"}"; }

// Worker: queue the line for the tick and wait for its reply.
std::string submit(const std::string& line) {
    auto r = std::make_shared<Req>();
    r->line = line;
    std::unique_lock<std::mutex> lk(g_mu);
    g_q.push_back(r);
    if (g_cv.wait_for(lk, std::chrono::seconds(10), [&] { return r->done || g_stop.load(); }) && r->done) return r->reply;
    for (auto it = g_q.begin(); it != g_q.end(); ++it)  // not run yet: never run it late
        if (*it == r) {
            g_q.erase(it);
            break;
        }
    return error_reply(g_stop ? "plugin unloading" : "timeout: no plugin tick for 10 s (paused / loading?)");
}

bool write_line(HANDLE h, const std::string& s) {
    const std::string o = s + "\n";
    DWORD n = 0;
    return WriteFile(h, o.data(), static_cast<DWORD>(o.size()), &n, nullptr) && n == o.size();
}

void serve(HANDLE h) {
    std::string buf;
    char chunk[4096];
    while (!g_stop) {
        DWORD n = 0;
        if (!ReadFile(h, chunk, sizeof(chunk), &n, nullptr) || n == 0) return;  // client gone / cancelled
        buf.append(chunk, n);
        if (buf.size() > kMaxLine) return blog(VISE_LOG_WARN, "line over 1 MB: client dropped");
        for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find_first_not_of(" \t") == std::string::npos) continue;
            if (!write_line(h, submit(line))) return;
        }
    }
}

// DACL: the game's own user only (default pipe DACLs give Everyone / anonymous read access), network logons denied.
bool make_sa(SECURITY_ATTRIBUTES& sa) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    alignas(8) unsigned char buf[256];
    DWORD n = 0;
    LPWSTR sid = nullptr;
    const bool got = GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &n) &&
                     ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, &sid);
    CloseHandle(tok);
    if (!got) return false;
    const std::wstring sddl = L"D:P(D;;GA;;;NU)(A;;GA;;;" + std::wstring(sid) + L")";
    LocalFree(sid);
    sa = {sizeof(sa), nullptr, FALSE};
    return ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor,
                                                                nullptr) != FALSE;
}

void worker() {
    SECURITY_ATTRIBUTES sa;
    if (!make_sa(sa)) {
        blog(VISE_LOG_WARN, "pipe security descriptor failed, error " + std::to_string(GetLastError()) + ": bridge off");
        g_exited = true;
        return;
    }
    while (!g_stop) {
        // local only: PIPE_REJECT_REMOTE_CLIENTS; one client at a time; FIRST_PIPE_INSTANCE: fail if another process
        // already owns the name (a squatter would see our clients otherwise)
        HANDLE h = CreateNamedPipeW(kPipe, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                    65536, 65536, 0, &sa);
        if (h == INVALID_HANDLE_VALUE) {
            blog(VISE_LOG_WARN, "CreateNamedPipe failed, error " + std::to_string(GetLastError()) + ": bridge off");
            break;
        }
        if (ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) serve(h);
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
    LocalFree(sa.lpSecurityDescriptor);
    g_exited = true;
}

std::string run(const std::string& line, Handler h) {
    mini_json::Value v;
    std::string err;
    if (!mini_json::Parser(line).parse(v, err)) return error_reply("bad JSON: " + err);
    if (v.kind != mini_json::Value::Object) return error_reply("a command is a JSON object");
    const std::string cmd = v.str_or("cmd", "");
    if (cmd != "state") blog(VISE_LOG_INFO, line.size() > 300 ? line.substr(0, 300) + "..." : line);
    if (cmd == "pad") {
        int ms = 0;
        PadOverride o;
        if (!parse_pad(v, o, ms, err)) return error_reply(err);
        g_pad = o;  // replaces the previous override
        g_pad_until = GetTickCount64() + static_cast<ULONGLONG>(ms);
        return "{\"ok\":true,\"ms\":" + std::to_string(ms) + "}";
    }
    if (cmd == "pad_clear") {
        g_pad_until = 0;
        return "{\"ok\":true}";
    }
    try {
        return h(v);
    } catch (...) {
        return error_reply("C++ exception in the command");
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path) {
    g_host = host;
    g_on = GetPrivateProfileIntW(L"skate", L"test_bridge", 0, ini_path.c_str()) == 1;
    if (!g_on) return;
    g_th = std::thread(worker);
    blog(VISE_LOG_WARN, "ON (ini test_bridge=1): \\\\.\\pipe\\vise-skate-test, local clients only. Test builds only.");
}

void tick(Handler h) {
    if (!g_on) return;
    std::deque<std::shared_ptr<Req>> work;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        work.swap(g_q);
    }
    for (auto& r : work) {
        std::string reply = run(r->line, h);
        {
            std::lock_guard<std::mutex> lk(g_mu);
            r->reply = std::move(reply);
            r->done = true;
        }
        g_cv.notify_all();
    }
}

void apply_pad(SvPad& p) {
    if (g_pad_until && GetTickCount64() < g_pad_until) merge(p, g_pad);
}

int pad_ms_left() {
    const ULONGLONG t = GetTickCount64();
    return g_pad_until > t ? static_cast<int>(g_pad_until - t) : 0;
}

void shutdown() {
    if (!g_th.joinable()) return;
    g_stop = true;
    g_cv.notify_all();
    // the worker blocks in ConnectNamedPipe / ReadFile: cancel its I/O until it leaves (at most 2 s, then detach)
    for (int i = 0; i < 200 && !g_exited; ++i) {
        CancelSynchronousIo(g_th.native_handle());
        Sleep(10);
    }
    if (g_exited) g_th.join();
    else g_th.detach();
    blog(VISE_LOG_INFO, "stopped");
}

}  // namespace testbridge
