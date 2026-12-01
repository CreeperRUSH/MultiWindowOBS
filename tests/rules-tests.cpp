// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/rules.hpp"
#include "core/window-match.hpp"
#include "core/compatibility.hpp"
#include "core/frame-geometry.hpp"
#include "audio/binding.hpp"
#include <iostream>
#include <string>
#include <limits>
#include <stdexcept>
using namespace amwc;
static unsigned checks = 0;
#define CHECK(...) do { ++checks; if (!(__VA_ARGS__)) throw std::runtime_error("line " + std::to_string(__LINE__) + ": " #__VA_ARGS__); } while (false)
int main(int argc, char **argv)
{
    try {
        CHECK(audio_window_key("Title","Class","app.exe")=="Title:Class:app.exe");
        CHECK(audio_window_key("A:#3A","C:#","app.exe")=="A#3A#223A:C#3A#22:app.exe");
        CHECK(audio_window_key("","Class","app.exe")==":Class:app.exe");
        CHECK(audio_window_key("中文窗口","类名","app.exe")=="中文窗口:类名:app.exe");
        CHECK(incompatible_capture_reason(AMWC_OBS_TAG, incompatible_capture_versions).empty());
        constexpr std::array<IncompatibleCaptureVersion, 2> broken = {{{"7.2.2", "signature changed"}, {"8.1.0", "ownership changed"}}};
        CHECK(incompatible_capture_reason("7.2.2", broken) == "signature changed");
        CHECK(incompatible_capture_reason("8.1.0", broken) == "ownership changed");
        for (const auto host : {"7.2.1", "7.2.3", "7.3.0", "8.0.0", "7.2.2-beta1", "7.2.2-custom", ""})
            CHECK(incompatible_capture_reason(host, broken).empty());
        constexpr std::array<IncompatibleCaptureVersion, 0> empty{};
        CHECK(incompatible_capture_reason("any-version", empty).empty());
        CHECK(match_rule_valid(MatchPriority::Title,true,true,false)); // untitled, known class
        CHECK(!match_rule_valid(MatchPriority::Title,true,false,false));
        CHECK(match_rule_valid(MatchPriority::Title,true,false,true));
        CHECK(!match_rule_valid(MatchPriority::Class,true,false,true));
        CHECK(match_rule_valid(MatchPriority::Executable,true,false,false));
        CHECK(!match_rule_valid(MatchPriority::Executable,false,true,true));
        CHECK(!match_rule_valid(static_cast<MatchPriority>(99),true,true,true));
        CHECK(window_match_rank(MatchPriority::Title,true,true,{true,true,true})==0);
        CHECK(window_match_rank(MatchPriority::Title,true,true,{true,false,true})<0);
        CHECK(window_match_rank(MatchPriority::Title,false,true,{true,false,true})==0);
        CHECK(window_match_rank(MatchPriority::Title,true,false,{true,true,true})==0);
        CHECK(window_match_rank(MatchPriority::Title,false,false,{true,true,true})<0);
        CHECK(window_match_rank(MatchPriority::Title,true,true,{true,true,false})<0);
        CHECK(window_match_rank(MatchPriority::Class,true,true,{true,true,false})==1);
        CHECK(window_match_rank(MatchPriority::Class,true,true,{true,false,true})<0);
        CHECK(window_match_rank(MatchPriority::Class,true,false,{true,true,true})==1);
        CHECK(window_match_rank(MatchPriority::Executable,true,true,{true,false,true})==0);
        CHECK(window_match_rank(MatchPriority::Executable,false,false,{true,false,false})==1);
        for(auto priority:{MatchPriority::Title,MatchPriority::Class,MatchPriority::Executable})
            CHECK(window_match_rank(priority,true,true,{false,true,true})<0);
        WindowMatchChoice choice;
        CHECK(!choice.unique()); choice.consider(0,-1); CHECK(choice.count==0);
        choice.consider(1,1); CHECK(choice.unique() && choice.index==1);
        choice.consider(2,1); CHECK(!choice.unique() && choice.count==2);
        choice.consider(3,0); CHECK(choice.unique() && choice.index==3);
        choice.consider(4,1); CHECK(choice.unique() && choice.index==3);
        choice.consider(5,0); CHECK(!choice.unique() && choice.count==2);
        // Selection must not depend on enumeration / desktop Z order.
        WindowMatchChoice reordered; reordered.consider(5,0); reordered.consider(4,1); reordered.consider(3,0);
        CHECK(reordered.count==choice.count && reordered.rank==choice.rank);
        Rect a{250,180,300,200}, display{100,100,1000,700};
        auto p = monitor_layout(a,display,true);
        CHECK(p && p->x == 150 && p->y == 80);
        CHECK(p->crop_left == 0 && p->crop_top == 0 && p->visible.width == 300);
        // Only a monitor-coordinate change changes the reference, not main-window movement.
        p = monitor_layout(a,{200,150,1000,700},true);
        CHECK(p && p->x == 50 && p->y == 30);
        p = monitor_layout({50,80,200,100},display,true);
        CHECK(p && p->visible.x == 100 && p->visible.y == 100);
        CHECK(p->visible.width == 150 && p->visible.height == 80);
        CHECK(p->x == 0 && p->y == 0 && p->crop_left == 50 && p->crop_top == 20);
        CHECK(p->crop_right == 0 && p->crop_bottom == 0);
        CHECK(p->visible.width+p->crop_left+p->crop_right == 200);
        CHECK(!monitor_layout(a,display,false)); // major monitor is elsewhere
        CHECK(!monitor_layout(a,{0,0,0,0},true)); // selected monitor unavailable
        CHECK(!monitor_layout({1100,100,10,10},display,true)); // right edge exclusive
        CHECK(!monitor_layout({0,0,0,20},display,true));
        CHECK(!monitor_layout({0,0,-1,20},display,true));
        p = monitor_layout({-100,0,200,200},{0,0,1920,1080},true);
        CHECK(p && p->x == 0 && p->crop_left == 100 && p->visible.width == 100);
        p = monitor_layout({-1900,-500,800,600},{-1920,-1080,1920,1080},true);
        CHECK(p && p->x == 20 && p->y == 580 && p->visible.height == 500 && p->crop_bottom == 100);
        // A window entirely outside the former main canvas still appears on its monitor.
        p = monitor_layout({1500,800,200,100},{0,0,1920,1080},true);
        CHECK(p && p->x == 1500 && p->y == 800 && p->visible.width == 200);
        // No fit-to-canvas scaling, even when the window spans multiple display edges.
        p = monitor_layout({-10,-20,2000,1200},{0,0,1920,1080},true);
        CHECK(p && p->x == 0 && p->y == 0);
        CHECK(p->crop_left == 10 && p->crop_top == 20 && p->crop_right == 70 && p->crop_bottom == 100);
        CHECK(p->visible.width == 1920 && p->visible.height == 1080);
        // A removed/zero-size display fails closed, never reuses a previous rectangle.
        CHECK(!monitor_layout(a,{100,100,1000,0},true));
        CHECK(!intersect({0,0,32769,10},display));
        CHECK(intersect({INT32_MAX,0,100,100},{INT32_MAX,0,100,100})->width == 100);
        // Property grid: one source pixel stays one output pixel after monitor clipping.
        for (int x=-300;x<400;x+=17) for(int y=-200;y<400;y+=23) {
            Rect r{x,y,121,89}, monitor{-50,-50,270,220};
            auto q=monitor_layout(r,monitor,true);
            if (!q) continue;
            CHECK(q->crop_left>=0 && q->crop_top>=0 && q->crop_right>=0 && q->crop_bottom>=0);
            CHECK(q->visible.width+q->crop_left+q->crop_right==r.width);
            CHECK(q->visible.height+q->crop_top+q->crop_bottom==r.height);
            CHECK(q->x>=0 && q->y>=0 && q->x+q->visible.width<=monitor.width && q->y+q->visible.height<=monitor.height);
            CHECK(q->visible.x+q->visible.width<=220 && q->visible.y+q->visible.height<=170);
            CHECK(q->x==r.x-monitor.x+q->crop_left && q->y==r.y-monitor.y+q->crop_top);
        }
        // A move changes origin without invalidating a same-sized image.
        FrameGeometry history;
        CHECK(!history.match(300,200,100));
        history.observe({100,100,300,200},100);
        history.observe({150,120,300,200},110);
        auto frame=history.match(300,200,111);
        CHECK(frame && frame->x==150 && frame->y==120);
        // A delayed resize image uses an observed rectangle of its own size.
        history.observe({150,120,340,230},120);
        frame=history.match(300,200,130);
        CHECK(frame && frame->x==150 && frame->width==300);
        CHECK(history.match(340,230,130)->height==230);
        frame=history.match(320,210,130);
        CHECK(frame && frame->x==150 && frame->y==120 && frame->width==320 && frame->height==210);
        // Top-left resizing keeps the earlier image at its earlier origin.
        history.observe({110,90,380,260},140);
        frame=history.match(340,230,150);
        CHECK(frame && frame->x==150 && frame->y==120);
        CHECK(!history.match(340,230,641));
        CHECK(!history.match(0,260,150));
        history.observe({110,90,380,260},700);
        CHECK(history.match(380,260,1100).has_value());
        history.clear();
        CHECK(!history.match(380,260,1100));
        history.observe({0,0,0,200},2000);
        CHECK(!history.match(0,200,2000));
        for(unsigned n=0;n<70;++n) history.observe({int(n),0,100+int(n),200},2000+n);
        CHECK(!history.match(100,200,2070)); // bounded ring, no unbounded history
        CHECK(history.match(169,200,2070)->x==69);
        // Window motion can run faster than OBS. Intermediate image sizes need
        // not have appeared in a geometry tick. Infer only a stationary edge.
        FrameGeometry fast;
        fast.observe({100,100,600,400},1000);
        fast.observe({100,100,640,440},1020);
        frame=fast.match(620,420,1030);
        CHECK(frame && frame->x==100 && frame->y==100 && frame->width==620 && frame->height==420);
        fast.observe({60,60,680,480},1040); // fixed right/bottom edges
        frame=fast.match(660,460,1050);
        CHECK(frame && frame->x==80 && frame->y==80);
        auto crop=monitor_layout(*frame,{100,100,1000,700},true);
        CHECK(crop && crop->crop_left==20 && crop->crop_top==20 && crop->visible.width==640);
        fast.observe({40,60,700,480},1060); // width only
        frame=fast.match(690,480,1070);
        CHECK(frame && frame->x==50 && frame->y==60);
        fast.observe({-10,40,700,480},1080); // translate both edges
        frame=fast.match(690,480,1090);
        CHECK(frame && frame->x==0 && frame->y==40);
        fast.observe({-10,40,700,480},1600);
        CHECK(!fast.match(690,480,1600)); // a stale extent is not kept forever
        CHECK(fast.match(700,480,1600)->x==-10);
        fast.observe({20,10,800,600},1620); // both edges moved: do not guess
        CHECK(!fast.match(750,550,1630));
        fast.observe({20,-30,800,640},1640); // only vertical anchor now known
        CHECK(!fast.match(750,620,1650));
        frame=fast.match(800,620,1650);
        CHECK(frame && frame->x==20 && frame->y==-10);
        CHECK(!fast.match(800,620,2141));
        CHECK(!fast.match(32769,620,1650));
        CHECK(!fast.match(800,0,1650));
        CHECK(!fast.match(800,620,999));
        fast.clear(); fast.observe({20,-30,800,640},2200);
        CHECK(!fast.match(800,620,2210)); // no anchor leaks across sessions
        // One OBS frame uses the same time in tick and render. At the grace
        // boundary, all its observations agree; fallback is needed next frame.
        FrameGeometry handoff;
        handoff.observe({100,100,300,200},1000);
        handoff.observe({100,100,400,250},1020);
        CHECK(handoff.match(300,200,1520).has_value());
        handoff.observe({100,100,400,250},1520);
        CHECK(handoff.match(300,200,1520).has_value());
        handoff.observe({100,100,400,250},1521);
        CHECK(!handoff.match(300,200,1521));
        CHECK(handoff.match(400,250,1521).has_value());
        // Observed GDI failure: an old texture still has a recent exact
        // desktop mapping after a slow copy and a second resize. Pixel age
        // must not invalidate that mapping; a stale mapping still expires.
        FrameGeometry recovery;
        recovery.observe({97,150,690,397},1000);
        recovery.observe({97,150,690,397},4093);
        recovery.observe({103,153,684,394},4218);
        frame=recovery.match(690,397,4218);
        CHECK(frame && frame->x==97 && frame->y==150 && frame->width==690 && frame->height==397);
        recovery.observe({103,153,684,394},4719);
        CHECK(!recovery.match(690,397,4719));
        FrameGeometry edge;
        edge.observe({INT32_MIN,0,100,100},100);
        edge.observe({INT32_MIN+20,0,80,100},120);
        CHECK(!edge.match(101,100,130)); // inferred origin would overflow desktop coordinate
        ProcessInstance root{100,10}, child{101,20}, grandchild{102,30}, other{103,40}, reused{100,50};
        std::vector<ProcessEdge> edges{{child,root},{grandchild,child}};
        CHECK(descendant(grandchild,root,edges));
        CHECK(!descendant(other,root,edges));
        CHECK(!descendant(child,reused,edges));
        CHECK(!descendant(root,child,edges));
        CHECK(!descendant({1,0},root,edges));
        CHECK(!descendant(child,root,{{child,{104,25}}}));
        CHECK(!descendant(child,root,{{child,{104,20}},{{104,20},child}}));
        WindowIdentity w{123,root,1};
        CHECK(w==WindowIdentity{123,root,1});
        CHECK(!(w==WindowIdentity{123,reused,1}));
        CHECK(!(w==WindowIdentity{123,root,2}));
        CHECK(!(w==WindowIdentity{124,root,1}));
        if(argc>1 && std::string(argv[1])=="--audio-rules") {
        auto domains=deduplicate({{child,true},{root,true},{grandchild,true},{root,true}},edges);
        CHECK(domains.size()==1 && domains[0].root==root);
        domains=deduplicate({{root,true},{other,true}},edges);
        CHECK(domains.size()==2);
        domains=deduplicate({{root,false},{child,false}},edges);
        CHECK(domains.size()==2);
        domains=deduplicate({{root,false},{root,true}},edges);
        CHECK(domains.size()==1 && domains[0].includes_descendants);
        domains=deduplicate({{root,true},{reused,true}},edges);
        CHECK(domains.size()==2);
        CHECK(!covers({root,false},child,edges));
        CHECK(covers({root,true},grandchild,edges));
        bool rejected=false;
        try { deduplicate({{{0,0},true}},edges); } catch(const std::invalid_argument &) { rejected=true; }
        CHECK(rejected);
        // Additional process-tree cases; no audio is captured by rule tests.
        CHECK(!covers({{},true},{},edges));
        domains=deduplicate({{root,true},{child,false},{grandchild,false}},edges);
        CHECK(domains.size()==1 && domains.front().root==root);
        domains=deduplicate({{root,false},{child,true},{grandchild,true}},edges);
        CHECK(domains.size()==2);
        domains=deduplicate({{grandchild,true},{child,true},{root,true}},edges);
        CHECK(domains.size()==1 && domains.front().root==root);
        domains=deduplicate({{root,true},{root,false},{root,true}},edges);
        CHECK(domains.size()==1 && domains.front().includes_descendants);
        CHECK(!covers({root,true},reused,edges));
        CHECK(!covers({reused,true},child,edges));
        // Process tree grows without creating a second, overlapping capture.
        const ProcessInstance new_audio_child{104,60};
        auto later_edges=edges; later_edges.push_back({new_audio_child,child});
        CHECK(covers({root,true},new_audio_child,later_edges));
        domains=deduplicate({{root,true},{new_audio_child,true}},later_edges);
        CHECK(domains.size()==1);
        CHECK(deduplicate({},edges).empty());
        // No name-based or arbitrary common-ancestor expansion.
        CHECK(!covers({root,true},other,edges));
        domains=deduplicate({{child,true},{other,true}},edges);
        CHECK(domains.size()==2);

        } else std::cout << "Audio-domain tests omitted; use --audio-rules\n";
        std::cout << "PASS " << checks << " assertions\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
}


