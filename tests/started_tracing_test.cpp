//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// A started locality records its rounds of background work as locality 0 does,
// also if locality 0 has the setting only from its command line (see
// tests/CMakeLists.txt). The started locality runs this program as well.

#include <hpx/hpx.hpp>
#include <hpx/hpx_init.hpp>
#include <hpx/modules/testing.hpp>
#include <hpx/modules/tracing.hpp>

#include "agents/localities.hpp"

#include <chrono>
#include <string>

namespace {

    constexpr std::chrono::milliseconds detect(2000);

    constexpr char const* background_work_entry = "hpx.tracing.background_work";

    std::string background_work_setting()
    {
        return hpx::get_config_entry(background_work_entry, "");
    }

    bool background_work_traced()
    {
        return hpx::tracing::is_background_work_traced();
    }
}    // namespace

HPX_PLAIN_ACTION(background_work_setting, background_work_setting_action)
HPX_PLAIN_ACTION(background_work_traced, background_work_traced_action)

int hpx_main()
{
    if (hpx::get_locality_id() != 0)
        return agents::run_started_locality(detect);

    {
        agents::locality_options how;
        how.threads = 2;
        how.detect = detect;
        agents::started_localities started =
            agents::create_started_localities(how);
        hpx::id_type const where = started.start().target;

        HPX_TEST_EQ(background_work_setting(), std::string("0"));
        HPX_TEST_EQ(
            hpx::async<background_work_setting_action>(where).get(), "0");
        HPX_TEST_EQ(hpx::async<background_work_traced_action>(where).get(),
            background_work_traced());

        started.finish().get();
    }
    return hpx::finalize();
}

int main(int argc, char* argv[])
{
    hpx::init_params params;
    // as in the program (main.cpp)
    params.cfg = {"hpx.agas.max_pending_refcnt_requests!=1",
        "hpx.expect_connecting_localities=1"};
    HPX_TEST_EQ(hpx::init(argc, argv, params), 0);
    return hpx::util::report_errors();
}
