//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "model/plate_script.hpp"

#include "model/find_numbers.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace agents {

    tool_call choose_next_plate_call(conversation const& c)
    {
        std::string const& q = c.question;
        if (c.steps.empty())
        {
            auto const size = find_numbers(q, "plate has # x # points");
            auto const t = find_numbers(q,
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
                find_numbers(q, "temperature at row #, column # after # steps");
            v.size() == 3)
        {
            if (calls == 0)
                return {"read_value", {0, v[0], v[1], v[2]}};
            return {"answer", {last}};
        }

        // "After 200 steps, how many degrees warmer is row 5, column 10 than
        // row 20, column 10?"
        if (auto const v = find_numbers(q,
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
        if (auto const v =
                find_numbers(q, "does row #, column # reach # degrees");
            v.size() == 3)
        {
            if (calls == 0)
                return {"find_step", {0, v[0], v[1], v[2]}};
            return {"answer", {last}};
        }

        return {"answer", {0}};
    }
}    // namespace agents
