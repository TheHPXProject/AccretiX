//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The macros that export symbols from the library of the agents, and import
// them into the program and the libraries of the kinds of agents (see
// agent_factory.hpp), as HPX's export_definitions.hpp does for HPX.
//
// AccretiX has its own, as whether HPX's macros export anything depends on how
// HPX was configured (HPX_HAVE_ELF_HIDDEN_VISIBILITY), not on how AccretiX is
// built. This is the only place that knows the compilers.

#pragma once

// clang-format off
#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
# define ACCRETIX_SYMBOL_EXPORT      __declspec(dllexport)
# define ACCRETIX_SYMBOL_IMPORT      __declspec(dllimport)
# define ACCRETIX_SYMBOL_INTERNAL    /* empty */
#elif defined(__GNUC__)
// also clang
# define ACCRETIX_SYMBOL_EXPORT      __attribute__((visibility("default")))
# define ACCRETIX_SYMBOL_IMPORT      __attribute__((visibility("default")))
# define ACCRETIX_SYMBOL_INTERNAL    __attribute__((visibility("hidden")))
#else
# define ACCRETIX_SYMBOL_EXPORT      /* empty */
# define ACCRETIX_SYMBOL_IMPORT      /* empty */
# define ACCRETIX_SYMBOL_INTERNAL    /* empty */
#endif

// The library of the agents is built with ACCRETIX_AGENTS_EXPORTS defined (see
// src/CMakeLists.txt): it exports, everyone else imports.
#if defined(ACCRETIX_AGENTS_EXPORTS)
# define ACCRETIX_EXPORT             ACCRETIX_SYMBOL_EXPORT
#else
# define ACCRETIX_EXPORT             ACCRETIX_SYMBOL_IMPORT
#endif
// clang-format on
