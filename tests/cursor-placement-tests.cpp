// SPDX-License-Identifier: GPL-2.0-or-later
#include "cursor-placement.hpp"
#include <iostream>
#include <stdexcept>
using namespace amwc::test;
static void require(bool condition,const char *message) { if(!condition) throw std::runtime_error(message); }
int main() {
    try {
        const CursorObservation ready{true,true,true,true};
        unsigned moves=0,waits=0,elapsed=0;
        auto pause=[&](unsigned ms) { ++waits; elapsed+=ms; };
        auto result=place_cursor([&]{return ++moves>=3;},[&]{return moves>=3?ready:CursorObservation{};},pause);
        require(result.ready && result.attempts==3 && result.failed_calls==2,"transient move failure did not recover");
        std::cout<<"PASS two transient move failures recover after verified position/hit\n";
        moves=waits=elapsed=0;
        result=place_cursor([&]{++moves;return true;},[]{return CursorObservation{true,false,true,true};},pause);
        require(!result.ready && moves==cursor_attempts && result.reads==cursor_attempts*cursor_samples_per_attempt,"successful API return at wrong position accepted");
        require(elapsed==cursor_attempts*cursor_samples_per_attempt*cursor_sample_ms,"placement retry budget changed");
        std::cout<<"PASS successful API return cannot hide clipped or wrong coordinates; retries bounded\n";
        result=place_cursor([]{return false;},[]{return CursorObservation{};},pause);
        require(!result.ready && result.failed_calls==cursor_attempts,"persistent failure accepted");
        result=place_cursor([]{return true;},[]{return CursorObservation{true,true,false,true};},pause);
        require(!result.ready,"covered fixture accepted");
        result=place_cursor([]{return true;},[]{return CursorObservation{true,true,true,false};},pause);
        require(!result.ready,"hidden cursor accepted");
        std::cout<<"PASS persistent failure, unreadable cursor, wrong hit and hidden cursor rejected\n";
        unsigned reads=0;
        result=place_cursor([]{return true;},[&]{++reads;return reads%2?ready:CursorObservation{};},pause);
        require(!result.ready,"one unstable target observation accepted");
        std::cout<<"PASS cursor must stay at target for consecutive observations\n";
        result=place_cursor([]{return false;},[&]{return ready;},pause);
        require(result.ready && result.failed_calls==1 && result.reads==2,"actual verified target state ignored");
        std::cout<<"PASS failed API return is recorded even if target state already holds\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<"FAIL "<<e.what()<<"\n"; return 1; }
}
