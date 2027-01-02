//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The program: reads questions with known answers, lets the agents answer them,
// and compares. It is started with hpxrun.py, on one or several localities.
// hpx_main runs on the first one, locality 0 on the host, and on the
// localities that locality 0 starts later. Those started by hpxrun.py only
// wait for agents.

#include <hpx/hpx.hpp>
#include <hpx/hpx_init.hpp>
#include <hpx/include/process.hpp>
#include <hpx/modules/format.hpp>
#include <hpx/modules/string_util.hpp>
#include <hpx/modules/supervision.hpp>

#include "agents/definition.hpp"
#include "agents/hub.hpp"
#include "agents/localities.hpp"
#include "agents/process_end.hpp"
#include "agents/questions.hpp"
#include "agents/state_locality.hpp"
#include "model/held_device.hpp"
#include "model/language_model_options.hpp"
#include "model/model.hpp"
#include "model/model_counters.hpp"

#if defined(ACCRETIX_HAVE_LLAMA)
#include "model/kv_store_stats.hpp"
#include "model/weights_source.hpp"
#endif

#if defined(ACCRETIX_HAVE_MCP)
#include "mcp/endpoint.hpp"
#endif

#if defined(ACCRETIX_HAVE_TENSIX)
#include "tensix/kernel_statistics.hpp"
#include "tensix/setup.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

    // "a,b,c" -> {"a", "b", "c"}, and "" -> {}
    std::vector<std::string> split(std::string const& list)
    {
        // char_separator drops empty items by default
        hpx::string_util::char_separator const separator(",");
        hpx::string_util::tokenizer const items(list, separator);
        return {items.begin(), items.end()};
    }

    // Ends the program before it has asked anything: prints why, and gives
    // the exit code of hpx_main
    int stop(std::string const& why)
    {
        std::fprintf(stderr, "%s\n", why.c_str());
        hpx::finalize();
        return 1;
    }

    // An option that is on or off: --name, --name=1 or --name=0
    hpx::program_options::typed_value<bool>* flag(bool const default_value)
    {
        return hpx::program_options::value<bool>()
            ->default_value(default_value)
            ->implicit_value(true);
    }

    // Whether the hub or the model lives on a locality of its own: with here
    // or hosts, not with off. Without the option, both do if there is a
    // language model: locality 0 then only starts and watches the others, as
    // it can't be replaced, and the model needs cores of its own.
    //
    // With localities of hpxrun.py the default is off: the hub places agents
    // on the localities that locality 0 has started once there are any (see
    // hub_options::started), so those of hpxrun.py would get none.
    bool lives_apart(
        hpx::program_options::variables_map const& vm, char const* option)
    {
        if (vm.count(option) != 0)
            return vm[option].as<std::string>() != "off";
        return !vm["model-file"].as<std::string>().empty() &&
            hpx::get_initial_num_localities() == 1;
    }

    bool model_apart(hpx::program_options::variables_map const& vm)
    {
        return lives_apart(vm, "model-locality");
    }

    bool hub_apart(hpx::program_options::variables_map const& vm)
    {
        return lives_apart(vm, "hub-locality");
    }

    // The HPX worker threads that the language model needs where it lives,
    // see locality_options::own_locality. 0 for the scripted model.
    std::size_t model_threads(hpx::program_options::variables_map const& vm)
    {
        if (vm["model-file"].as<std::string>().empty())
            return 0;
        return static_cast<std::size_t>(
            (std::max) (vm["model-threads"].as<int>(), 1));
    }

    // Whether that locality runs on one of the --hosts. Only if its option
    // says so: hosts for agents may be too small for a language model.
    bool lives_on_hosts(
        hpx::program_options::variables_map const& vm, char const* option)
    {
        return vm.count(option) != 0 && vm[option].as<std::string>() == "hosts";
    }

    // How the locality of the hub or the model is started
    agents::locality_options::own_locality own_locality_from(
        hpx::program_options::variables_map const& vm, char const* option,
        bool const has_model)
    {
        return {.threads = (std::max) (vm["locality-threads"].as<std::size_t>(),
                    has_model ? model_threads(vm) : 0),
            .on_hosts = lives_on_hosts(vm, option),
            .gets_model = has_model};
    }

    agents::locality_options::own_locality hub_locality_from(
        hpx::program_options::variables_map const& vm)
    {
        return own_locality_from(vm, "hub-locality", !model_apart(vm));
    }

    agents::locality_options::own_locality model_locality_from(
        hpx::program_options::variables_map const& vm)
    {
        auto result = own_locality_from(vm, "model-locality", true);
        result.on_first_host = !vm["hold-card"].as<std::string>().empty();
        return result;
    }

    // Whether the model runs on one of the --hosts
    bool model_on_hosts(hpx::program_options::variables_map const& vm)
    {
        return model_apart(vm) ?
            model_locality_from(vm).on_hosts :
            hub_apart(vm) && hub_locality_from(vm).on_hosts;
    }

    // Warns if locality 0 and the localities of the hub and the model have more
    // threads on this machine than it has processing units. The threads of a
    // language model wait for each other, so each one that shares a core slows
    // down all of them.
    void warn_if_too_many_threads(hpx::program_options::variables_map const& vm)
    {
        if (model_threads(vm) == 0 || model_on_hosts(vm))
            return;

        std::size_t threads = hpx::get_num_worker_threads();
        if (auto const hub = hub_locality_from(vm);
            hub_apart(vm) && !hub.on_hosts)
        {
            threads += hub.threads;
        }
        if (model_apart(vm))
            threads += model_locality_from(vm).threads;

        unsigned int const units = hpx::threads::hardware_concurrency();
        if (threads > units)
        {
            std::fprintf(stderr,
                "warning: locality 0 and those of the hub and the model have "
                "%zu threads on %u processing units, the model will be slow. "
                "Use fewer --hpx:threads, --locality-threads or "
                "--model-threads\n",
                threads, units);
        }
    }

    // The path of a file of the model as the model's locality sees it. HPX
    // starts localities in the directory of the program, so on this machine a
    // relative path has to become absolute here. One on a host is left alone.
    std::string model_path(
        hpx::program_options::variables_map const& vm, char const* option)
    {
        std::string const path = vm[option].as<std::string>();
        if (path.empty() || model_on_hosts(vm))
            return path;
        return std::filesystem::absolute(path).string();
    }

    // For tests, --kill-after: after how many answers the localities of the
    // hub, the model and the stores are killed, each once. 0: never
    struct kill_counts
    {
        std::size_t hub = 0;
        std::size_t model = 0;
        std::size_t state = 0;
    };

    // "hub:10,state:20" -> {.hub = 10, .state = 20}. Throws
    // std::invalid_argument if it is something else.
    kill_counts kill_counts_from(hpx::program_options::variables_map const& vm)
    {
        kill_counts counts;
        std::string const list = vm["kill-after"].as<std::string>();
        if (list.empty())
            return counts;

        // unlike split, with the empty items, which are errors here
        hpx::string_util::char_separator const separator(
            ",", "", hpx::string_util::empty_token_policy::keep);
        for (std::string const& item :
            hpx::string_util::tokenizer(list, separator))
        {
            std::size_t const colon = (std::min) (item.find(':'), item.size());
            std::string const what = item.substr(0, colon);
            std::size_t* const count = what == "hub" ? &counts.hub :
                what == "model"                      ? &counts.model :
                what == "state"                      ? &counts.state :
                                                       nullptr;

            char const* const last = item.data() + item.size();
            char const* const first =
                (std::min) (item.data() + colon + 1, last);
            std::size_t answers = 0;
            auto const [end, error] = std::from_chars(first, last, answers);
            if (count == nullptr || error != std::errc() || end != last ||
                answers == 0 || *count != 0)
            {
                throw std::invalid_argument(hpx::util::format(
                    "--kill-after takes hub, model or state, each once with "
                    "the "
                    "number of answers, as in hub:10,state:20, not '{}'",
                    item));
            }
            *count = answers;
        }
        return counts;
    }

    // The arguments that are no options of this program or of HPX, or nothing.
    // HPX collects those that look like options in its configuration, after
    // the name of the program, and the others in an option of its own.
    std::string unknown_arguments(hpx::program_options::variables_map const& vm)
    {
        std::vector<std::string> unknown = hpx::program_options::split_unix(
            hpx::get_config_entry("hpx.unknown_cmd_line", ""));
        if (!unknown.empty())
            unknown.erase(unknown.begin());
        if (vm.count("hpx:positional") != 0)
        {
            std::ranges::copy(
                vm["hpx:positional"].as<std::vector<std::string>>(),
                std::back_inserter(unknown));
        }
        return hpx::util::format("{}", hpx::util::format_join(unknown, " "));
    }

    // Every agent's conversation keeps its cache: as many sequences beyond the
    // places as agents beyond them, unless given.
    std::size_t model_kept(hpx::program_options::variables_map const& vm)
    {
        if (int const kept = vm["model-kept"].as<int>(); kept >= 0)
            return static_cast<std::size_t>(kept);
        std::size_t const places = vm["places"].as<std::size_t>();
        std::size_t const agents_count = vm["agents"].as<std::size_t>();
        return agents_count > places ? agents_count - places : 0;
    }

    // What is wrong with the options or doesn't work together, before anything
    // is started. Returns why, or nothing.
    std::string check_options(hpx::program_options::variables_map const& vm)
    {
        if (std::string const unknown = unknown_arguments(vm); !unknown.empty())
        {
            return hpx::util::format(
                "unknown arguments: {} (--help lists the options)", unknown);
        }

        kill_counts kills;
        try
        {
            kills = kill_counts_from(vm);
        }
        catch (std::invalid_argument const& e)
        {
            return e.what();
        }

        bool const llama =
#if defined(ACCRETIX_HAVE_LLAMA)
            true;
#else
            false;
#endif
        bool const mcp =
#if defined(ACCRETIX_HAVE_MCP)
            true;
#else
            false;
#endif
        bool const python =
#if defined(ACCRETIX_HAVE_PYTHON)
            true;
#else
            false;
#endif
        auto const on = [&](char const* name) { return vm[name].as<bool>(); };
        auto const count = [&](char const* name) {
            return vm[name].as<std::size_t>();
        };
        bool const model_file = !vm["model-file"].as<std::string>().empty();
        bool const started_for_agents = count("start-localities") != 0;
        bool const serve = !vm["serve-mcp"].as<std::string>().empty();
        bool const model_is_apart = model_apart(vm);
        bool const hub_is_apart = hub_apart(vm);
        bool const no_hosts = split(vm["hosts"].as<std::string>()).empty();

        auto const is_place = [&](char const* option) {
            std::array<std::string_view, 3> const places = {
                "off", "here", "hosts"};
            return vm.count(option) == 0 ||
                std::ranges::find(places, vm[option].as<std::string>()) !=
                places.end();
        };

        auto const is_restore = [](std::string const& how) {
            std::array<std::string_view, 3> const ways = {
                "fastest", "import", "compute"};
            return std::ranges::find(ways, how) != ways.end();
        };

        // what an option needs, and the error if it is missing
        struct need
        {
            char const* why;
            bool given;
            bool met;
        };
        // clang-format off
        std::array const needs = {
            need{"--hub-locality is off, here or hosts",
                true, is_place("hub-locality")},
            need{"--model-locality is off, here or hosts",
                true, is_place("model-locality")},
            need{"--hub-locality=hosts and --model-locality=hosts need --hosts",
                lives_on_hosts(vm, "hub-locality") ||
                    lives_on_hosts(vm, "model-locality"), !no_hosts},
            need{"--model-file needs a build with ACCRETIX_WITH_LLAMA",
                model_file, llama},
            need{"--model-threads has to be at least 1",
                model_file, vm["model-threads"].as<int>() >= 1},
            need{"on locality 0 (--model-locality=off --hub-locality=off), the "
                 "language model needs at least as many HPX threads "
                 "(--hpx:threads) as --model-threads",
                model_file && !model_is_apart && !hub_is_apart,
                hpx::get_num_worker_threads() >= model_threads(vm)},
            need{"this machine has fewer processing units than "
                 "--model-threads, and HPX refuses more threads",
                model_file && !model_on_hosts(vm),
                model_threads(vm) <= hpx::threads::hardware_concurrency()},
            need{"--python-tools needs a build with ACCRETIX_WITH_PYTHON",
                !vm["python-tools"].as<std::string>().empty(), python},
            // commas separate the full paths for the other localities as well
            need{"--python-tools can't use files in a directory with a comma "
                 "in its name",
                true, std::ranges::none_of(
                    split(vm["python-tools"].as<std::string>()),
                    [](std::string const& file) {
                        return std::filesystem::absolute(file).string().find(
                                   ',') != std::string::npos;
                    })},
            need{"--serve-mcp needs a build with ACCRETIX_WITH_MCP",
                serve, mcp},
            need{"--serve-mcp doesn't support --state-locality yet",
                serve, !vm["state-locality"].as<bool>()},
            need{"--serve-mcp has no question after which something is killed",
                serve, kills.hub == 0 && kills.model == 0 &&
                    kills.state == 0},
            need{"--model-kv-store needs --model-file",
                on("model-kv-store"), model_file},
            need{"--model-kv-restore is fastest, import or compute",
                true, is_restore(vm["model-kv-restore"].as<std::string>())},
            need{"--model-kv-restore needs --model-kv-store",
                !vm["model-kv-restore"].defaulted(), on("model-kv-store")},
            // the model checks this again, for Tensix cores without a holder
            need{"with --hold-card, --model-kv-unified works only for a "
                 "single conversation (--places=1 --model-kept=0): the Tensix "
                 "cores can't compute the attention for several in one cache. "
                 "Without it, lower --places and --model-kept to keep fewer",
                on("model-kv-unified") &&
                    !vm["hold-card"].as<std::string>().empty(),
                count("places") + model_kept(vm) <= 1},
            need{"--model-guess-tokens is from 0 to 64",
                true, vm["model-guess-tokens"].as<int>() >= 0 &&
                    vm["model-guess-tokens"].as<int>() <= 64},
            need{"--model-send-weights needs --model-file",
                on("model-send-weights"), model_file},
            need{"--model-converted-weights needs --model-send-weights",
                !vm["model-converted-weights"].as<std::string>().empty(),
                on("model-send-weights")},
            need{"--kill-after=hub needs --hub-locality",
                kills.hub != 0, hub_is_apart},
            need{"--kill-after=model needs --model-locality",
                kills.model != 0, model_is_apart},
            need{"--hold-card needs --model-locality",
                !vm["hold-card"].as<std::string>().empty(), model_is_apart},
            need{"--hold-card-power needs --hold-card",
                !vm["hold-card-power"].as<std::string>().empty(),
                !vm["hold-card"].as<std::string>().empty()},
            need{"--hold-card and --tensix=card would both use the card's "
                 "Tensix cores",
                !vm["hold-card"].as<std::string>().empty(),
                vm.count("tensix") == 0 ||
                    !vm["tensix"].as<std::string>().starts_with("card")},
            need{"--list-early needs --processes-file",
                on("list-early"), vm.count("processes-file") != 0 &&
                    !vm["processes-file"].as<std::string>().empty()},
            need{"--list-early doesn't work with a card: a locality that is "
                 "opening it could be killed",
                on("list-early"), vm["hold-card"].as<std::string>().empty() &&
                    (vm.count("tensix") == 0 ||
                        !vm["tensix"].as<std::string>().starts_with("card"))},
            need{"--fail-next-model needs --kill-after=model",
                on("fail-next-model"), kills.model != 0},
            need{"--state-locality needs --model-kv-store or --hub-locality",
                on("state-locality"),
                on("model-kv-store") || hub_is_apart},
            need{"--kill-after=state needs --state-locality, and "
                 "--model-locality or --hub-locality",
                kills.state != 0, on("state-locality") &&
                    (model_is_apart || hub_is_apart)},
            need{"--checkpoint-dir needs --state-locality",
                !vm["checkpoint-dir"].as<std::string>().empty(),
                on("state-locality")},
            need{"--checkpoint-every is from 1 to 86400000 (a day)",
                true, count("checkpoint-every") != 0 &&
                    count("checkpoint-every") <= 86400000},
            need{"--kill-every needs --start-localities",
                count("kill-every") != 0, started_for_agents},
            need{"--leave-every needs --start-localities",
                count("leave-every") != 0, started_for_agents},
            need{"--replace-gone needs --start-localities",
                on("replace-gone"), started_for_agents},
        };
        // clang-format on
        auto const missing = std::ranges::find_if(
            needs, [](need const& n) { return n.given && !n.met; });
        return missing == needs.end() ? std::string() : missing->why;
    }

    // The state locality may have another working directory
    agents::checkpoint_options checkpoints_from(
        hpx::program_options::variables_map const& vm)
    {
        std::string const& directory = vm["checkpoint-dir"].as<std::string>();
        return {directory.empty() ?
                std::string() :
                std::filesystem::absolute(directory).string(),
            std::chrono::milliseconds(
                vm["checkpoint-every"].as<std::size_t>())};
    }

    // The options of the hub from the command line, without the started
    // localities
    agents::hub_options hub_options_from(
        hpx::program_options::variables_map const& vm)
    {
        agents::hub_options options;
        options.agents = vm["agents"].as<std::size_t>();
        options.move_every = vm["move-every"].as<std::size_t>();
        options.park_every = vm["park-every"].as<std::size_t>();
        options.lose_every = vm["lose-every"].as<std::size_t>();
        options.kill_every = vm["kill-every"].as<std::size_t>();
        options.leave_every = vm["leave-every"].as<std::size_t>();
        options.replace_gone = vm["replace-gone"].as<bool>();
        options.step_timeout =
            std::chrono::seconds(vm["step-timeout"].as<std::size_t>());
        options.max_steps = vm["max-steps"].as<std::size_t>();
        return options;
    }

    // How locality 0 starts localities, from the command line. They run this
    // program as well.
    agents::locality_options locality_options_from(
        hpx::program_options::variables_map const& vm)
    {
        agents::locality_options lo;
        lo.program = vm.count("remote-program") != 0 ?
            vm["remote-program"].as<std::string>() :
            hpx::util::get_executable_filename();
        lo.hosts = split(vm["hosts"].as<std::string>());
        if (vm.count("ssh-options") != 0)
        {
            // one string, split like HPX's own command line options
            hpx::process::launcher_options const ssh(
                vm["ssh-options"].as<std::string>());
            lo.ssh_options = ssh.get();
        }
        lo.threads = vm["locality-threads"].as<std::size_t>();
        lo.hub = hub_locality_from(vm);
        lo.model = model_locality_from(vm);
        lo.start_timeout =
            std::chrono::seconds(vm["start-timeout"].as<std::size_t>());

        // A model that is ended before its process has exited doesn't give the
        // device's queue back
        lo.holds_card = !vm["hold-card"].as<std::string>().empty();
        if (lo.holds_card)
            lo.leave_timeout = std::chrono::seconds(120);

        if (vm.count("processes-file") != 0)
            lo.processes_file = vm["processes-file"].as<std::string>();
        if (!lo.processes_file.empty())    // the started localities get it too
        {
            lo.processes_file =
                std::filesystem::absolute(lo.processes_file).string();
        }

        lo.list_early = vm["list-early"].as<bool>();

        // the started localities watch locality 0 as well, with the same
        // time: without --detect-ms, the one configured here
        lo.detect =
            std::chrono::milliseconds(vm["detect-ms"].as<std::size_t>());
        if (lo.detect.count() == 0)
        {
            lo.detect = hpx::supervision::get_failure_detection_timeout();
        }
        lo.arguments.push_back(
            hpx::util::format("--detect-ms={}", lo.detect.count()));

        // the started localities need the same kinds of agents, and have
        // another working directory
        std::string files;
        for (std::string const& file :
            split(vm["python-tools"].as<std::string>()))
        {
            files += files.empty() ? "--python-tools=" : ",";
            files += std::filesystem::absolute(file).string();
        }
        if (!files.empty())
            lo.arguments.push_back(std::move(files));

#if defined(ACCRETIX_HAVE_TENSIX)
        // the started localities set up their pools of Tensix cores alike
        for (std::string& o : agents::tensix::options_to_pass_on(vm))
            lo.arguments.push_back(std::move(o));
#endif
        return lo;
    }

    // The localities that locality 0 starts, if any option needs them: those
    // for the agents are started here, before the agents begin; those of the
    // hub, the model and the stores are started later, by
    // answer_questions_apart, kept_model and state_locality. Empty without
    // any.
    //
    // Throws if one of them can't be started. The others are still there then,
    // see stop_started.
    void start_localities(agents::started_localities& started,
        hpx::program_options::variables_map const& vm)
    {
        std::size_t const start = vm["start-localities"].as<std::size_t>();
        if (start == 0 && !hub_apart(vm) && !model_apart(vm) &&
            !vm["state-locality"].as<bool>())
        {
            return;
        }

        started = agents::create_started_localities(locality_options_from(vm));
        hpx::chrono::high_resolution_timer const timer;
        for (std::size_t i = 0; i != start; ++i)
            started.start();
        std::printf(
            "started %zu localities in %.3f s\n", start, timer.elapsed());
    }

    // Calls f and returns what() of the exception that it throws, if any. For
    // code that has to wait after an error, which must not happen in a catch
    // block.
    template <typename F>
    std::optional<std::string> error_of(F&& f)
    {
        try
        {
            f();
        }
        catch (std::exception const& e)
        {
            return e.what();
        }
        return {};
    }

    // Like stop(), if a locality can't be started: ends the others in order
    // first. An exception that leaves hpx_main would abort the program while
    // HPX shuts it down. The other localities would never end then: during a
    // shutdown, they don't watch locality 0 any more.
    int stop_started(agents::started_localities const& started,
        char const* const what, std::string const& why)
    {
        if (started)
            started.finish().get();
        return stop(hpx::util::format("{}: {}", what, why));
    }

    // Checked before (check_options)
    agents::kv_restore kv_restore_from(
        hpx::program_options::variables_map const& vm)
    {
        std::string const& how = vm["model-kv-restore"].as<std::string>();
        return how == "import" ? agents::kv_restore::from_store :
            how == "compute"   ? agents::kv_restore::compute :
                                 agents::kv_restore::fastest;
    }

    // Creates the model on a locality, with its id managed on locality 0
    // (see server::model): a language model if a model file is given,
    // otherwise the scripted replacement. kv_store: see docs/kv-store.md,
    // weights: where the model gets its weights from, instead of its file;
    // both invalid without one.
    agents::model_maker model_maker_from(
        hpx::program_options::variables_map const& vm,
        hpx::id_type const& kv_store, hpx::id_type const& weights)
    {
        std::string const file = model_path(vm, "model-file");
        std::size_t const places = vm["places"].as<std::size_t>();
        if (file.empty())
        {
            return [places, think = vm["think-us"].as<std::int64_t>()](
                       hpx::id_type const& where) {
                return hpx::new_<agents::model>(
                    hpx::named_target(where, hpx::find_root_locality()), places,
                    think);
            };
        }
        return [options = agents::language_model_options{.path = file,
                    .weights = weights,
                    .kv_store = kv_store,
                    .places = places,
                    .kept = model_kept(vm),
                    .kv_cells = vm["model-kv-cells"].as<std::size_t>(),
                    .shared_prefixes =
                        vm["model-shared-prefixes"].as<std::size_t>(),
                    .threads = vm["model-threads"].as<int>(),
                    .guessed_tokens = vm["model-guess-tokens"].as<int>(),
                    .kv_unified = vm["model-kv-unified"].as<bool>(),
                    .sample_on_device = vm["model-sample-on-device"].as<bool>(),
                    .restore = kv_restore_from(vm),
                    .times = vm["model-times"].as<bool>()}](
                   hpx::id_type const& where) {
            return hpx::new_<agents::model>(
                hpx::named_target(where, hpx::find_root_locality()), options);
        };
    }

    // The exit code if all is right, but the device wasn't closed (--hold-card)
    constexpr int device_left_open = 3;

    // Opens the device that the models use, if they get its queue from a holder
    void hold_device(std::optional<agents::held_device>& held,
        hpx::program_options::variables_map const& vm,
        agents::started_localities const& started)
    {
        std::string const program = vm["hold-card"].as<std::string>();
        if (program.empty())
            return;

        agents::locality_options const localities = locality_options_from(vm);
        agents::held_device_options options{
            .holder = {.program = program,
                .directory = vm["hold-card-dir"].as<std::string>()},
            .power_of = vm["hold-card-power"].as<std::string>()};
        if (localities.model.on_hosts)
        {
            options.host = localities.hosts.front();
            options.ssh_options = localities.ssh_options;
        }

        hpx::chrono::high_resolution_timer const timer;
        held.emplace(std::move(options), started);
        std::printf("opened the device in %.3f s\n", timer.elapsed());
        std::fflush(stdout);
    }

    // The same with the KV store on the state locality: each model gets the
    // store there is when it is created, and the next one once the state
    // locality is lost. The maker uses both arguments.
    agents::model_maker model_maker_from(
        hpx::program_options::variables_map const& vm,
        agents::state_locality& state, hpx::id_type const& weights)
    {
        return [&vm, &state, weights](hpx::id_type const& where) {
            agents::state_locality::in_use const stores = state.get();
            agents::model m =
                model_maker_from(vm, stores.kv_store, weights)(where);
            state.serve(m, stores.generation);
            return m;
        };
    }

    // Every call of a tool of a conversation, with its result or error, for
    // --print-steps, for instance
    //
    //       step run_simulation(50, 20, 0) = 0
    //       step read_value(0, 3, 400) = 14.5
    //
    // The numbers are printed with all their digits, so that the steps of
    // two runs (with and without a backend, two builds, two models) can be
    // compared line by line.
    void print_steps(agents::conversation const& c)
    {
        for (agents::step const& s : c.steps)
        {
            std::printf("    step %s(", s.call.name.c_str());
            char const* separator = "";
            for (double const a : s.call.arguments)
            {
                std::printf("%s%.17g", separator, a);
                separator = ", ";
            }
            for (std::string const& t : s.call.texts)
            {
                std::printf(R"(%s"%s")", separator, t.c_str());
                separator = ", ";
            }
            std::printf(") = %.17g%s%s\n", s.result,
                s.error.empty() ? "" : ", error: ", s.error.c_str());
        }
    }

    // What the answers came to, see print_answers
    struct tally
    {
        std::size_t right = 0;
        std::size_t decided = 0;        // kinds decided by the model
        std::size_t wrong_kind = 0;     // of them, wrong ones
        std::size_t no_decision = 0;    // no kind decided
        std::size_t continued = 0;      // from the conversation store
        std::size_t continued_steps = 0;
        std::map<std::string, std::size_t> reasons;    // for lost agents
    };

