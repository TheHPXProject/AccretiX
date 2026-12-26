//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>

#include "model/coordinator_script.hpp"
#include "model/model.hpp"
#include "model/plate_script.hpp"
#if defined(ACCRETIX_HAVE_LLAMA)
#include "model/language_model.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::model>, agents_model)
HPX_REGISTER_ACTION(agents::server::model::ask_action, agents_model_ask_action)
HPX_REGISTER_ACTION(agents::server::model::end_action, agents_model_end_action)
HPX_REGISTER_ACTION(agents::server::model::get_requests_action,
    agents_model_get_requests_action)

namespace agents {

    namespace {

        // a number in a question, with or without a fraction
        std::string const number = R"((-?\d+(?:\.\d+)?))";

        // Looks for the expression in the text. Returns the numbers that it
        // contains, or nothing if the text doesn't match.
        std::vector<double> find(
            std::string const& text, std::string const& expression)
        {
            std::smatch m;
            std::vector<double> numbers;
            if (std::regex_search(text, m, std::regex(expression)))
            {
                for (std::size_t i = 1; i != m.size(); ++i)
                    numbers.push_back(std::stod(m[i]));
            }
            return numbers;
        }

        // The script only ever runs one simulation, so it is always number 0.
        tool_call read(double const point, double const step)
        {
            return {"read_value", {0, point, step}};
        }

        // Finds the first step at which the middle has reached a temperature.
        // The middle gets warmer all the time, so each value that is read rules
        // out half of the remaining steps. What is known so far is in the
        // conversation.
        tool_call search(conversation const& c, double const temperature)
        {
            double too_early = -1;        // the last step known to be colder
            double late_enough = 2000;    // the first one known to be warm
            for (step const& s : c.steps)
            {
                if (s.call.name != "read_value")
                    continue;
                double const n = s.call.arguments[2];
                if (s.result >= temperature)
                    late_enough = (std::min) (late_enough, n);
                else
                    too_early = (std::max) (too_early, n);
            }
            if (late_enough - too_early <= 1)
                return {"answer", {late_enough}};
            return read(10, std::floor((too_early + late_enough) / 2));
        }
    }    // namespace

    tool_call choose_next_call(conversation const& c)
    {
        // which kind of agent a question is for
        if (c.kind.name == "router")
        {
            auto const is_about = [&c](char const* what) {
                return c.question.find(what) != std::string::npos;
            };
            if (is_about("rod") && is_about("plate"))
                return {"ask_coordinator_agent", {}};
            return {
                is_about("plate") ? "ask_plate_agent" : "ask_rod_agent", {}};
        }

        if (c.kind.name == "coordinator")
            return choose_next_coordinator_call(c);
        if (c.kind.name == "plate")
            return choose_next_plate_call(c);

        // The first step is the same for all questions: simulate the rod.
        std::string const& q = c.question;
        if (c.steps.empty())
        {
            auto const ends = find(q,
                "left end has " + number + " degrees, the right end " + number);
            auto const initial = find(q, "rest starts at " + number);
            if (ends.size() == 2 && initial.size() == 1)
                return {"run_simulation", {ends[0], ends[1], initial[0]}};
            return {"answer", {0}};    // not a question it knows, gives up
        }

        // The rest depends on the kind of the question. There are three.
        // Number of temperatures read so far, after the simulation:
        std::size_t const reads = c.steps.size() - 1;

        // "What is the temperature of point 10 after 200 steps?"
        if (auto const v =
                find(q, "temperature of point " + number + " after " + number);
            v.size() == 2)
        {
            if (reads == 0)
                return read(v[0], v[1]);
            return {"answer", {c.steps[1].result}};
        }

        // "After 200 steps, how many degrees warmer is point 3 than point 11?"
        if (auto const v = find(q,
                "After " + number + " steps.*point " + number + " than point " +
                    number);
            v.size() == 3)
        {
            if (reads < 2)
                return read(v[1 + reads], v[0]);
            return {"answer", {c.steps[1].result - c.steps[2].result}};
        }

        // "After how many steps does the middle reach 20 degrees?"
        if (auto const v = find(q, "middle reach " + number); v.size() == 1)
            return search(c, v[0]);

        return {"answer", {0}};
    }

    namespace server {

        model::model(std::size_t const places, std::int64_t const think_us)
          : places_(static_cast<std::ptrdiff_t>(places))
          , think_time_(think_us)
        {
        }

        model::model([[maybe_unused]] std::string const& path,
            std::size_t const places, [[maybe_unused]] int const threads,
            [[maybe_unused]] bool const grammar,
            [[maybe_unused]] bool const sessions,
            [[maybe_unused]] std::size_t const kept,
            [[maybe_unused]] std::string const& prefix_stats,
            [[maybe_unused]] bool const kv_unified,
            [[maybe_unused]] std::size_t const kv_cells,
            [[maybe_unused]] hpx::id_type const& kv_store)
          : places_(static_cast<std::ptrdiff_t>(places))
        {
#if defined(ACCRETIX_HAVE_LLAMA)
            language_model_ = std::make_shared<language_model>(path, places,
                threads, grammar, sessions, kept, prefix_stats, kv_unified,
                kv_cells, kv_store);
#else
            throw std::runtime_error(
                "this program is built without llama.cpp, see "
                "ACCRETIX_WITH_LLAMA");
#endif
        }

        model::~model() = default;

        tool_call model::ask(conversation const& c)
        {
            // the place is free again when this function ends, in any way
            places_.acquire();
            auto const release =
                hpx::experimental::scope_exit([this]() { places_.release(); });

            ++requests_;
#if defined(ACCRETIX_HAVE_LLAMA)
            if (language_model_)
                return language_model_->next_call(c);
#endif
            if (think_time_.count() != 0)
                hpx::this_thread::sleep_for(think_time_);
            return choose_next_call(c);
        }

        void model::end([[maybe_unused]] conversation const& c)
        {
#if defined(ACCRETIX_HAVE_LLAMA)
            if (language_model_)
                language_model_->end(c);
#endif
        }

        std::size_t model::get_requests() const
        {
            return requests_;
        }
    }    // namespace server
}    // namespace agents
