//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "model/plate_script.hpp"

#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace agents {

    namespace {

        // Returns the numbers in the place of each # of the pattern, or nothing
        // if the text doesn't have it.
        //
        // This isn't an std::regex: that of libstdc++ calls itself for each
        // character, and questions as long as these overflow the stack of an
        // HPX thread.
        std::vector<double> find(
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
    }    // namespace

    tool_call choose_next_plate_call(conversation const& c)
    {
        std::string const& q = c.question;
        if (c.steps.empty())
        {
            auto const size = find(q, "plate has # x # points");
            auto const t = find(q,
                "upper edge has # degrees, the lower edge #, the left edge # "
                "and the right edge #, and the rest starts at #");
            if (size.size() == 2 && t.size() == 5)
            {
                return {
                    "run_simulation", {t[0], t[1], t[2], t[3], t[4], size[0]}};
            }
            return {"answer", {0}};    // not a question it knows, gives up
        }

        // the results of the calls so far; there is one simulation, number 0
        std::size_t const calls = c.steps.size() - 1;
        double const last = c.steps.back().result;

        // "What is the temperature at row 5, column 10 after 200 steps?"
        if (auto const v =
                find(q, "temperature at row #, column # after # steps");
            v.size() == 3)
        {
            if (calls == 0)
                return {"read_value", {0, v[0], v[1], v[2]}};
            return {"answer", {last}};
        }

        // "After 200 steps, how many degrees warmer is row 5, column 10 than
        // row 20, column 10?"
        if (auto const v = find(q,
                "After # steps, how many degrees warmer is row #, column # "
                "than row #, column #");
            v.size() == 5)
        {
            if (calls < 2)
            {
                return {"read_value",
                    {0, v[1 + 2 * calls], v[2 + 2 * calls], v[0]}};
            }
            return {"answer", {c.steps[1].result - last}};
        }

        // "After how many steps does row 5, column 10 reach 20 degrees?"
        if (auto const v = find(q, "does row #, column # reach # degrees");
            v.size() == 3)
        {
            if (calls == 0)
                return {"find_step", {0, v[0], v[1], v[2]}};
            return {"answer", {last}};
        }

        return {"answer", {0}};
    }
}    // namespace agents
