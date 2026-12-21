//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The calculation for each point of the heated plate (see plate.hpp). Compiled
// for the CPUs and for the Tensix cores, so it is plain C++, with the same rules
// as simulation.hpp.

#pragma once

#include <cstdint>

namespace agents {

    // The next temperature of a point, for hpx::for_each over a zip_iterator:
    // next, the five points of the stencil (the point itself, north, south,
    // west, east), and how fast the heat spreads, 0 for the points of the edges.
    //
    // get has no namespace, as the tuple has another type on the Tensix cores.
    struct heat_point
    {
        template <typename Tuple>
        void operator()(Tuple&& t) const
        {
            auto const& u = get<1>(t);
            get<0>(t) = u +
                get<6>(t) *
                    (get<2>(t) + get<3>(t) + get<4>(t) + get<5>(t) - 4.0f * u);
        }
    };
}    // namespace agents
