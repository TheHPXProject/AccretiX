//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The simulation that the agents explore: a heated rod. Both ends keep their
// temperature, and the heat spreads between them from step to step.
//
// It stands in for a real simulation. It is so small (some ten microseconds)
// that its results aren't stored anywhere: they are calculated whenever a
// temperature is needed.
//
// This file is compiled twice: for the CPUs, where the tools call the kernels
// below, and for the Tensix cores, where the program of AccretiX runs them
// (see add_hpx_tensix_program in src/CMakeLists.txt, which makes the program
// of the kernel list at the end of this file). So it is plain C++ that
// a Tensix core can run: no library, no global data, no division of floating
// point numbers (the Tensix cores have no instruction for it), and arguments
// and results of 4 bytes each.
//
// Both sides compute in float, with the same operations in the same order, so
// they give the same bits, and an agent gets the same answer wherever its tools
// run (tests/tensix/rod_kernels_test.cpp checks it). Nothing may reorder the
// operations: no -ffast-math, and no fused multiply-add (-ffp-contract=off on
// both sides). With k = 0.25 fusing would change nothing, as k * x is exact,
// but another k or another kernel would. float is accurate enough: over the
// questions, the answers differ from those in double by at most 0.00001
// degrees, and the questions accept 0.01.

#pragma once

// The kernel list (HPX_TENSIX_KERNELS) needs HPX's module async_tensix, which
// a build without Tensix cores doesn't have. Its header is plain C++, so the
// program for the Tensix cores includes it too.
#if __has_include(<hpx/async_tensix/kernel/kernel_list.hpp>)
#include <hpx/async_tensix/kernel/kernel_list.hpp>
#include <hpx/async_tensix/kernel/zip_ptr.hpp>
#define ACCRETIX_HAVE_KERNEL_LIST
#endif

#include "plate_kernel.hpp"

#include <cstdint>

namespace agents {

    // The size of the simulation that the tools use
    inline constexpr std::uint32_t rod_points = 21;
    inline constexpr std::uint32_t rod_steps = 2000;

    // The most points of a rod on a Tensix core: two arrays of floats on the
    // stack of its program, 8 KB, which the program's own frames share
    inline constexpr std::uint32_t max_rod_points = 512;

    // What the result of a simulation depends on
    struct rod
    {
        float left;       // temperature of the left end, at all steps
        float right;      // the same for the right end
        float initial;    // of all points between the ends, at step 0
    };

    // Runs the simulation of a rod from step 0, and calls visit(step, u) with
    // the temperatures u of all points at each step, until visit returns true
    // or all steps are done. Only two steps are kept at a time: the steps
    // before aren't needed again, and the memory of a Tensix core is small.
    //
    // Always gives the same result for the same rod. Agents rely on that when
    // they move: the new locality can calculate the temperatures again.
    //
    // Points is the size of the rod: rod_points for the tools, more to find
    // out from which size on the Tensix cores are faster than the CPUs (see
    // tests/tensix/rod_crossover.cpp). The operations on each point are the
    // same for every size.
    template <std::uint32_t Points = rod_points, typename Visit>
    void simulate(rod const& r, Visit&& visit)
    {
        static_assert(Points >= 3 && Points <= max_rod_points,
            "a rod has both ends and a point between them, and fits on the "
            "stack of a Tensix core");

        // how fast the heat spreads, the method is stable up to 0.5
        constexpr float k = 0.25f;
        constexpr std::uint32_t last = Points - 1;

        // the given temperatures: both ends at all steps, the rest at step 0
        float u[Points];
        float next[Points];
        u[0] = next[0] = r.left;
        u[last] = next[last] = r.right;
        for (std::uint32_t i = 1; i != last; ++i)
            u[i] = r.initial;

        for (std::uint32_t n = 0;; ++n)
        {
            if (visit(n, static_cast<float const*>(u)) || n == rod_steps)
                return;

            // the usual three-point stencil, each step follows from the last
            // one
            for (std::uint32_t i = 1; i != last; ++i)
                next[i] = u[i] + k * (u[i - 1] - 2.0f * u[i] + u[i + 1]);

            // a loop, not a call of memcpy: the Tensix cores have no library
            for (std::uint32_t i = 1; i != last; ++i)
                u[i] = next[i];
        }
    }

    ///////////////////////////////////////////////////////////////////////////
    // The kernels of the tools. They are function objects whose members are
    // their arguments, as HPX's tensix_executor runs them on a Tensix core;
    // on the CPUs they are called directly.

    // The temperature of a point at a step, for read_value, on a rod of
    // Points points
    template <std::uint32_t Points>
    struct basic_value_at
    {
        rod r;
        std::uint32_t point;    // less than Points
        std::uint32_t step;     // at most rod_steps

        float operator()() const
        {
            float result = 0.0f;
            simulate<Points>(r, [&](std::uint32_t const n, float const* u) {
                if (n != step)
                    return false;
                result = u[point];
                return true;
            });
            return result;
        }
    };

    // The result of first_step
    struct found_step
    {
        std::uint32_t step;
        std::uint32_t found;    // 0 if the point doesn't reach the temperature
    };

    // The first step at which a point has reached a temperature, from below or
    // from above, for find_step, on a rod of Points points
    template <std::uint32_t Points>
    struct basic_first_step
    {
        rod r;
        std::uint32_t point;    // less than Points
        float temperature;

        found_step operator()() const
        {
            found_step result{0, 0};
            bool rising = false;
            simulate<Points>(r, [&](std::uint32_t const n, float const* u) {
                if (n == 0)
                    rising = u[point] <= temperature;
                if (rising ? u[point] >= temperature : u[point] <= temperature)
                {
                    result = {n, 1};
                    return true;
                }
                return false;
            });
            return result;
        }
    };

    // The kernels of the tools, on the rod of the questions
    using value_at = basic_value_at<rod_points>;
    using first_step = basic_first_step<rod_points>;

#if defined(ACCRETIX_HAVE_KERNEL_LIST)
    namespace detail {

        // the pointers of the plate's loop, see plate.hpp
        using in = hpx::tensix::experimental::block_ptr<float const>;
        using plate_points = hpx::tensix::experimental::zip_ptr<
            hpx::tensix::experimental::block_ptr<float>, in, in, in, in, in,
            in>;
    }    // namespace detail

    // The kernels that the program for the Tensix cores serves, and that
    // tensix_executor accepts for this namespace: the tools' two, and value_at
    // on larger rods, for tests/tensix/rod_crossover.cpp, and the loop of the
    // plate. One list for the namespace, so one program: tensix_executor refuses
    // a kernel of agents that isn't in it, at compile time.
    HPX_TENSIX_KERNELS(value_at, first_step, basic_value_at<64>,
        basic_value_at<256>, basic_value_at<max_rod_points>,
        hpx::tensix::experimental::algorithm<hpx::tensix::experimental::
                for_each_element<heat_point, detail::plate_points>>);
#endif
}    // namespace agents
