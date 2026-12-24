//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Synthetic parts of the model's KV cache in llama.cpp's part format, for the
// tests of the KV store. Their KV bytes depend on the position and the token,
// so a part of another history differs.

#pragma once

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string>
#include <vector>

namespace synthetic {

    inline session_kv_layout layout()
    {
        session_kv_layout l;
        l.n_layer = 2;
        l.n_head_kv = 1;
        l.head_dim_k = 4;
        l.head_dim_v = 4;
        l.k_type = 1;    // GGML_TYPE_F16
        l.v_type = 1;
        return l;
    }

    // The part [from, to) of a session whose tokens are `tokens`, as the
    // engine would send it
    inline session_part make_part(std::vector<llama_token> const& tokens,
        std::uint32_t from, std::uint32_t to, std::string const& id = "s",
        std::uint64_t model = 7, session_kv_layout l = layout())
    {
        session_part p;
        p.header.session_id = id;
        p.header.from = from;
        p.header.to = to;
        p.header.model_id = model;
        p.header.layout = l;
        p.header.prefix_hash = session_tokens_hash(tokens.data(), from);
        auto const put = [&](void const* data, std::size_t n) {
            auto const* b = static_cast<std::uint8_t const*>(data);
            p.payload.insert(p.payload.end(), b, b + n);
        };
        put(tokens.data() + from, 4 * std::size_t(to - from));
        std::size_t const row = l.k_row_bytes();
        std::size_t const v_pos = l.v_pos_bytes();
        for (std::uint32_t layer = 0; layer != l.n_layer; ++layer)
        {
            for (std::size_t n : {row, v_pos})
            {
                for (std::uint32_t pos = from; pos != to; ++pos)
                {
                    for (std::size_t b = 0; b != n; ++b)
                    {
                        auto const v = static_cast<std::uint8_t>(layer * 31 +
                            pos * 7 + b * 3 + n * 101 +
                            static_cast<std::uint32_t>(tokens[pos]));
                        p.payload.push_back(v);
                    }
                }
            }
        }
        session_part_seal(p);
        return p;
    }

    inline std::vector<llama_token> make_tokens(
        std::size_t n, llama_token first)
    {
        std::vector<llama_token> t(n);
        std::iota(t.begin(), t.end(), first);
        return t;
    }

}    // namespace synthetic
