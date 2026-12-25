//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// A vector for data that is written right after the vector grows: the bytes of
// a saved state, or values that come from another locality.
//
// Its allocator default-initializes the elements resize() adds, instead of
// value-initializing them: for a trivial type such as char, float or double it
// leaves the memory as it is, where std::vector zeroes it. That matters where
// HPX grows a vector and then writes over it:
// - HPX's vector deserialization resizes the vector it receives into to the
//   received size, then copies the data in;
// - an output archive resizes the vector it writes into each time it grows.
// With std::vector both zero every byte first. For 1 MB messages from the host
// to a node of the card, that memset was 14% of the node's time, and without
// it the parcelport ran as fast as with serialize_buffer.
//
// Use std::vector where elements are read before they are written.

#pragma once

#include <hpx/allocator_support/default_init_allocator.hpp>

#include <vector>

namespace agents {

    template <typename T>
    using buffer = std::vector<T, hpx::util::default_init_allocator<T>>;
}    // namespace agents
