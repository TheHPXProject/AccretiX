//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Each locality's Tracy recording counts from its own start. A message with the
// offset of this locality's steady clock to that of locality 0 lets
// tools/tracy_merge put the recordings of all localities on one timeline.

#pragma once

#include "agents/export_definitions.hpp"

#include <cstddef>
#include <cstdint>

namespace agents {

    // Locality 0's steady clock minus this locality's, with the round trip it
    // was measured with: the error is at most half of it if the trips to and
    // from locality 0 take the same time. Both are 0 on locality 0.
    struct clock_offset
    {
        std::int64_t offset_ns = 0;
        std::int64_t round_trip_ns = 0;

        template <typename Archive>
        void serialize(Archive& ar, unsigned)
        {
            ar & offset_ns & round_trip_ns;
        }
    };

    // std::chrono::steady_clock, in nanoseconds
    ACCRETIX_EXPORT std::int64_t steady_now_ns() noexcept;

    // Asks locality 0 for its clock so many times, and keeps the answer with
    // the shortest round trip
    ACCRETIX_EXPORT clock_offset measure_clock_offset(std::size_t rounds = 16);

    // Writes the offset into this locality's recording, a message that
    // tools/tracy_merge reads; nothing without Tracy, or if nobody records
    ACCRETIX_EXPORT void record_clock_offset(clock_offset const& offset);

    // Measures the offset once with Tracy and records it now and at the end of
    // a shutdown, which tells how far Tracy's clock and the steady clock drift
    // apart. Doesn't measure without Tracy.
    ACCRETIX_EXPORT void record_clock_offset_for_tracy();
}    // namespace agents