#if defined(ACCRETIX_HAVE_MCP)
    // Answers the questions that come over MCP (mcp/endpoint.hpp), for
    // --serve-mcp. Returns the exit code.
    int answer_mcp(hpx::program_options::variables_map const& vm,
        agents::model_maker const& make_model,
        std::optional<agents::kept_model>& kept,
        agents::hub_options const& options)
    {
        // the hub has to finish also after an error
        std::exception_ptr error;
        auto const serve_with = [&](agents::hub_provider& provider) {
            try
            {
                char const* const token =
                    std::getenv(agents::mcp::token_variable);
                agents::mcp::serve(provider,
                    vm["serve-mcp"].as<std::string>(),
                    token != nullptr ? token : "");
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr, "--serve-mcp: %s\n", e.what());
                error = std::current_exception();
            }
        };
        auto const serve_one = [&](agents::hub const& h) {
            agents::hub_provider provider;
            provider.publish(h);
            serve_with(provider);
        };
        std::size_t const requests = hub_apart(vm) ?
            agents::serve_questions_apart(make_model, options, serve_with,
                kept ? &*kept : nullptr) :
            kept ? agents::serve_questions(*kept, options, serve_one) :
                   agents::serve_questions(
                       make_model(hpx::find_here()), options, serve_one);
        std::printf("%zu requests to the model\n", requests);
        return error ? 1 : 0;
    }
