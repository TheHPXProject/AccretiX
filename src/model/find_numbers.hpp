//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// For the scripts that take the place of a language model

#pragma once

#include <string_view>
#include <vector>

namespace agents {

    // Returns the numbers in the place of each # of the pattern, or nothing
    // if the text doesn't have it.
    //
    // This isn't an std::regex: that of libstdc++ calls itself for each
    // character, and questions as long as these overflow the stack of an
    // HPX thread.
    std::vector<double> find_numbers(
        std::string_view const text, std::string_view const pattern);
}    // namespace agents
