//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "tools/simulation.hpp"

#include <cstddef>

namespace agents {

    temperatures simulate(rod const& r)
    {
        // how fast the heat spreads, the method is stable up to 0.5
        constexpr double k = 0.25;
        constexpr std::size_t last = temperatures::points - 1;

        // the given temperatures: both ends at all steps, the rest at step 0
        temperatures u;
        for (std::size_t n = 0; n <= temperatures::steps; ++n)
        {
            u(0, n) = r.left;
            u(last, n) = r.right;
        }
        for (std::size_t i = 1; i != last; ++i)
            u(i, 0) = r.initial;

        // the usual three-point stencil, each step follows from the last one
        for (std::size_t n = 0; n != temperatures::steps; ++n)
        {
            for (std::size_t i = 1; i != last; ++i)
            {
                u(i, n + 1) =
                    u(i, n) + k * (u(i - 1, n) - 2 * u(i, n) + u(i + 1, n));
            }
        }
        return u;
    }
}    // namespace agents