#endif

    // Prints the questions with their answers, and what happened to the
    // agents, and counts. The reasons for lost agents and the kinds are
    // printed after the rest, see print_reasons_and_kinds.
    tally print_answers(std::vector<agents::known_question> const& tasks,
        agents::answered_questions const& answered, double const seconds,
        bool const print_each_step)
    {
        tally t;
        std::size_t moved = 0, parked = 0, restored = 0, cleared = 0;
        std::map<std::uint32_t, std::size_t> steps;    // on each locality
        for (std::size_t i = 0; i != tasks.size(); ++i)
        {
            agents::outcome const& o = answered.outcomes[i];
            agents::conversation const& c = o.history;
            bool const ok = c.is_done() &&
                std::abs(c.answer() - tasks[i].right) <= tasks[i].error;
            if (c.is_done())
            {
                std::printf("%s\n    %.2f%s\n", c.question.c_str(), c.answer(),
                    ok ? "" : ", this is wrong");
            }
            else
            {
                std::printf("%s\n    no answer%s%s\n", c.question.c_str(),
                    o.failure.empty() ? "" : ": ", o.failure.c_str());
            }
            if (print_each_step)
                print_steps(c);

            // Counted separately from the answers: an agent of the wrong kind
            // can't give a right one.
            if (!o.routing.steps.empty())
            {
                if (c.kind.name.empty())
                {
                    ++t.no_decision;
                    std::printf("    no decision for a kind of agent\n");
                }
                else
                {
                    ++t.decided;
                    if (!tasks[i].kind.empty() && c.kind.name != tasks[i].kind)
                    {
                        ++t.wrong_kind;
                        std::printf("    the %s agent is wrong for this\n",
                            c.kind.name.c_str());
                    }
                }
            }

            t.right += ok ? 1 : 0;
            moved += o.moved;
            parked += o.parked;
            restored += o.restored;
            cleared += o.cleared;
            t.continued += o.continued != 0 ? 1 : 0;
            t.continued_steps += o.continued;
            for (std::string const& reason : o.reasons)
                ++t.reasons[reason];
            for (agents::step const& s : c.steps)
                ++steps[s.locality];
        }

        std::printf("%zu of %zu right, %zu requests to the model, %zu moves, "
                    "%zu parked, %zu restored, %zu cleared, %.3f s\nsteps on "
                    "each locality:",
            t.right, tasks.size(), answered.requests, moved, parked, restored,
            cleared, seconds);
        for (auto const& [locality, n] : steps)
            std::printf(" %u: %zu", locality, n);
        std::printf("\n");
        return t;
    }

    // Why agents were lost, and, if the model decided the kinds, how
    void print_reasons_and_kinds(tally const& t, bool const kind_decided)
    {
        for (auto const& [reason, n] : t.reasons)
            std::printf("lost %zu times: %s\n", n, reason.c_str());
        if (kind_decided)
        {
            std::printf("kinds of agents: %zu decided, %zu of them wrong, %zu "
                        "not decided\n",
                t.decided, t.wrong_kind, t.no_decision);
        }
    }
}    // namespace

