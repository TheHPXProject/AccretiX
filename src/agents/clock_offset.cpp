//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#if defined(HPX_HAVE_TRACY)
#include <hpx/modules/tracy.hpp>
#endif

#include "agents/clock_offset.hpp"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>

namespace agents::detail {

    std::int64_t steady_now()
    {
        return steady_now_ns();
    }
}    // namespace agents::detail

HPX_PLAIN_ACTION(agents::detail::steady_now, agents_steady_now_action)

namespace agents {

    std::int64_t steady_now_ns() noexcept
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    clock_offset measure_clock_offset(std::size_t const rounds)
    {
        if (hpx::get_locality_id() == 0)
            return {};

        hpx::id_type const root = hpx::find_root_locality();
        clock_offset best{0, (std::numeric_limits<std::int64_t>::max)()};
        for (std::size_t i = 0; i != rounds; ++i)
        {
            std::int64_t const sent = steady_now_ns();
            std::int64_t const there =
                hpx::async<agents_steady_now_action>(root).get();
            std::int64_t const back = steady_now_ns();
            if (back - sent < best.round_trip_ns)
            {
                best = {there - (sent + (back - sent) / 2), back - sent};
            }
        }
        return best;
    }

    void record_clock_offset([[maybe_unused]] clock_offset const& offset)
    {
#if defined(HPX_HAVE_TRACY)
        // The steady clock is read last, right before Tracy takes its own time
        // of the message
        char buffer[160];
        int const length = std::snprintf(buffer, sizeof(buffer),
            "accretix.clock locality=%u offset_ns=%lld round_trip_ns=%lld "
            "steady_ns=",
            hpx::get_locality_id(), static_cast<long long>(offset.offset_ns),
            static_cast<long long>(offset.round_trip_ns));
        if (length < 0 || static_cast<std::size_t>(length) >= sizeof(buffer))
            return;

        auto const [end, error] = std::to_chars(
            buffer + length, buffer + sizeof(buffer), steady_now_ns());
        if (error == std::errc())
            hpx::tracy::message(buffer, end - buffer, 0);
#endif
    }

    void record_clock_offset_for_tracy()
    {
#if defined(HPX_HAVE_TRACY)
        // Locality 0 may be lost meanwhile; then there is nothing to line up
        clock_offset offset;
        try
        {
            offset = measure_clock_offset();
        }
        catch (std::exception const&)
        {
            return;
        }
        record_clock_offset(offset);
        hpx::register_shutdown_function(
            [offset] { record_clock_offset(offset); });
#endif
    }
}    // namespace agents
