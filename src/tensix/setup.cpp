//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/modules/async_tensix.hpp>

#include "tensix/setup.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace agents::tensix {

    namespace htx = hpx::tensix::experimental;

    namespace {

        // The settings of this locality, written once by start_locality
        // before any agent runs here
        std::atomic<bool> force{false};
        std::string where_text = "off";
        std::chrono::steady_clock::time_point pool_start;

        // The columns of the Tensix cores, in translated coordinates. Each of
        // the four nodes of a card takes three of them, 30 cores: then no node
        // takes a core of another, and nothing has to be arranged across the
        // card. All rows of a column are tried before the next column.
        constexpr std::array<unsigned, 12> columns = {
            1, 2, 3, 4, 5, 6, 7, 10, 11, 12, 13, 14};
        constexpr unsigned first_row = 2;
        constexpr unsigned last_row = 11;

        std::vector<std::pair<unsigned, unsigned>> share_of(
            std::size_t const node)
        {
            std::vector<std::pair<unsigned, unsigned>> share;
            for (std::size_t c = 3 * node; c != 3 * node + 3; ++c)
            {
                for (unsigned y = first_row; y <= last_row; ++y)
                    share.emplace_back(columns[c], y);
            }
            return share;
        }

        // --tensix-node: the number of a node, or auto, for which this returns
        // nothing. Checked also where it isn't used, so that a mistake shows
        // up before the run on the card.
        std::optional<std::size_t> parse_node(std::string const& value)
        {
            if (value == "auto")
                return std::nullopt;
            if (value.size() == 1 && value[0] >= '0' && value[0] <= '3')
                return static_cast<std::size_t>(value[0] - '0');
            throw std::invalid_argument(
                "--tensix-node: 0 to 3 or auto, not " + value);
        }

        // --tensix: card, off, or ttsim=<libttsim_bh.so>, each with an
        // optional ",always"
        htx::pool_options parse(std::string value, std::size_t const cores,
            std::optional<std::size_t> const node)
        {
            std::string const always = ",always";
            if (value.size() > always.size() &&
                value.compare(
                    value.size() - always.size(), always.size(), always) == 0)
            {
                force.store(true, std::memory_order_relaxed);
                value.resize(value.size() - always.size());
            }

            htx::pool_options options;
            options.max_cores = cores;
            if (value == "card")
            {
                options.where = htx::pool_options::kind::card;
            }
            else if (value.rfind("ttsim=", 0) == 0)
            {
                options.where = htx::pool_options::kind::ttsim;
                options.ttsim_library = value.substr(6);
            }
            else if (value != "off")
            {
                throw std::invalid_argument(
                    "--tensix: card, off or ttsim=<libttsim_bh.so>, not " +
                    value);
            }

            // Which node this is, only the card can tell, and only a locality
            // on it can ask: every locality does so for itself, also if the
            // host started it. card_node throws elsewhere. A simulated card
            // belongs to one locality, so any share will do there.
            if (options.where == htx::pool_options::kind::card)
                options.share = share_of(node ? *node : htx::card_node());
            else
                options.share = share_of(node.value_or(0));
            return options;
        }

        // What the hub asks every locality for at the end
        pool_report local_pool_report()
        {
            pool_report r;
            r.locality = hpx::get_locality_id();
            r.where = where_text;
            if (auto const pool = htx::get_local_pool())
            {
                htx::pool_counts const c = pool->counts();
                r.cores = c.cores;
                r.leases = c.leases;
                r.loads = c.loads;
                r.refused = c.refused;
                r.retired = c.retired;
                r.leased_seconds = c.leased_seconds;
                r.kernel_cycles = c.kernel_cycles;
                r.seconds = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - pool_start)
                                .count();
            }
            return r;
        }
    }    // namespace
}    // namespace agents::tensix

HPX_PLAIN_ACTION(
    agents::tensix::local_pool_report, agents_tensix_local_pool_report_action)

namespace agents::tensix {

