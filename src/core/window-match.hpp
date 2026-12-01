// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>

namespace amwc {
// Preferences resemble OBS's window match priorities. Identity is still a
// verified HWND/process instance; equal best candidates are never tie-broken.
enum class MatchPriority { Title=0, Class=1, Executable=2 };
inline bool match_rule_valid(MatchPriority priority, bool has_executable, bool has_class, bool has_title) {
    if(!has_executable) return false;
    switch(priority) {
    case MatchPriority::Title: return has_class || has_title; // allows untitled windows with a class
    case MatchPriority::Class: return has_class;
    case MatchPriority::Executable: return true;
    default: return false;
    }
}
struct MatchFields { bool executable, window_class, title; };
inline int window_match_rank(MatchPriority priority, bool has_class, bool has_title, MatchFields match) {
    if(!match.executable) return -1; // an executable criterion always limits application ownership
    switch(priority) {
    case MatchPriority::Title: return (has_title || has_class) && match.title && (!has_class || match.window_class)?0:-1;
    case MatchPriority::Class:
        if(!has_class || !match.window_class) return -1;
        return has_title && match.title?0:1;
    case MatchPriority::Executable: return has_title && match.title?0:1;
    default: return -1;
    }
}
struct WindowMatchChoice {
    int rank=2;
    std::size_t count=0, index=0;
    void consider(std::size_t candidate, int value) {
        if(value<0 || value>rank) return;
        if(value<rank) { rank=value; index=candidate; count=1; }
        else ++count;
    }
    bool unique() const { return count==1; }
};
}
