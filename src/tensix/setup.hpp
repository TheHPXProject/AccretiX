//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The Tensix cores of a locality: the options, the pool of cores that each
// locality sets up from them when it starts, and the counts of the pools for
// the hub. Only with ACCRETIX_WITH_TENSIX.
//
// Every locality has a pool of its own (the module async_tensix's core_pool),
// also those that hpxrun.py starts and in which hpx_main doesn't run: it is set
// up by a startup function, which HPX runs on every locality. The agents of
// the locality take their cores from it (see kernel_runner in tools.hpp).

#pragma once

#include <hpx/hpx.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace agents::tensix {

    // --tensix, --tensix-cores, --tensix-node
    hpx::program_options::options_description command_line_options();

    // For hpx::init_params: sets up the pool of this locality from its command
    // line, which is parsed with all options of the program, and releases it
    // before HPX ends. A locality whose pool can't be set up has none; its
    // agents run the kernels on the CPUs.
    void start_locality(
        hpx::program_options::options_description const& all_options);
    void stop_locality();

    // Whether every call should run on the Tensix side (--tensix=...,always)
    bool force_tensix();

    // The options of this file as given, to pass them on to the localities
    // that the host starts
    std::vector<std::string> options_to_pass_on(
        hpx::program_options::variables_map const& vm);

    // The counts of the pool of a locality. An aggregate, so that HPX can
    // serialize it without further code.
    struct pool_report
    {
        std::uint32_t locality = 0;
        std::string where;            // card, ttsim, off, or why there is none
        std::size_t cores = 0;        // cores taken now
        std::size_t leases = 0;       // cores handed out to agents, in all
        std::size_t loads = 0;        // programs loaded, each with a reset
        std::size_t refused = 0;      // requests without a free core
        std::size_t retired = 0;      // cores that failed
        double leased_seconds = 0;    // the time cores were handed out
        double seconds = 0;           // since the pool was set up
        std::uint64_t kernel_cycles = 0;    // the time kernels ran
    };

    // The reports of all localities that answer within a second, by locality
    std::vector<pool_report> collect_pool_reports();
}    // namespace agents::tensix
