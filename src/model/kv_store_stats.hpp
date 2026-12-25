//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include <hpx/hpx.hpp>

#include <cstddef>
#include <cstdint>

// What of the KV store (kv_store.hpp) is needed without llama.cpp's headers:
// main creates the store, hands its id to the model and reports on it.
// Defined only in a build with ACCRETIX_WITH_LLAMA.

namespace agents {

    // How much the KV store holds
    struct kv_store_stats
    {
        std::size_t sessions = 0;
        std::size_t parts = 0;
        std::size_t payload_bytes = 0;
        std::size_t added = 0;      // parts accepted so far
        std::size_t refused = 0;    // parts refused so far
        std::uint64_t owner = 0;    // the current owner epoch, 0: none yet

        template <typename Archive>
        void serialize(Archive& ar, unsigned)
        {
            // clang-format off
            ar & sessions & parts & payload_bytes & added & refused & owner;
            // clang-format on
        }
    };

    // Creates the KV store on the given locality, with its id managed on
    // locality 0, and returns its id
    hpx::id_type create_kv_store_id(hpx::id_type const& where);

    kv_store_stats get_kv_store_stats(hpx::id_type const& store);
}    // namespace agents
