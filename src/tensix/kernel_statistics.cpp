//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/modules/synchronization.hpp>

#include "tensix/kernel_statistics.hpp"

#include <array>
#include <cstddef>
#include <mutex>

namespace agents::tensix {

    // The mean of the first calls is a plain one; after that each call has
    // this weight, so that the mean follows a change of the load
    constexpr std::size_t plain_mean_calls = 8;
    constexpr double weight = 1.0 / plain_mean_calls;

    kernel_statistics::times kernel_statistics::get(kernel_key const& k) const
    {
        std::lock_guard<hpx::spinlock> l(mtx_);
        auto const it = times_.find(k);
        return it == times_.end() ? times{} : it->second;
    }

    void kernel_statistics::add_time(
        kernel_key const& k, side const s, double const seconds)
    {
        std::lock_guard<hpx::spinlock> l(mtx_);
        times& t = times_[k];
        auto const i = static_cast<std::size_t>(s);

        ++t.calls[i];
        ++t.all;
        double const w = t.calls[i] <= plain_mean_calls ?
            1.0 / static_cast<double>(t.calls[i]) :
            weight;
        t.mean[i] += w * (seconds - t.mean[i]);
    }

    void kernel_statistics::count(side const s, reason const r)
    {
        std::lock_guard<hpx::spinlock> l(mtx_);
        ++counts_[static_cast<std::size_t>(s)][static_cast<std::size_t>(r)];
    }

    std::array<std::array<std::size_t, num_reasons>, 2>
    kernel_statistics::counts() const
    {
        std::lock_guard<hpx::spinlock> l(mtx_);
        return counts_;
    }

    kernel_statistics& this_locality_statistics()
    {
        // one per process, for the whole time it runs
        static kernel_statistics stats;
        return stats;
    }
}    // namespace agents::tensix
