// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Development-test policy only. Real movement/readback stays in the Windows
// adapter; the CI tests inject failures without touching the desktop.
namespace amwc::test {
struct CursorObservation {
    bool readable=false, at_target=false, target_hit=false, showing=false;
    bool ready() const { return readable && at_target && target_hit && showing; }
};
struct CursorPlacement {
    bool ready=false;
    unsigned attempts=0, failed_calls=0, reads=0;
};
inline constexpr unsigned cursor_attempts=5, cursor_samples_per_attempt=5, cursor_sample_ms=25;

template<class Move,class Read,class Pause>
CursorPlacement place_cursor(Move move,Read read,Pause pause) {
    CursorPlacement result;
    for(unsigned attempt=0;attempt<cursor_attempts;++attempt) {
        ++result.attempts;
        if(!move()) ++result.failed_calls;
        unsigned stable=0;
        for(unsigned sample=0;sample<cursor_samples_per_attempt;++sample) {
            const auto observation=read(); ++result.reads;
            stable=observation.ready()?stable+1:0;
            if(stable>=2) { result.ready=true; return result; }
            pause(cursor_sample_ms);
        }
    }
    return result;
}
}
