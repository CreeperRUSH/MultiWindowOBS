// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "audio/binding.hpp"
#include <obs.h>
#include <string>
namespace amwc {
constexpr const char *audio_source_id="wasapi_process_output_capture";
struct AudioControls { bool enabled=false, include_tree=false; };
struct AudioForwarding;
struct AudioCreation;
struct AudioSyncChange;
class AudioRouter {
public:
    explicit AudioRouter(obs_source_t *parent);
    ~AudioRouter();
    AudioRouter(const AudioRouter &)=delete;
    AudioRouter &operator=(const AudioRouter &)=delete;
    void configure(AudioControls controls);
    void reconcile(std::shared_ptr<AudioLease> lease);
    void clear();
    obs_source_t *scene_source() const { return obs_scene_get_source(scene); }
    std::string status() const;
private:
    // One built-in source covers the matched tree. Additional windows and
    // descendants never create overlapping audio captures.
    obs_source_t *parent;
    obs_scene_t *scene{};
    obs_source_t *child{};
    obs_sceneitem_t *item{};
    std::shared_ptr<AudioLease> current;
    std::shared_ptr<AudioForwarding> forwarding, retiring;
    std::shared_ptr<AudioCreation> pending;
    AudioControls controls;
    std::unique_ptr<AudioSyncChange> sync;
    int64_t applied_sync_offset=0;
    uint64_t sync_resume_after=0;
    bool sync_reconnect_wait=false;
    std::string reason="应用音频已关闭";
    uint64_t next_retry=0;
    unsigned creation_failures=0;
    std::weak_ptr<AudioLease> attempt_lease;
};
}
