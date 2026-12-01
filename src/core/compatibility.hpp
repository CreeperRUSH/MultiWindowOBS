// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "amwc-version.hpp"

namespace amwc {
// The manifest requires a non-empty reason for every confirmed incompatibility.
template<std::size_t N>
constexpr std::string_view incompatible_capture_reason(
    std::string_view host, const std::array<IncompatibleCaptureVersion, N> &records)
{
    for (const auto &record : records) {
        if (record.version == host)
            return record.reason;
    }
    return {};
}
}
