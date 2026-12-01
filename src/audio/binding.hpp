// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "core/rules.hpp"
#include "core/window-match.hpp"
#include <atomic>
#include <memory>
#include <string>
namespace amwc {
// OBS's window setting escapes '#' before ':'. It is not a PID/HWND binding.
inline std::string audio_window_key(const std::string &title,const std::string &window_class,const std::string &exe) {
    const auto encode=[](const std::string &s) {
        std::string result;
        for(char c:s) { if(c=='#') result+="#22"; else if(c==':') result+="#3A"; else result+=c; }
        return result;
    };
    return encode(title)+":"+encode(window_class)+":"+encode(exe);
}
// One video target lifetime; invalidation tells the router to remove its child.
// This does not constrain the process actually selected by OBS's audio backend.
struct AudioLease {
    ProcessInstance root;
    const std::string window;
    const MatchPriority priority;
    std::atomic<bool> valid{true};
    AudioLease(ProcessInstance p,std::string key,MatchPriority match):root(p),window(std::move(key)),priority(match) {}
};
}
