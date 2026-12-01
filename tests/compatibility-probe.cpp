// SPDX-License-Identifier: GPL-2.0-or-later
// Load/registration and current settings roundtrip. No graphics or audio capture is started.
#include <obs-module.h>
#include "amwc-version.hpp"
#include <windows.h>
#include <iostream>
#include <string>
static bool controls_match(obs_source_t *source) {
    return (obs_source_get_output_flags(source)&OBS_SOURCE_AUDIO) && obs_source_muted(source) &&
        obs_source_get_volume(source)==0.25f && obs_source_get_audio_mixers(source)==18 &&
        obs_source_get_sync_offset(source)==123000000 &&
        !obs_source_get_monitoring_enabled(source);
}
int main(int argc,char **argv) {
    if(argc!=4) return 2;
    std::cout<<std::unitbuf;
    const std::string root=argv[1],expect=argv[3];
    if(expect!="ready" && expect!="missing" && expect!="missing-export") return 2;
    SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    if(!obs_startup("en-US",nullptr,nullptr)) return 3;
    // This probe has a single control thread. Run post-load with the same UI-thread
    // marker used by OBS so an accidental modal startup warning cannot pass headlessly.
    obs_set_ui_task_handler([](obs_task_t task, void *param, bool) { task(param); });
    if (!obs_in_task_thread(OBS_TASK_UI)) { obs_shutdown(); return 16; }
    std::cout<<"HOST "<<obs_get_version_string()<<" SDK " AMWC_OBS_TAG "\n";
    int result=0;
    obs_module_t *module=nullptr; obs_source_t *source=nullptr;
    if(obs_open_module(&module,argv[2],".")!=MODULE_SUCCESS || !obs_init_module(module)) result=4;
    else {
        obs_post_load_modules();
        auto settings=obs_data_create(); obs_data_set_bool(settings,"audio_enabled",false);
        obs_data_set_int(settings,"capture_method",1); obs_data_set_bool(settings,"force_sdr",true);
        source=obs_source_create_private("application_multiwindow_capture","compatibility-probe",settings); obs_data_release(settings);
        if(!source) result=5;
        else {
            obs_source_set_muted(source,true); obs_source_set_volume(source,0.25f);
            obs_source_set_audio_mixers(source,18); obs_source_set_sync_offset(source,123000000);
            obs_source_load(source);
            if(!controls_match(source)) result=9;
            if(!result) std::cout<<"PASS standard mixer controls retained through source load\n";
            auto props=obs_source_properties(source);
            auto status=obs_properties_get(props,"status");
            std::string text=status?obs_property_long_description(status):"";
            const char *required=expect=="ready"?"视频组件接口已找到":expect=="missing"?"组件缺失":"缺少必需接口：winrt_capture_width";
            if(text.find(required)==std::string::npos) result=6;
            if(text.find("未经验证")!=std::string::npos || text.find("尚未经过")!=std::string::npos) result=15;
            std::cout<<"STATUS "<<text<<"\n";
            auto retained=obs_source_get_settings(source);
            const auto mode=obs_properties_get(props,"target_mode"),priority=obs_properties_get(props,"match_priority");
            if(!mode || !priority || !obs_properties_get(props,"capture_cursor") || obs_data_get_bool(retained,"capture_cursor") ||
               obs_data_has_user_value(retained,"config_version") || obs_data_has_default_value(retained,"config_version") ||
               !obs_property_visible(obs_properties_get(props,"target_runtime")) ||
               obs_property_visible(obs_properties_get(props,"path"))) result=10;
            obs_data_set_int(retained,"target_mode",1); obs_property_modified(mode,retained);
            if(obs_property_visible(obs_properties_get(props,"target_runtime")) || !obs_property_visible(obs_properties_get(props,"path"))) result=11;
            obs_data_set_int(retained,"match_priority",2); obs_property_modified(priority,retained);
            if(obs_property_enabled(obs_properties_get(props,"window_class"))) result=12;
            obs_data_release(retained);
            if(!result) std::cout<<"PASS cursor default and matching property visibility/priority\n";
            obs_properties_destroy(props);
            obs_audio_info audio{}; if(obs_get_audio_info(&audio)) result=7;
            auto saved=obs_save_source(source);
            auto serialized=saved?obs_data_create_from_json(obs_data_get_json(saved)):nullptr;
            obs_data_release(saved);
            if(!serialized) result=8;
            else {
                obs_source_release(source); source=nullptr;
                obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
                if(expect=="missing") {
                    // A saved collection may carry an obsolete setting. Its value must not gate loading.
                    auto old_settings=obs_data_get_obj(serialized,"settings");
                    if(!old_settings) result=8;
                    else obs_data_set_int(old_settings,"config_version",999);
                    obs_data_release(old_settings);
                }
                source=obs_load_source(serialized); obs_data_release(serialized);
                if(!source) result=13;
                else {
                    obs_source_load(source);
                    auto restored=obs_source_get_settings(source);
                    if(!controls_match(source) ||
                       obs_data_get_int(restored,"target_mode")!=1 || obs_data_get_int(restored,"match_priority")!=2 ||
                       obs_data_get_int(restored,"capture_method")!=1 || !obs_data_get_bool(restored,"force_sdr") ||
                       obs_data_get_bool(restored,"audio_enabled") || obs_data_has_user_value(restored,"target_runtime")) result=14;
                    obs_data_release(restored);
                    if(!result) std::cout<<"PASS current settings and standard mute/volume/tracks/sync/monitoring-off JSON roundtrip\n";
                }
            }
        }
    }
    if(source) obs_source_release(source);
    obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
    obs_shutdown();
    std::cout<<(result?"FAIL ":"PASS ")<<"load, source registration, settings retention, status, deletion; "<<expect<<"; audio not initialized\n";
    return result;
}
