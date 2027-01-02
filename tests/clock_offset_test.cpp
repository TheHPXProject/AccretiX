//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The offset of a locality's clock to that of locality 0 (agents/clock_offset):
// 0 on locality 0. The localities of the test share a machine and its steady
// clock, so locality 0's time lies within each round trip, and the offset can't
// be more than half of the shortest one.

#include <hpx/hpx.hpp>
#include <hpx/hpx_main.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/clock_offset.hpp"

#include <cstdint>
#include <cstdlib>

namespace {

    agents::clock_offset measure()
    {
        agents::clock_offset const offset = agents::measure_clock_offset();
        agents::record_clock_offset(offset);
        return offset;
    }
}    // namespace

HPX_PLAIN_ACTION(measure, measure_action)

int main()
{
    // the other localities only answer
    if (hpx::get_locality_id() != 0)
        return hpx::util::report_errors();

    agents::clock_offset const here = measure();
    HPX_TEST_EQ(here.offset_ns, std::int64_t(0));
    HPX_TEST_EQ(here.round_trip_ns, std::int64_t(0));

    for (hpx::id_type const& where : hpx::find_remote_localities())
    {
        agents::clock_offset const there =
            hpx::async<measure_action>(where).get();
        HPX_TEST_LT(std::int64_t(0), there.round_trip_ns);
        HPX_TEST_LTE(std::llabs(there.offset_ns), there.round_trip_ns / 2 + 1);
    }
    return hpx::util::report_errors();
}
