// Sampling profiler for the self test: suspends the main thread every ms and counts the functions on its stack.
#pragma once
#include <Windows.h>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <thread>

inline std::string moduleOffset(DWORD64 at) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<char*>(at), &m);
    if (m) GetModuleFileNameA(m, name, MAX_PATH);
    std::string s = name;
    char off[32];
    std::snprintf(off, sizeof off, "+0x%llx", static_cast<unsigned long long>(at - reinterpret_cast<DWORD64>(m)));
    return s.substr(s.find_last_of('\\') + 1) + off;
}

struct Profiler {
    std::map<DWORD64, int> self, total;
    int samples = 0;
    std::atomic<bool> stop{false};
    std::thread thread;

    void start() {
        HANDLE target;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &target, 0, FALSE, DUPLICATE_SAME_ACCESS);
        thread = std::thread([this, target] {
            while (!stop) {
                Sleep(1);
                DWORD64 stack[24];
                int depth = 0;
                SuspendThread(target); // no allocation until it runs again
                CONTEXT c{};
                c.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(target, &c)) while (depth < 24 && c.Rip) {
                    DWORD64 base = 0, frame = 0;
                    void* data = nullptr;
                    auto f = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
                    if (!f) {
                        stack[depth++] = c.Rip & ~0xfffull;
                        c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                        c.Rsp += 8;
                        if (depth > 1 && !RtlLookupFunctionEntry(c.Rip, &base, nullptr)) break;
                        continue;
                    }
                    stack[depth++] = base + f->BeginAddress;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
                }
                ResumeThread(target);
                if (!depth) continue;
                samples++;
                self[stack[0]]++;
                for (auto at : std::set<DWORD64>(stack, stack + depth)) total[at]++;
            }
        });
    }
    std::string result() {
        stop = true;
        thread.join();
        std::string out;
        for (auto [title, map] : {std::pair{"self", &self}, std::pair{"total", &total}}) {
            std::multimap<int, DWORD64, std::greater<>> order;
            for (auto& [at, n] : *map) order.emplace(n, at);
            out += std::string("\n-- ") + title;
            int i = 0;
            for (auto& [n, at] : order) {
                if (i++ == 45) break;
                char line[32];
                std::snprintf(line, sizeof line, "\n%5.1f%% ", 100.0 * n / samples);
                out += line + moduleOffset(at);
            }
        }
        return out;
    }
};
