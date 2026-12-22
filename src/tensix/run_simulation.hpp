//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Runs a whole simulation, a sequence of parallel algorithms on the same data,
// on the CPUs of the node or on a Tensix core.
//
// This is choosing_executor for more than one kernel: the data stays on one
// side, so the side is chosen once, by the same hints and the same statistics.
// The time is that of everything that the choice costs: taking the core, copying
// the data, and all steps.

#pragma once

#include <hpx/execution.hpp>
#include <hpx/modules/async_tensix.hpp>
#include <hpx/modules/compute_local.hpp>
#include <hpx/modules/tensix_algorithms.hpp>

#include "tensix/choosing_executor.hpp"
#include "tensix/kernel_statistics.hpp"

#include <chrono>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace agents::tensix {

    // The simulation is a function object like those of tools/plate.hpp. It is
    // called with an execution policy and a function that makes a vector for it
    // of a std::vector<float>, and has
    //
    //     static constexpr std::uint32_t number;    // small, one for each type
    //     std::uint64_t work() const;
    //
    // It takes a core from the pool of this locality and gives it back at the
    // end. Without a free core it runs on the CPUs. If the Tensix side fails,
    // the pool doesn't hand out that core again, and the simulation runs again
    // on the CPUs, from its beginning.
    //
    // \param p     has the kernels of the simulation
    // \param cpus  runs it on the CPUs
    template <typename Simulation, typename Cpus, typename Hint = measured_hint>
    auto run_simulation(hpx::tensix::experimental::program const& p,
        Simulation const& s, Cpus const& cpus, Hint const& hint = {})
    {
        namespace htx = hpx::tensix::experimental;
        using result_type = std::decay_t<decltype(cpus(s))>;

        // the numbers of kernels have their highest bit set
        static_assert(Simulation::number < 0x80000000);
        kernel_key const key{
            p.id, Simulation::number, detail::size_of(s.work())};

        kernel_statistics& stats = this_locality_statistics();
        choice c = hint(stats.get(key));
        auto start = std::chrono::steady_clock::now();

        auto const done = [&](result_type const& r) {
            // the time after a failure would count for the CPUs
            if (c.why != reason::failed)
                stats.add_time(key, c.where, detail::seconds_since(start));
            stats.count(c.where, c.why);
            return ran<result_type>{r, c};
        };

        if (c.where == side::tensix)
        {
            auto const pool = htx::get_local_pool();
            htx::leased_targets cores;
            if (pool)
                cores = pool->acquire(p);

            if (cores.targets.empty())
            {
                c = {side::cpus, reason::no_cores};
                start = std::chrono::steady_clock::now();
            }
            else
            {
                try
                {
                    auto const policy =
                        hpx::execution::par.on(htx::tensix_executor(cores));
                    using allocator = htx::block_allocator<float>;
                    return done(s(policy, [&](std::vector<float> const& v) {
                        return hpx::compute::vector<float, allocator>(
                            v.begin(), v.end(), allocator(policy));
                    }));
                }
                catch (...)
                {
                    c = {side::cpus, reason::failed};
                }

                // not in the handler, which must not suspend its thread
                pool->retire(cores);
            }
        }
        return done(cpus(s));
    }
}    // namespace agents::tensix