#if defined(ACCRETIX_HAVE_TENSIX)
namespace {

    // Where the kernels of the tools ran, from the steps of all agents, and
    // what the pool of each locality did, for instance
    //
    //   kernels: 26 calls on Tensix cores, 34 on the CPUs (measured 50, ...)
    //   locality 1 (ttsim): 4 Tensix cores taken, 9 handed out, ...
    //
    // Returns whether the calls ran where --expect-tensix asks for, for the
    // tests: "calls" (some on Tensix cores), "all" (all on the Tensix side,
    // but those that found no core free), "no-core" (some on Tensix cores,
    // and some found no core free), or "" (anywhere).
    bool print_tensix_counts(
        std::vector<agents::outcome> const& outcomes, std::string const& expect)
    {
        using agents::tensix::num_reasons;
        using agents::tensix::reason;
        std::array<std::size_t, 2> calls{};    // on the CPUs, on Tensix cores
        std::array<std::size_t, num_reasons> why{};
        // on the CPUs, though a core was free
        std::size_t cpus_by_choice = 0;
        for (agents::outcome const& o : outcomes)
        {
            for (agents::step const& s : o.history.steps)
            {
                if (s.kernel == agents::kernel_side::none)
                    continue;
                ++calls[s.kernel == agents::kernel_side::tensix ? 1 : 0];
                if (s.why < num_reasons)
                    ++why[s.why];
                if (s.kernel == agents::kernel_side::cpus &&
                    s.why != static_cast<std::uint8_t>(reason::no_cores) &&
                    s.why != static_cast<std::uint8_t>(reason::failed))
                {
                    ++cpus_by_choice;
                }
            }
        }
        std::printf("kernels: %zu calls on Tensix cores, %zu on the CPUs "
                    "(measured %zu, trying %zu, no core free %zu, failed %zu, "
                    "forced %zu)\n",
            calls[1], calls[0], why[0], why[1], why[2], why[3], why[4]);

        for (agents::tensix::pool_report const& r :
            agents::tensix::collect_pool_reports())
        {
            if (r.seconds == 0)
            {
                std::printf("locality %u: no Tensix cores (%s)\n", r.locality,
                    r.where.c_str());
                continue;
            }
            std::printf("locality %u (%s): %zu Tensix cores taken, %zu handed "
                        "out, %zu loads, %zu refused, %zu retired, %.3f s "
                        "handed out in all over %.3f s, %llu kernel cycles\n",
                r.locality, r.where.c_str(), r.cores, r.leases, r.loads,
                r.refused, r.retired, r.leased_seconds, r.seconds,
                static_cast<unsigned long long>(r.kernel_cycles));
        }

        bool const on_tensix = calls[1] != 0;
        bool const ok = expect.empty() || (expect == "calls" && on_tensix) ||
            (expect == "all" && on_tensix && cpus_by_choice == 0) ||
            (expect == "no-core" && on_tensix &&
                why[static_cast<std::size_t>(reason::no_cores)] != 0);
        if (!ok)
        {
            std::printf("the kernels didn't run as --expect-tensix=%s asks\n",
                expect.c_str());
        }
        return ok;
    }
}    // namespace
#endif

