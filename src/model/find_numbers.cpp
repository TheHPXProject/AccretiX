//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "model/find_numbers.hpp"

#include <charconv>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <vector>

namespace agents {

    std::vector<double> find_numbers(
        std::string_view const text, std::string_view const pattern)
    {
        std::size_t const size = pattern.find('#');
        std::string_view const start = pattern.substr(0, size);
        for (std::size_t i = text.find(start); i != std::string_view::npos;
            i = text.find(start, i + 1))
        {
            std::vector<double> numbers;
            std::string_view t = text.substr(i + start.size());
            std::string_view p = pattern.substr(start.size());
            while (!p.empty())
            {
                // the number in the place of the #
                double value = 0;
                auto const r =
                    std::from_chars(t.data(), t.data() + t.size(), value);
                if (r.ec != std::errc())
                    break;
                numbers.push_back(value);
                t.remove_prefix(r.ptr - t.data());

                // the text up to the next one
                p.remove_prefix(1);
                std::string_view const next = p.substr(0, p.find('#'));
                if (!t.starts_with(next))
                    break;
                t.remove_prefix(next.size());
                p.remove_prefix(next.size());
            }
            if (p.empty())
                return numbers;
        }
        return {};
    }
}    // namespace agents
