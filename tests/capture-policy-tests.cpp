// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/capture-policy.hpp"
#include "core/diagnostics.hpp"
#include <iostream>
#include <stdexcept>
#define CHECK(x) do { if(!(x)) throw std::runtime_error(#x); ++checks; } while(false)
int main() {
    unsigned checks=0;
    try {
        amwc::CompositionPolicy composition;
        composition.tick(); CHECK(!composition.use_cache(100));
        CHECK(composition.use_cache(100)); // second consumer, same OBS frame
        for(unsigned n=0;n<40;++n) CHECK(composition.use_cache(100));
        composition.tick(); CHECK(composition.use_cache(116));
        composition.tick(); CHECK(composition.use_cache(2099));
        CHECK(!composition.retain(2100));
        composition.tick(); CHECK(!composition.use_cache(2100)); // one consumer, reclaim target
        composition.tick(); CHECK(!composition.use_cache(3000));
        CHECK(composition.use_cache(3000)); // new transition may start in any frame
        composition.tick(); CHECK(!composition.use_cache(6000)); // no catch-up after a pause
        amwc::CapturePolicy startup; startup.begin(false);
        CHECK(!startup.observe(100,true));
        CHECK(!startup.observe(2100,true));
        CHECK(!startup.observe(3600000,true)); // active, even without a first texture: native waiting semantics
        CHECK(!startup.retry(3600001));
        amwc::CapturePolicy rejected; rejected.begin(false);
        CHECK(rejected.observe(100,false));
        CHECK(!rejected.retry(100000)); // initial failure never spins/reopens every frame
        amwc::CapturePolicy stopped; stopped.begin(false);
        CHECK(!stopped.observe(100,true));
        CHECK(stopped.observe(150,false));
        CHECK(!stopped.retry(3149)); CHECK(stopped.retry(3150));
        CHECK(!stopped.uses_compatibility()); CHECK(!stopped.observe(3151,true));
        CHECK(stopped.observe(4000,false)); CHECK(stopped.retry(7000));
        CHECK(!stopped.observe(7001,true)); CHECK(stopped.observe(8000,false)); CHECK(stopped.retry(11000));
        CHECK(!stopped.observe(11001,true)); CHECK(stopped.observe(12000,false));
        CHECK(!stopped.retry(15000)); CHECK(stopped.recovery_exhausted());
        stopped.reset(); CHECK(!stopped.observe(15001,true)); CHECK(!stopped.recovery_exhausted());
        amwc::CapturePolicy forced; forced.begin(true);
        CHECK(forced.observe(100,true)); CHECK(!forced.retry(10000));
        forced.reset(); CHECK(forced.uses_compatibility()); // video reset preserves explicit GDI choice
        amwc::CaptureWorkBudget work;
        work.tick(100,16); CHECK(work.begin_open(100)); CHECK(!work.begin_open(101));
        CHECK(work.begin_open(200)); work.complete(200,214);
        CHECK(!work.begin_open(299)); CHECK(work.begin_open(300));
        work.complete(300,800); CHECK(!work.begin_open(1799)); CHECK(!work.temporary_fallback(1799));
        CHECK(work.begin_open(1800)); CHECK(work.temporary_fallback(1800));
        work.tick(2000,16); CHECK(!work.begin_open(2000)); CHECK(!work.temporary_fallback(2999));
        CHECK(work.begin_open(3000)); CHECK(work.temporary_fallback(3000));
        amwc::CaptureWorkBudget recovery;
        recovery.tick(100,16); CHECK(recovery.begin_close(100));
        CHECK(!recovery.begin_close(100)); CHECK(!recovery.begin_open(100));
        CHECK(!recovery.begin_close(199)); CHECK(recovery.begin_open(200));
        CHECK(!recovery.begin_close(299)); CHECK(recovery.begin_close(300));
        recovery.complete(300,450); // slow close backs off later opens and closes
        CHECK(!recovery.begin_open(1449)); CHECK(!recovery.begin_close(1449));
        CHECK(!recovery.temporary_fallback(1449)); CHECK(recovery.begin_close(1450));
        CHECK(!recovery.begin_open(1450));
        amwc::CaptureWorkBudget same_frame;
        same_frame.tick(100,16); CHECK(same_frame.begin_close(100,1000));
        // Other source work can consume the interval without advancing OBS's frame.
        CHECK(!same_frame.begin_open(300,1000)); CHECK(!same_frame.begin_close(300,1000));
        same_frame.tick(300,16); // parent/child tick ordering must not reset admission
        CHECK(!same_frame.begin_close(1500,1000)); CHECK(same_frame.begin_open(1500,2000));
        amwc::CaptureWorkBudget low_fps;
        low_fps.tick(1,1000); low_fps.tick(1001,1000); CHECK(low_fps.begin_open(1001));
        amwc::Diagnostics diagnostic;
        CHECK(!diagnostic.deadline()); CHECK(!diagnostic.sample_due(100));
        CHECK(diagnostic.start(100)); const auto token=diagnostic.token(); const auto deadline=diagnostic.deadline();
        CHECK(!diagnostic.start(1000)); CHECK(diagnostic.deadline()==deadline);
        CHECK(diagnostic.sample_due(101)); CHECK(!diagnostic.sample_due(5100)); CHECK(diagnostic.sample_due(5101));
        diagnostic.record(token,amwc::Diagnostics::WgcTick,700,5102);
        diagnostic.record(token,amwc::Diagnostics::WgcTick,200,5103);
        auto counters=diagnostic.take(); CHECK(counters[0].calls==2 && counters[0].total_ns==900 && counters[0].max_ns==700);
        CHECK(!diagnostic.take()[0].calls);
        diagnostic.stop(); diagnostic.record(token,amwc::Diagnostics::WgcTick,100,5104);
        CHECK(!diagnostic.active(5104) && !diagnostic.take()[0].calls);
        CHECK(diagnostic.start(6000,5000,60000));
        diagnostic.record(token,amwc::Diagnostics::WgcTick,100,6100); CHECK(!diagnostic.take()[0].calls);
        const auto expired=6000+60000;
        CHECK(diagnostic.active(expired-1)); CHECK(!diagnostic.sample_due(expired)); CHECK(!diagnostic.deadline());
        CHECK(!diagnostic.active(expired+100000));
        CHECK(diagnostic.start(expired+1,1000,0)); // manual collection has no duration cutoff
        CHECK(diagnostic.active(expired+86400000)); CHECK(diagnostic.interval()==1000);
        CHECK(diagnostic.sample_due(expired+1)); CHECK(!diagnostic.sample_due(expired+1000)); CHECK(diagnostic.sample_due(expired+1001));
        diagnostic.stop(); CHECK(!diagnostic.sample_due(expired+1002));
        CHECK(diagnostic.start(expired+1003,60000,60000));
        CHECK(diagnostic.active(expired+61002)); CHECK(!diagnostic.sample_due(expired+61003));
        CHECK(diagnostic.start(expired+62000));
        const auto live_token=diagnostic.token();
        diagnostic.enter(live_token,amwc::Diagnostics::WgcClose,1000);
        CHECK(diagnostic.inflight(5000)[amwc::Diagnostics::WgcClose]==4000);
        diagnostic.stop(); CHECK(diagnostic.inflight(6000)[amwc::Diagnostics::WgcClose]==0);
        CHECK(diagnostic.start(expired+62000));
        CHECK(diagnostic.inflight(7000)[amwc::Diagnostics::WgcClose]==0); // old blocked call is not part of new session
        diagnostic.leave(live_token,amwc::Diagnostics::WgcClose);
        diagnostic.enter(diagnostic.token(),amwc::Diagnostics::WgcClose,8000);
        diagnostic.leave(live_token,amwc::Diagnostics::WgcClose); // old completion cannot clear new scope
        CHECK(diagnostic.inflight(9000)[amwc::Diagnostics::WgcClose]==1000);
        diagnostic.leave(diagnostic.token(),amwc::Diagnostics::WgcClose);
        CHECK(diagnostic.inflight(10000)[amwc::Diagnostics::WgcClose]==0);
        amwc::ReleaseDelay release;
        CHECK(!release.ready(0)); release.begin(100);
        CHECK(!release.ready(2100)); // elapsed alone is not a dispatcher turn
        CHECK(release.ready(2101)); release.cancel(); CHECK(!release.ready(9000));
        release.begin(10000); CHECK(!release.ready(10001)); CHECK(!release.ready(11999));
        CHECK(release.ready(12000)); release.begin(13000); CHECK(!release.ready(12999));
        CHECK(!release.ready(14999)); CHECK(release.ready(15000));
        std::cout<<"PASS "<<checks<<" capture policy checks\n"; return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<"\n"; return 1; }
}
