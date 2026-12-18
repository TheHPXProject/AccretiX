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

#pragma once

#include <cstddef>
#include <vector>

namespace agents {

    // What the result of a simulation depends on
    struct rod
    {
        double left;       // temperature of the left end, at all steps
        double right;      // the same for the right end
        double initial;    // of all points between the ends, at step 0
    };

    // The temperatures of all points at all time steps
    class temperatures
    {
    public:
        static constexpr std::size_t points = 21;
        static constexpr std::size_t steps = 2000;

        double& operator()(std::size_t const point, std::size_t const step)
        {
            return values_[step * points + point];
        }
        double operator()(std::size_t const point, std::size_t const step) const
        {
            return values_[step * points + point];
        }

    private:
        std::vector<double> values_ = std::vector<double>((steps + 1) * points);
    };

    // Always gives the same result for the same rod. Agents rely on that when
    // they move: the new locality can calculate the temperatures again.
    temperatures simulate(rod const& r);
}    // namespace agents
