//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Registers the kinds of agents of this library as plugins of HPX, so that the
// runtime finds them when it starts (see agent_factory.hpp).

#include <hpx/hpx.hpp>
#include <hpx/modules/plugin_factories.hpp>

#include "agents/agent_factory.hpp"
#include "agents/heat_agents.hpp"

HPX_REGISTER_PLUGIN_MODULE_DYNAMIC()

ACCRETIX_REGISTER_AGENT(agents::rod_definition, rod)
ACCRETIX_REGISTER_AGENT(agents::plate_definition, plate)
ACCRETIX_REGISTER_AGENT(agents::coordinator_definition, coordinator)