    hpx::program_options::options_description command_line_options()
    {
        using namespace hpx::program_options;

        // The card only on its nodes: elsewhere card_memory refuses, and the
        // simulator has to be asked for
#if defined(__riscv)
        char const* const default_cores = "card";
#else
        char const* const default_cores = "off";
#endif

        options_description desc("Tensix cores");

        // clang-format off
        desc.add_options()
            ("tensix", value<std::string>()->default_value(default_cores),
             "the Tensix cores of the tools' kernels: card (the card this "
             "Linux runs on, the default on its nodes), ttsim=<libttsim_bh.so> "
             "(a simulated card for each locality), or off (the default "
             "elsewhere); with \",always\" every call runs on the Tensix side, "
             "otherwise on the faster side so far")
            ("tensix-cores", value<std::size_t>()->default_value(4),
             "the most Tensix cores the pool of a locality takes at a time; "
             "on the card at most 4, the number of free windows")
            ("tensix-node", value<std::string>()->default_value("auto"),
             "the node of the card whose share of the Tensix cores the pool "
             "takes, three columns, 30 cores: 0 to 3, or auto, the node the "
             "locality runs on")
            ("expect-tensix", value<std::string>()->default_value(""),
             "for the tests, the program fails unless the kernels ran so: "
             "calls (some on Tensix cores), all (all on the Tensix side but "
             "those that found no core free), no-core (some on Tensix cores, "
             "and some found no core free)");
        // clang-format on

        return desc;
    }

    void start_locality(
        hpx::program_options::options_description const& all_options)
    {
        hpx::program_options::variables_map vm;
        if (!hpx::util::retrieve_commandline_arguments(all_options, vm))
            return;

        std::string const value = vm["tensix"].as<std::string>();
        try
        {
            htx::pool_options const options =
                parse(value, vm["tensix-cores"].as<std::size_t>(),
                    parse_node(vm["tensix-node"].as<std::string>()));
            if (options.where == htx::pool_options::kind::none)
                return;

            // The pool takes no core yet: an agent's first call does
            where_text = options.where == htx::pool_options::kind::card ?
                "card" :
                "ttsim";
            pool_start = std::chrono::steady_clock::now();
            htx::set_local_pool(std::make_shared<htx::core_pool>(options));
        }
        catch (std::exception const& e)
        {
            where_text = std::string("none: ") + e.what();
            std::fprintf(stderr, "locality %u: no Tensix cores: %s\n",
                hpx::get_locality_id(), e.what());
        }
    }

    void stop_locality()
    {
        // the cores' programs are stopped and their locks released here,
        // before HPX ends
        htx::set_local_pool(nullptr);
    }

    bool force_tensix()
    {
        return force.load(std::memory_order_relaxed);
    }

    std::vector<std::string> options_to_pass_on(
        hpx::program_options::variables_map const& vm)
    {
        return {"--tensix=" + vm["tensix"].as<std::string>(),
            "--tensix-cores=" +
                std::to_string(vm["tensix-cores"].as<std::size_t>()),
            // as given: with auto, each locality finds its own node
            "--tensix-node=" + vm["tensix-node"].as<std::string>()};
    }

    std::vector<pool_report> collect_pool_reports()
    {
        std::vector<hpx::future<pool_report>> asked;
        for (hpx::id_type const& l : hpx::find_all_localities())
            asked.push_back(
                hpx::async<agents_tensix_local_pool_report_action>(l));

        // A locality that is gone, or about to go, doesn't hold up the rest
        auto const until =
            std::chrono::steady_clock::now() + std::chrono::seconds(1);
        std::vector<pool_report> reports;
        for (auto& f : asked)
        {
            if (f.wait_until(until) != hpx::future_status::ready ||
                f.has_exception())
            {
                continue;
            }
            reports.push_back(f.get());
        }

        std::sort(reports.begin(), reports.end(),
            [](pool_report const& a, pool_report const& b) {
                return a.locality < b.locality;
            });
        return reports;
    }
}    // namespace agents::tensix
