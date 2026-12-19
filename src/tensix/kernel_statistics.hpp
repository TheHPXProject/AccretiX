//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The times and counts of the calls of kernels on this locality, by the side
// they ran on: the CPUs of the node (on a card, its X280 cores), or a Tensix
// core. choosing_executor decides with them where the next call runs.
//
// A kernel is a function object that HPX's module async_tensix can run on a
// Tensix core (hpx::tensix::experimental::is_call_kernel_v), compiled for both
// sides from one source (add_hpx_tensix_program). Both compute the same bits
// if the function object computes in float with the same operations in the
// same order, so where it runs changes only the time.
//
// A kernel may estimate its work, in any unit, with a member
//
//     std::uint64_t work() const;
//
// Calls within a factor of 2 of work are then measured together, so that a
// kernel can run on the CPUs for small sizes and on the Tensix cores for large
// ones. Without it, all calls of a kernel are measured together.

#pragma once

#include <hpx/modules/async_tensix.hpp>
#include <hpx/modules/synchronization.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>

namespace agents::tensix {

    enum class side
    {
        cpus,
        tensix,
    };

    // Why a call ran where it ran, for the counts
    enum class reason
    {
        measured,    // the faster side so far
        trying,      // the other side, to measure it
        no_cores,    // chose the Tensix side, but has no cores
        failed,      // failed on the Tensix side, ran on the CPUs
        forced,      // the Tensix side, as the application asked for it
    };
    inline constexpr std::size_t num_reasons = 5;

    // A kernel of a program, and a size of its work: what the times are kept
    // for
    struct kernel_key
    {
        std::uint64_t program = 0;    // hpx::tensix::experimental::program::id
        std::uint32_t kernel = 0;     // call_kernel<F>::operation
        std::uint32_t size = 0;       // 0 without an estimate, else log2 + 1

        friend auto operator<=>(kernel_key const&, kernel_key const&) = default;
    };

    // The times and counts of all calls of kernels on this locality
    class kernel_statistics
    {
    public:
        struct times
        {
            // the mean time of a call on each side, in seconds, and the
            // number of calls it is taken from (with exponential weights after
            // the first ones, so that it follows changes)
            std::array<double, 2> mean{};
            std::array<std::size_t, 2> calls{};

            // all measured calls of this kernel and size
            std::size_t all = 0;
        };

        times get(kernel_key const& k) const;
        void add_time(kernel_key const& k, side s, double seconds);
        void count(side s, reason r);

        // calls in all, [side][reason]
        std::array<std::array<std::size_t, num_reasons>, 2> counts() const;

    private:
        mutable hpx::spinlock mtx_;
        std::map<kernel_key, times> times_;
        std::array<std::array<std::size_t, num_reasons>, 2> counts_{};
    };

    // The statistics of this locality
    kernel_statistics& this_locality_statistics();

    namespace detail {

        // The estimate of the work of a call, or 0 if the kernel has none
        template <typename F>
        std::uint64_t work_of(F const& f)
        {
            if constexpr (requires { f.work(); })
                return static_cast<std::uint64_t>(f.work());
            else
                return 0;
        }

        // calls within a factor of 2 of work are measured together
        inline std::uint32_t size_of(std::uint64_t const work) noexcept
        {
            return work == 0 ? 0 :
                               static_cast<std::uint32_t>(std::bit_width(work));
        }

        template <typename F>
        kernel_key key_of(std::uint64_t const program, F const& f)
        {
            return {program,
                hpx::tensix::experimental::call_kernel<F>::operation,
                size_of(work_of(f))};
        }

        inline double seconds_since(
            std::chrono::steady_clock::time_point const start)
        {
            return std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start)
                .count();
        }
    }    // namespace detail
}    // namespace agents::tensix
