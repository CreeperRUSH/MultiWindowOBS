// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>
namespace amwc {
// Single-use gate. Close never waits on a capture/filter thread. A caller that
// entered before close must finish before the next audio domain is connected.
class CallbackGate {
public:
    bool enter() {
        calls.fetch_add(1);
        if(open.load()) return true;
        leave(); return false;
    }
    void leave() { calls.fetch_sub(1); }
    void close() { open.store(false); }
    bool idle() const { return calls.load()==0; }
private:
    // Sequential consistency makes close + idle agree with enter + open.
    std::atomic<bool> open{true};
    std::atomic<unsigned> calls{0};
};
}