int hpx_main(hpx::program_options::variables_map& vm)
{
    // A locality that locality 0 has started: it starts its supervision and
    // returns, and runs the agents placed there until it leaves or the
    // application ends.
    if (hpx::get_locality_id() != 0)
    {
        return agents::run_started_locality(
            std::chrono::milliseconds(vm["detect-ms"].as<std::size_t>()));
    }

    // Ends what an instance that has failed has left behind, and nothing else
    if (vm.count("end-processes") != 0)
    {
        std::size_t left = 1;
        try
        {
            left = agents::detail::end_listed(
                vm["end-processes"].as<std::string>(),
                std::chrono::seconds(10));
        }
        catch (std::exception const& e)
        {
            std::fprintf(stderr, "%s\n", e.what());
        }
        hpx::finalize();
        return left == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (std::string const why = check_options(vm); !why.empty())
        return stop(why);

    // With --serve-mcp the questions come from other programs
    bool const serve = !vm["serve-mcp"].as<std::string>().empty();
    std::string const file = vm["questions"].as<std::string>();
    auto const tasks = serve ? std::vector<agents::known_question>() :
                               agents::read_questions(file);
    if (tasks.empty() && !serve)
        return stop(hpx::util::format("no questions in {}", file));

    // The kinds of agents are plugins (agents/agent_factory.hpp). Without
    // them, for instance in a copy of the program without lib/hpx, there is
    // nothing to ask.
    try
    {
        if (agents::all_definitions().empty())
        {
            return stop("no kinds of agents are loaded: their plugin libraries "
                        "(libhpx_accretix_*.so) belong in ../lib/hpx, seen "
                        "from the directory of the program");
        }
    }
    catch (std::exception const& e)
    {
        return stop(e.what());
    }

    // "auto" is no kind: the model decides for each question
    std::string const kind = vm["kind"].as<std::string>();
    agents::definition const* const definition = agents::find_definition(kind);
    if (definition == nullptr && kind != "auto")
        return stop(
            hpx::util::format("there are no agents of the kind '{}'", kind));

    // Locality 0 reads the model's files, once for all models of this run, so
    // that a model that replaces a lost one gets its weights like the first.
    // Before any locality is started, as it fails if a file isn't right.
    hpx::id_type weights;
#if defined(ACCRETIX_HAVE_LLAMA)
    if (vm["model-send-weights"].as<bool>())
    {
        try
        {
            weights = agents::create_weights_source(hpx::find_here(),
                vm["model-file"].as<std::string>(),
                vm["model-converted-weights"].as<std::string>())
                          .get_id();
        }
        catch (std::exception const& e)
        {
            return stop(e.what());
        }
    }
#endif

    warn_if_too_many_threads(vm);

    agents::hub_options options = hub_options_from(vm);
    agents::started_localities started;
    if (auto const why = error_of([&] { start_localities(started, vm); }))
        return stop_started(started, "the localities can't be started", *why);
    options.started = started;

    // The KV store (docs/kv-store.md) gets a part of a conversation's cache
    // after each of its steps. It is created once, so that a model created
    // again (with a new hub, or after its locality was lost) restores the
    // open conversations from it: here on locality 0, or with
    // --state-locality on the state locality, which locality 0 replaces
    // with new stores on a new locality if it is lost.
    std::function<hpx::id_type(hpx::id_type const&)> make_kv_store;
#if defined(ACCRETIX_HAVE_LLAMA)
    if (vm["model-kv-store"].as<bool>())
    {
        make_kv_store = [parts = checkpoints_from(vm).kv_parts_directory()](
                            hpx::id_type const& where) {
            return agents::create_kv_store_id(where, parts);
        };
    }
#endif
    hpx::id_type kv_store_id;
    // For tests: the state locality is killed once so many questions have an
    // answer
    kill_counts const kills = kill_counts_from(vm);
    agents::kill_after_answers kill_state;
    std::optional<agents::state_locality> state;
    if (vm["state-locality"].as<bool>())
    {
        hpx::chrono::high_resolution_timer const timer;
        if (auto const why = error_of([&] {
                state.emplace(started, make_kv_store, checkpoints_from(vm));
            }))
        {
            return stop_started(
                started, "the state locality can't be started", *why);
        }
        std::printf("started the state locality in %.3f s\n", timer.elapsed());
        kill_state = {kills.state, [&state] { return state->kill(); }};
    }
    else if (make_kv_store)
    {
        kv_store_id = make_kv_store(hpx::find_here());
    }

    // Each model that is created is the one that the performance counters show,
    // and what comes before it may be left out of a recording
    agents::model_maker const make_model =
        [make = state && make_kv_store ?
                model_maker_from(vm, *state, weights) :
                model_maker_from(vm, kv_store_id, weights)](
            hpx::id_type const& where) {
            agents::model m = make(where);
            agents::count_model(m);
            agents::trace_from_creation(m);
            return m;
        };

    std::vector<std::string> questions;
    questions.reserve(tasks.size());
    std::ranges::transform(tasks, std::back_inserter(questions),
        [](agents::known_question const& t) { return t.question; });
    agents::agent_kind const all_kind =
        definition != nullptr ? definition->kind() : agents::agent_kind{};

    // The model on a locality of its own, which locality 0 replaces with a
    // new one on a new locality if it is lost
    std::optional<agents::held_device> held;    // outlives the models
    std::optional<agents::kept_model> kept_apart;
    bool failed = false;
    try
    {
        if (model_apart(vm))
        {
            hold_device(held, vm, started);
            agents::model_maker const make_apart =
                held ? held->with_queue(make_model) : make_model;

            hpx::chrono::high_resolution_timer const timer;
            // for tests: only the first model can be created
            agents::model_maker const make_first =
                [make_apart, first = std::make_shared<std::atomic<bool>>(true)](
                    hpx::id_type const& where) {
                    if (!first->exchange(false, std::memory_order_relaxed))
                        throw std::runtime_error("--fail-next-model");
                    return make_apart(where);
                };
            kept_apart.emplace(
                vm["fail-next-model"].as<bool>() ? make_first : make_apart,
                started);
            std::printf(
                "started the model's locality, with %zu threads, in %.3f s\n",
                model_locality_from(vm).threads, timer.elapsed());
            std::fflush(stdout);    // the questions may take a long time
        }
    }
    catch (std::exception const& e)
    {
        std::fprintf(stderr, "there is no model: %s\n", e.what());
        failed = true;
    }

    // Ends the localities, once nobody uses the model and the stores any more.
    // Not in a catch block, as this waits. An exception that leaves hpx_main
    // would abort the program, and with it their orderly end.
    bool closed = true;    // the device, if there is one to close
    auto const end_localities = [&]() {
        kept_apart.reset();
        agents::finish_model_counts();    // lets go of the last model
        state.reset();
        std::size_t const names_left = agents::count_agent_names();
        if (names_left != 0)
            std::fprintf(stderr, "names of agents left: %zu\n", names_left);
        if (held)
            closed = held->close();
        if (started)
            started.finish().get();
        return names_left == 0;
    };
    if (failed)
    {
        end_localities();
        hpx::finalize();
        return 1;
    }

#if defined(ACCRETIX_HAVE_MCP)
    if (serve)
    {
        int result = 1;
        try
        {
            result = answer_mcp(vm, make_model, kept_apart, options);
        }
        catch (std::exception const& e)
        {
            std::fprintf(stderr, "--serve-mcp: %s\n", e.what());
        }
        if (!end_localities())
            result = 1;
        hpx::finalize();
        return result == 0 && !closed ? device_left_open : result;
    }
#endif

    // The hub here, or on a locality of its own that is started again if it
    // is lost
    bool const hub_locality = hub_apart(vm);
    hpx::chrono::high_resolution_timer const timer;
    agents::answered_questions answered;
    try
    {
        answered = hub_locality ?
            agents::answer_questions_apart(questions, all_kind, make_model,
                options, kills.hub, kept_apart ? &*kept_apart : nullptr,
                kills.model, kill_state, state ? &*state : nullptr) :
            kept_apart ? agents::answer_questions(questions, all_kind,
                             *kept_apart, options, kills.model, kill_state) :
                         agents::answer_questions(questions, all_kind,
                             make_model(hpx::find_here()), options);
    }
    catch (std::exception const& e)
    {
        std::fprintf(stderr, "the questions weren't answered: %s\n", e.what());
        failed = true;
    }
    double const seconds = timer.elapsed();

    if (failed)
    {
        end_localities();
        hpx::finalize();
        return 1;
    }

    // The models there were: more than one if a model's locality was lost.
    // Stops watching the model's locality before the localities end.
    std::size_t models = 0;
    if (kept_apart)
    {
        models = kept_apart->created();
        std::printf("models created: %zu\n", models);
        kept_apart.reset();
    }

    // No model is created any more, and the localities are still there
    agents::finish_model_counts();

    // The stores there were: more than one set if the state locality was
    // lost. Stops watching it before the localities end; the numbers of the
    // stores come from the last ones.
    std::size_t stores = 0;
    if (state)
    {
        try
        {
            // Waits for the next ones if they were lost, and throws if there
            // are none
            agents::state_locality::in_use const last = state->get();
            kv_store_id = last.kv_store;
            agents::conversation_store_stats const c =
                agents::conversation_store(last.conversations).stats().get();
            std::printf("conversation store: %zu conversations, %zu written, "
                        "%zu refused, owner epoch %llu\n",
                c.conversations, c.written, c.refused,
                static_cast<unsigned long long>(c.owner));
        }
        catch (std::exception const& e)
        {
            // the state locality may be lost again just now
            std::printf("conversation store: no stats: %s\n", e.what());
        }
        stores = state->created();
        std::printf("stores created on the state locality: %zu\n", stores);
        state.reset();
    }

    agents::locality_counts localities;
    if (started)
        localities = started.counts();

    // As early as possible: nothing that fails later leaves the device open
    if (held)
        closed = held->close();

    tally const t =
        print_answers(tasks, answered, seconds, vm["print-steps"].as<bool>());
    if (hub_locality)
    {
        std::printf("hubs started: %zu, agents of lost hubs released: %zu\n",
            answered.hubs, answered.released);
    }
    bool const hub_is_stored = hub_locality && vm["state-locality"].as<bool>();
    if (hub_is_stored)
    {
        std::printf("questions continued from the conversation store: %zu, "
                    "with %zu steps\n",
            t.continued, t.continued_steps);
    }
#if defined(ACCRETIX_HAVE_LLAMA)
    if (kv_store_id)
    {
        try
        {
            agents::kv_store_stats const k =
                agents::get_kv_store_stats(kv_store_id).get();
            std::printf("KV store: %zu conversations, %zu parts, %.1f MiB, "
                        "%zu parts added, %zu refused, owner epoch %llu\n",
                k.sessions, k.parts,
                static_cast<double>(k.payload_bytes) / (1024.0 * 1024.0),
                k.added, k.refused, static_cast<unsigned long long>(k.owner));
        }
        catch (hpx::exception const& e)
        {
            // on the state locality, which may be lost again just now
            std::printf("KV store: no stats: %s\n", e.what());
        }
    }
#endif

    // Locality 0 holds the references to all agents (see count_agent_names).
    // Once the hubs have finished, none may be left, otherwise agents live on.
    std::size_t const names_left = agents::count_agent_names();
    if (names_left != 0)
        std::printf("names of agents left: %zu\n", names_left);
    print_reasons_and_kinds(t, definition == nullptr);

#if defined(ACCRETIX_HAVE_TENSIX)
    bool const kernels_ok = print_tensix_counts(
        answered.outcomes, vm["expect-tensix"].as<std::string>());
#else
    bool const kernels_ok = true;
#endif

    // Prepare the end of the started localities: hpx::finalize below ends
    // those that are still there, together with this one.
    if (started)
    {
        std::printf("localities started: %zu, gone during the run: %zu\n",
            localities.started, localities.gone);
        started.finish().get();
    }
    hpx::finalize();

    // 0 only if all answers are right (unless --require-right=0), the
    // kernels ran where the tests expect, and a killed hub, model or store
    // was replaced: otherwise the test of that proves nothing
    bool const answers_ok =
        t.right == tasks.size() || !vm["require-right"].as<bool>();
    bool const kinds_ok = t.wrong_kind + t.no_decision == 0;
    bool const hubs_ok = kills.hub == 0 || answered.hubs > 1;
    if (!hubs_ok)
        std::fprintf(stderr,
            "the hub's locality was to be killed and replaced, but wasn't\n");
    bool const models_ok = kills.model == 0 || models > 1;
    if (!models_ok)
    {
        std::fprintf(stderr,
            "the model's locality was to be killed and replaced, but wasn't\n");
    }
    bool const stores_ok = kill_state.answers == 0 || stores > 1;
    if (!stores_ok)
        std::fprintf(stderr,
            "the state locality was to be killed and replaced, but wasn't\n");
    // A hub killed with questions open, and the conversation store: the new
    // hub has to continue some of them
    bool const continued_ok =
        !hub_is_stored || kills.hub == 0 || t.continued != 0;
    if (!continued_ok)
    {
        std::fprintf(stderr,
            "the hub was killed, but no question was continued from the "
            "conversation store\n");
    }
    bool const all_ok = answers_ok && kinds_ok && kernels_ok && hubs_ok &&
        models_ok && stores_ok && continued_ok && names_left == 0;
    if (all_ok && !closed)
        return device_left_open;
    return all_ok ? 0 : 1;
}

namespace {

    // The options of the program, in groups for --help
    hpx::program_options::options_description command_line_options()
    {
        using namespace hpx::program_options;

        // the defaults of the options that the hub and the localities have
        agents::hub_options const hub_defaults;
        agents::locality_options const locality_defaults;

        // clang-format off
        options_description general("General");
        general.add_options()
            ("help",
             "print these options and end; --hpx:help prints HPX's as well")
            ("questions",
             value<std::string>()->default_value("questions/heat.txt"),
             "file with a question, its answer and the accepted error in "
             "each line, separated by |, and optionally the kind of agent it "
             "is for")
            ("serve-mcp", value<std::string>()->default_value(""),
             "answer the questions of other programs on this machine "
             "instead, over MCP, until the standard input ends (--questions "
             "and --kind mean nothing then). The URL is written to this "
             "file, and the environment variable ACCRETIX_MCP_TOKEN has the "
             "token that each request has to bring. The program accretix_mcp "
             "does all this. Needs a build with ACCRETIX_WITH_MCP")
            ("kind", value<std::string>()->default_value("rod"),
             "the kind of all agents (one of the loaded kinds, for "
             "instance rod, plate or coordinator), or auto: the model "
             "decides for each question")
            ("python-tools", value<std::string>()->default_value(""),
             "files with tools written in Python, separated by commas: each "
             "is a kind of agent with the file's name. All localities read "
             "them. Needs a build with ACCRETIX_WITH_PYTHON")
            ("agents", value<std::size_t>()->default_value(hub_defaults.agents),
             "number of agents that work at the same time")
            ("max-steps",
             value<std::size_t>()->default_value(hub_defaults.max_steps),
             "steps of an agent before it gives up its question")
            ("step-timeout",
             value<std::size_t>()->default_value(static_cast<std::size_t>(
                 hub_defaults.step_timeout.count())),
             "seconds the hub waits for one step of an agent before it gives "
             "the agent up")
            ("move-every", value<std::size_t>()->default_value(0),
             "agents move to another locality after so many steps")
            ("park-every", value<std::size_t>()->default_value(0),
             "agents are stored and created again after so many steps")
            ("print-steps", flag(false),
             "print every call of a tool of each conversation, with its "
             "result, after its answer");

        options_description model("Model");
        model.add_options()
            ("places", value<std::size_t>()->default_value(4),
             "number of requests the model works on at the same time")
            ("think-us", value<std::int64_t>()->default_value(1000),
             "time the scripted model thinks about a request, in microseconds")
            ("model-file", value<std::string>()->default_value(""),
             "a language model (GGUF) instead of the scripted one, needs a "
             "build with ACCRETIX_WITH_LLAMA")
            ("model-send-weights", flag(false),
             "whether locality 0 reads the model file and sends the weights to "
             "the language model, so that the model's locality needs no file; "
             "the path is the one that locality 0 sees")
            ("model-converted-weights",
             value<std::string>()->default_value(""),
             "with --model-send-weights: the file that llama.cpp's "
             "llama-tensix-weights has made from the model file. A model on "
             "Tensix cores gets these weights and converts none itself")
            ("model-threads", value<int>()->default_value(8),
             "the number of compute threads of the language model, which are "
             "HPX threads: the model's locality gets at least as many worker "
             "threads")
            ("model-sample-on-device", flag(true),
             "whether a device that computes the language model's logits "
             "also picks the tokens, so that the logits aren't copied to the "
             "host; without effect on the CPU")
            ("model-kept", value<int>()->default_value(-1),
             "the conversations whose caches the language model keeps beyond "
             "the places; -1: one for each agent beyond the places. Each "
             "costs the memory of a place's cache; places and kept ones are "
             "at most 256")
            ("model-kv-store", flag(false),
             "whether the language model sends a part of each conversation's "
             "cache to the KV store after each step, and a model created "
             "again restores the conversations from it")
            ("model-kv-restore",
             value<std::string>()->default_value("fastest"),
             "how the cache of a conversation comes back that the language "
             "model doesn't have any more: import, from the KV store; compute, "
             "by computing it again; or fastest, the one that is probably "
             "faster, from the times of this run; needs --model-kv-store")
            ("model-kv-unified", flag(false),
             "whether all conversations of the language model share one "
             "cache, in which each grows as long as there are free cells, "
             "instead of a stream of the same size for each; a request that "
             "doesn't fit evicts conversations that don't decode, which with "
             "--model-kv-store are imported from the store on their next "
             "request; not on Tensix cores, except for a single conversation")
            ("model-kv-cells", value<std::size_t>()->default_value(0),
             "the cells of the language model's cache in all, for all "
             "conversations together; 0: 4096 for each place and each kept "
             "conversation")
            ("model-shared-prefixes", value<std::size_t>()->default_value(0),
             "how many beginnings of prompts the language model keeps for all "
             "conversations, like the instructions and tools of each kind of "
             "agent, so that it doesn't compute them again for each question; "
             "0: none")
            ("model-guess-tokens", value<int>()->default_value(0),
             "how many tokens of a reply the language model may guess in each "
             "step, at most 64, by looking up what followed the last tokens "
             "before, in the conversation and in recent replies to others: "
             "each right guess saves a step; 0: none")
            ("model-times", flag(false),
             "the language model prints how long each request has waited, read "
             "its prompt and written its reply, and how long saving and "
             "restoring its caches takes (--model-kv-store); with "
             "GGML_TENSIX_TIMES=1 in the environment of the model also the "
             "times of its backend for the Tensix cores");

        options_description localities("Localities");
        localities.add_options()
            ("start-localities", value<std::size_t>()->default_value(0),
             "localities for the agents that locality 0 starts itself before "
             "the agents begin")
            ("hub-locality", value<std::string>()->implicit_value("here"),
             "the hub, and the model unless it has a locality of its own "
             "(--model-locality), live on a locality of their own, which "
             "locality 0 starts, and starts again if it is lost: here, on "
             "this machine, or hosts, on one of the --hosts; off: on "
             "locality 0. Default: here with --model-file, unless hpxrun.py "
             "starts several localities or with --serve-mcp")
            ("model-locality", value<std::string>()->implicit_value("here"),
             "the model lives on a locality of its own, which locality 0 "
             "starts, and replaces with a new model on a new locality if it "
             "is lost: here, on this machine, or hosts, on one of the "
             "--hosts; off: next to the hub. With --hub-locality every hub "
             "uses it, so that it outlives a lost hub. Default: here with "
             "--model-file, unless hpxrun.py starts several localities")
            ("hold-card", value<std::string>()->default_value(""),
             "path of hold_card, a program of TheHPXProject's tt-metal on "
             "this machine, which has to be the card's: it opens the card "
             "once, and each model gets the card's command queue from it, so "
             "that a new model can go on after a lost one. Needs "
             "--model-locality; with --model-locality=hosts, all models run "
             "on the first of the --hosts")
            ("hold-card-dir", value<std::string>()->default_value("/tmp"),
             "an existing directory, here and on the model's host, for the "
             "files of --hold-card")
            ("hold-card-power", value<std::string>()->default_value(""),
             "print the card's power once a second while --hold-card keeps it "
             "open: the card's name in /sys/class/hwmon, for instance "
             "blackhole. Ends for good at the first value that is missing or "
             "above hpx.sensors.max_power.<name>, 600 W by default")
            ("state-locality", flag(false),
             "the stores live on a locality of their own on this machine, "
             "the state locality, which locality 0 starts, and replaces with "
             "new stores on a new locality if it is lost, from the last "
             "checkpoint with --checkpoint-dir, otherwise empty: the KV "
             "store, and with --hub-locality the conversation store, from "
             "which a new hub continues the questions of a lost one; needs "
             "--model-kv-store or --hub-locality")
            ("checkpoint-dir", value<std::string>()->default_value(""),
             "the state locality writes its stores to this directory from "
             "time to time: with --hub-locality the open conversations, with "
             "--model-kv-store the caches of the conversations; stores that "
             "replace lost ones are created from there; needs "
             "--state-locality; empty: no checkpoints")
            ("checkpoint-every",
             value<std::size_t>()->default_value(static_cast<std::size_t>(
                 agents::checkpoint_options().every.count())),
             "milliseconds between two checkpoints, at most a day")
            ("hosts", value<std::string>()->default_value(""),
             "where the started localities run, in turn, separated by "
             "commas; empty: on this machine. They are started with ssh")
            ("ssh-options", value<std::string>(),
             "further options of ssh for --hosts, for instance "
             R"("-F card.conf")")
            ("remote-program", value<std::string>(),
             "path of this program on the hosts; default: the one running "
             "here")
            ("locality-threads",
             value<std::size_t>()->default_value(locality_defaults.threads),
             "number of threads of each started locality; the model's gets "
             "--model-threads if that is more")
            ("start-timeout",
             value<std::size_t>()->default_value(static_cast<std::size_t>(
                 locality_defaults.start_timeout.count())),
             "seconds a started locality may take to connect and join")
            ("processes-file", value<std::string>(),
             "list the processes of the started localities in this new file, "
             "for --end-processes")
            ("list-early", flag(false),
             "with --processes-file: localities on this machine list "
             "themselves as soon as they start, not once they have connected. "
             "Rename the file before --end-processes: those that find none end "
             "themselves. Not with a card")
            ("end-processes", value<std::string>(),
             "do nothing but end the processes that are listed in this file "
             "and still run, after the program that has started them failed")
            ("detect-ms", value<std::size_t>()->default_value(0),
             "supervision's failure-detection timeout in milliseconds, see "
             "agents::locality_options::detect; 0: HPX's "
             "(hpx.supervision.failure_detection_timeout, 60 s by default)")
            ("leave-every", value<std::size_t>()->default_value(0),
             "a started locality leaves after so many steps of all agents "
             "together; its agents move away before; needs --start-localities")
            ("replace-gone", flag(false),
             "start a new locality for each started one that is gone; needs "
             "--start-localities");

        options_description tests("For tests");
        tests.add_options()
            ("lose-every", value<std::size_t>()->default_value(0),
             "agents are lost after so many steps, to test that they continue")
            ("kill-every", value<std::size_t>()->default_value(0),
             "a started locality is killed after so many steps of all agents "
             "together, to test that its agents continue elsewhere; needs "
             "--start-localities")
            ("kill-after", value<std::string>()->default_value(""),
             "for instance hub:10,state:20: the locality of the hub, of the "
             "model or of the stores (state) is killed once so many "
             "questions have an answer, each once, to test that a new hub, a "
             "new model or new stores go on with the others. Each needs its "
             "locality: --hub-locality, --model-locality, or "
             "--state-locality with one of the other two")
            ("fail-next-model", flag(false),
             "with --kill-after=model: the new model can't be created, to "
             "test that the other questions end with an error")
            ("require-right", flag(true),
             "0: the exit code doesn't depend on the answers, for tests with "
             "a small language model that check the rest (the KV store, the "
             "localities)");
        // clang-format on

        options_description desc("accretix [options]");
        desc.add(general).add(model).add(localities).add(tests);
#if defined(ACCRETIX_HAVE_TENSIX)
        desc.add(agents::tensix::command_line_options());
#endif
        return desc;
    }

    // Prints why this process isn't in the list of processes. Nobody would end
    // it, so it must not wait for somebody who has stopped reading stderr:
    // after a second, SIGALRM ends it.
    void report_unlisted(char const* const what)
    {
        std::signal(SIGALRM, SIG_DFL);
        ::alarm(1);
        std::fprintf(stderr, "%s\n", what);
        ::alarm(0);
    }

    // A locality that was started on this machine lists itself for
    // --end-processes, if locality 0 asks for it (--list-early). Before HPX
    // starts: if locality 0 fails while this one is still connecting, nobody
    // else knows it. Returns false if this process has to end, as the listed
    // ones are being ended already.
    bool list_this_process(int const argc, char* argv[])
    {
        constexpr std::string_view processes_file = "--processes-file=";
        std::string file;
        bool connects = false;
        for (std::string_view const arg : std::span(argv, argc).subspan(1))
        {
            if (arg.starts_with(processes_file))
                file = arg.substr(processes_file.size());
            connects = connects || arg == "--hpx:connect";
        }
        if (!connects || file.empty())
            return true;

        try
        {
            if (agents::detail::add_to_list(
                    file, {.identity = agents::detail::this_process()}))
                return true;
            report_unlisted(
                "a started locality ends, as AccretiX has failed meanwhile");
            return false;
        }
        catch (std::exception const& e)
        {
            // it works without that
            report_unlisted(
                hpx::util::format("a started process isn't listed, and may be "
                                  "left behind if locality 0 fails: {}",
                    e.what())
                    .c_str());
            return true;
        }
    }
}    // namespace

int main(int argc, char* argv[])
{
    if (!list_this_process(argc, argv))
        return EXIT_FAILURE;

    hpx::program_options::options_description const desc =
        command_line_options();

    // Before HPX starts, which would list its own options as well, and take
    // the cores
    if (std::find(argv + 1, argv + argc, std::string_view("--help")) !=
        argv + argc)
    {
        std::cout << desc << std::flush;
        return 0;
    }

    hpx::init_params params;
    params.desc_cmdline = desc;

    // AGAS collects up to 4096 changes of reference counts by default before
    // it sends them, so a released agent may live on for long. With 1, an
    // agent that nobody refers to ends at once, wherever it is. It holds a
    // Tensix core, and a hub releases its agents as soon as their questions
    // are answered.
    //
    // Localities that the program starts connect to it while it runs
    // (--start-localities and others). HPX accepts them only with this
    // setting, the default here, which --hpx:ini can change.
    //
    // Not with --end-processes: that needs nobody else, and HPX would open the
    // port, which the processes to end or another instance may still use.
    bool const only_ends =
        std::any_of(argv + 1, argv + argc, [](std::string_view const arg) {
            return arg.starts_with("--end-processes");
        });
    params.cfg = {"hpx.agas.max_pending_refcnt_requests!=1",
        only_ends ? "hpx.expect_connecting_localities=0" :
                    "hpx.expect_connecting_localities=1"};

    // The kinds of agents are found on every locality, also where hpx_main
    // doesn't run, so the files with Python tools are in the configuration
    constexpr std::string_view python_tools = "--python-tools";
    for (int i = 1; i != argc; ++i)
    {
        std::string_view files = argv[i];
        if (!files.starts_with(python_tools))
            continue;
        files.remove_prefix(python_tools.size());
        if (files.starts_with('='))
            files.remove_prefix(1);
        else if (files.empty() && i + 1 != argc)
            files = argv[i + 1];
        params.cfg.push_back(
            hpx::util::format("accretix.python_tools!={}", files));
    }

    // Locality 0 shares the machine with those that it starts, for the model,
    // the stores and others, so by default it doesn't take all cores, as HPX
    // would. HPX reads this variable where nothing else sets the number of
    // threads: --hpx:threads, a configuration, or a batch job's number of
    // cores. If it is set already, it stays.
    unsigned int const threads =
        std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    ::setenv("HPX_NUM_WORKER_THREADS", std::to_string(threads).c_str(), 0);

#if defined(ACCRETIX_HAVE_TENSIX)
    // Every locality sets up its pool of Tensix cores when it starts, also
    // those that hpxrun.py starts, where hpx_main doesn't run, and releases
    // it before HPX ends. --end-processes needs none, and must not touch a card
    // that another instance uses.
    if (!only_ends)
    {
        params.startup = [&desc] { agents::tensix::start_locality(desc); };
        params.shutdown = [] { agents::tensix::stop_locality(); };
    }
#endif

    // The performance counters of the model
    if (!only_ends)
        hpx::register_pre_startup_function(&agents::install_model_counters);

    // Localities may be killed while the application runs. Messages to them
    // fail then, and HPX ignores the failure if nobody waits for it.
    //
    // hpx.enable_fault_tolerance must stay off: with it, the TCP parcelport
    // keeps messages to a locality it can't connect to queued for good,
    // instead of failing them. Supervision waits for such a message when it
    // checks the localities, and then never notices that one has gone.
    return hpx::init(argc, argv, params);
}
