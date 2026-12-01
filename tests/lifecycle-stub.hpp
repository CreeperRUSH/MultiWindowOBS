// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
struct CaptureStats { uint32_t opened,closed,live,peak,wrong_thread,locked_close,cursor_calls,locked_cursor,failure_observed,failed_closed,open_attempts; };
// Only the synthetic test plugin exports this function. No production API.
#ifdef AMWC_LIFECYCLE_STUB
#define AMWC_TEST_EXPORT __declspec(dllexport)
#else
#define AMWC_TEST_EXPORT
#endif
extern "C" AMWC_TEST_EXPORT void amwc_test_capture_stats(CaptureStats *);

extern "C" AMWC_TEST_EXPORT void amwc_test_fail_capture(std::uintptr_t hwnd);
extern "C" AMWC_TEST_EXPORT void amwc_test_freeze_size(std::uintptr_t hwnd);

struct GeometryStats { uint64_t queries; bool waiting; };
extern "C" AMWC_TEST_EXPORT void amwc_test_pause_geometry(bool);
extern "C" AMWC_TEST_EXPORT void amwc_test_geometry_stats(GeometryStats *);

extern "C" AMWC_TEST_EXPORT void amwc_test_empty_frames(std::uintptr_t hwnd);
extern "C" AMWC_TEST_EXPORT void amwc_test_reject_open(bool reject);

struct RecoveryBurstStats { uint32_t closed,max_per_frame; uint64_t max_frame_ms; };
extern "C" AMWC_TEST_EXPORT void amwc_test_recovery_burst(uint32_t delay_ms);
extern "C" AMWC_TEST_EXPORT void amwc_test_recovery_burst_stats(RecoveryBurstStats *);

struct PropertyQueryStats { uint64_t enumerations,geometry_queries; };
extern "C" AMWC_TEST_EXPORT void amwc_test_property_stats(PropertyQueryStats *);

extern "C" AMWC_TEST_EXPORT void amwc_test_late_size(std::uintptr_t hwnd);
