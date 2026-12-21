//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "model/coordinator_script.hpp"

#include "model/find_numbers.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace agents {

    namespace {

        // a number of a question, all of which are whole
        std::string text(double const value)
        {
            return std::to_string(std::lround(value));
        }

        std::string rod_reads(double const point, double const step)
        {
            return "What is the temperature of point " + text(point) +
                " after " + text(step) + " steps?";
        }

        std::string plate_reads(
            double const row, double const column, double const step)
        {
            return "What is the temperature at row " + text(row) + ", column " +
                text(column) + " after " + text(step) + " steps?";
        }
    }    // namespace

    tool_call choose_next_coordinator_call(conversation const& c)
    {
        // "A rod has ... starts at 0. A plate has ... starts at 20. <question>"
        std::string const& q = c.question;
        std::string const last = "the rest starts at ";
        std::size_t const plate = q.find("A plate has");
        std::size_t const end = q.rfind(last);
        if (plate == std::string::npos || end == std::string::npos)
            return {"answer", {0}};
        std::size_t const question = q.find(". ", end) + 2;

        std::string ask_rod = q.substr(0, plate);
        std::string ask_plate = q.substr(plate, question - plate);

        // "After 200 steps, how many degrees warmer is point 5 of the rod than
        // row 5, column 10 of the plate?"
        if (auto const v = find_numbers(q,
                "After # steps, how many degrees warmer is point # of the rod "
                "than row #, column # of the plate");
            v.size() == 4)
        {
            ask_rod += rod_reads(v[1], v[0]);
            ask_plate += plate_reads(v[2], v[3], v[0]);
        }
        // "How many degrees warmer is point 5 of the rod after 200 steps than
        // row 5, column 10 of the plate after 100 steps?"
        else if (auto const w = find_numbers(q,
                     "warmer is point # of the rod after # steps than row #, "
                     "column # of the plate after # steps");
            w.size() == 5)
        {
            ask_rod += rod_reads(w[0], w[1]);
            ask_plate += plate_reads(w[2], w[3], w[4]);
        }
        // "How many steps later does the middle of the rod reach 20 degrees
        // than row 5, column 10 of the plate?"
        else if (auto const t = find_numbers(q,
                     "later does the middle of the rod reach # degrees than "
                     "row #, column # of the plate");
            t.size() == 3)
        {
            ask_rod += "After how many steps does the middle reach " +
                text(t[0]) + " degrees?";
            ask_plate += "After how many steps does row " + text(t[1]) +
                ", column " + text(t[2]) + " reach " + text(t[0]) + " degrees?";
        }
        else
        {
            return {"answer", {0}};
        }

        switch (c.steps.size())
        {
        case 0:
            return {"ask_rod_agent", {}, {ask_rod}};
        case 1:
            return {"ask_plate_agent", {}, {ask_plate}};
        default:
            return {"answer", {c.steps[0].result - c.steps[1].result}};
        }
    }
}    // namespace agents
