//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The program: reads questions with known answers, lets the agents answer them,
// and compares. It is started with hpxrun.py, on one or several localities.
// hpx_main runs on the first one, the host, and on the localities that the
// host starts later. Those started by hpxrun.py only wait for agents.

#include <hpx/hpx.hpp>
#include <hpx/hpx_init.hpp>
#include <hpx/include/process.hpp>
#include <hpx/modules/string_util.hpp>

#include "agents/definition.hpp"
#include "agents/hub.hpp"
#include "agents/localities.hpp"
#include "model/model.hpp"

#if defined(ACCRETIX_HAVE_LLAMA)
#include "model/kv_store_stats.hpp"
#endif

#if defined(ACCRETIX_HAVE_TENSIX)
#include "tensix/kernel_statistics.hpp"
#include "tensix/setup.hpp"
#endif

#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

    // A line of the file: question | right answer | accepted error, and
    // optionally | the kind of agent it is for. The agents only get the
    // question.
    struct task
    {
        std::string question;
        double right;
        double error;
        std::string kind;    // empty if the file doesn't have it
    };

    // Leaves out empty lines, and comments, which start with #
    std::vector<task> read_tasks(std::string const& name)
    {
        std::ifstream in(name);
        std::vector<task> tasks;
        for (std::string line; std::getline(in, line); /**/)
        {
            // the last column is a number or a kind
            std::string kind;
            auto const last = line.find_first_not_of(" |", line.rfind('|'));
            if (last != std::string::npos && line[0] != '#' &&
                std::isalpha(static_cast<unsigned char>(line[last])))
            {
                kind = line.substr(last, line.find_last_not_of(' ') + 1 - last);
                line.erase(line.rfind('|'));
            }

            auto const second = line.rfind('|');
            auto const first = line.rfind('|', second - 1);
            if (line.empty() || line[0] == '#' || first == std::string::npos)
                continue;
            tasks.push_back(
                {line.substr(0, line.find_last_not_of(" |", first) + 1),
                    std::stod(line.substr(first + 1)),
                    std::stod(line.substr(second + 1)), std::move(kind)});
        }
        return tasks;
    }

    // "a,b,c" -> {"a", "b", "c"}, and "" -> {}
    std::vector<std::string> split(std::string const& list)
    {
        // char_separator drops empty items by default
        hpx::string_util::char_separator const separator(",");
        hpx::string_util::tokenizer const items(list, separator);
        return {items.begin(), items.end()};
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
    // A locality that the host has started: it starts its supervision and
    // returns, and runs the agents placed there until it leaves or the
    // application ends.
    if (hpx::get_locality_id() != 0)
    {
        return agents::run_started_locality(
            std::chrono::milliseconds(vm["detect-ms"].as<std::size_t>()));
    }

    auto const tasks = read_tasks(vm["questions"].as<std::string>());
    if (tasks.empty())
    {
        std::printf("no questions\n");
        hpx::finalize();
        return 1;
    }

    // The kinds of agents are plugins (agents/agent_factory.hpp). Without
    // them, for instance in a copy of the program without lib/hpx, there is
    // nothing to ask.
    if (agents::all_definitions().empty())
    {
        std::printf("no kinds of agents are loaded: their plugin libraries "
                    "(libhpx_accretix_*.so) belong in ../lib/hpx, seen from "
                    "the directory of the program\n");
        hpx::finalize();
        return 1;
    }

    // "auto" is no kind: the model decides for each question
    std::string const kind = vm["kind"].as<std::string>();
    agents::definition const* const definition = agents::find_definition(kind);
    if (definition == nullptr && kind != "auto")
    {
        std::printf("there are no agents of the kind '%s'\n", kind.c_str());
        hpx::finalize();
        return 1;
    }

    // The KV store keeps the caches of the language model's conversations,
    // so it needs that model with sessions
    bool const use_kv_store = vm["model-kv-store"].as<bool>();
    if (use_kv_store &&
        (vm["model-file"].as<std::string>().empty() ||
            !vm["model-sessions"].as<bool>()))
    {
        std::printf("--model-kv-store needs --model-file and "
                    "--model-sessions\n");
        hpx::finalize();
        return 1;
    }
#if !defined(ACCRETIX_HAVE_LLAMA)
    if (use_kv_store)
    {
        std::printf("--model-kv-store needs a build with "
                    "ACCRETIX_WITH_LLAMA\n");
        hpx::finalize();
        return 1;
    }
#endif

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

    // The localities the host starts itself, before the agents begin. They
    // run this program as well. The hub's own locality is one of them.
    agents::started_localities started;
    std::size_t const start = vm["start-localities"].as<std::size_t>();
    bool const hub_locality = vm["hub-locality"].as<bool>();
    if (start != 0 || hub_locality)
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
        lo.arguments.push_back("--hpx:threads=" +
            std::to_string(vm["locality-threads"].as<std::size_t>()));
        lo.start_timeout =
            std::chrono::seconds(vm["start-timeout"].as<std::size_t>());

        // the started localities watch the hub as well, with the same time
        lo.detect =
            std::chrono::milliseconds(vm["detect-ms"].as<std::size_t>());
        lo.arguments.push_back(
            "--detect-ms=" + std::to_string(lo.detect.count()));

#if defined(ACCRETIX_HAVE_TENSIX)
        // the started localities set up their pools of Tensix cores alike
        for (std::string& o : agents::tensix::options_to_pass_on(vm))
            lo.arguments.push_back(std::move(o));
#endif

        started = agents::create_started_localities(std::move(lo));
        hpx::chrono::high_resolution_timer const timer;
        for (std::size_t i = 0; i != start; ++i)
            started.start();
        std::printf(
            "started %zu localities in %.3f s\n", start, timer.elapsed());
        options.started = started;
    }

    // The model lives next to the hub, with its id managed on locality 0
    // (see server::model). All agents share it: a language model if a model
    // file is given, otherwise the scripted replacement.
    std::string const model_file = vm["model-file"].as<std::string>();

    // With sessions, every agent's conversation keeps its cache: as many
    // sequences beyond the places as agents beyond them, unless given.
    std::size_t const places = vm["places"].as<std::size_t>();
    std::size_t const agents_count = vm["agents"].as<std::size_t>();
    std::size_t const model_kept = !vm["model-sessions"].as<bool>() ?
        0 :
        vm["model-kept"].as<int>() >= 0 ?
        static_cast<std::size_t>(vm["model-kept"].as<int>()) :
        agents_count > places ? agents_count - places :
                                0;
    // The KV store (AccretiX-study, chapter 04) gets a part of a
    // conversation's cache after each of its steps. It is created once, here
    // on locality 0, so that a model created again (with a new hub, or after
    // its locality was lost) restores the open conversations from it.
    hpx::id_type kv_store_id;
#if defined(ACCRETIX_HAVE_LLAMA)
    if (use_kv_store)
        kv_store_id = agents::create_kv_store_id(hpx::find_here());
#endif

    auto const make_model = [&](hpx::id_type const& where) {
        auto const place = hpx::named_target(where, hpx::find_root_locality());
        return model_file.empty() ?
            hpx::new_<agents::model>(
                place, places, vm["think-us"].as<std::int64_t>()) :
            hpx::new_<agents::model>(place, model_file, places,
                vm["model-threads"].as<int>(), vm["model-grammar"].as<bool>(),
                vm["model-sessions"].as<bool>(), model_kept,
                vm["model-prefix-stats"].as<std::string>(),
                vm["model-kv-unified"].as<bool>(),
                vm["model-kv-cells"].as<std::size_t>(), kv_store_id);
    };

    std::vector<std::string> questions;
    for (task const& t : tasks)
        questions.push_back(t.question);
    agents::agent_kind const all_kind =
        definition != nullptr ? definition->kind() : agents::agent_kind{};

    // The hub here, or on a locality of its own that is started again if it
    // is lost
    hpx::chrono::high_resolution_timer const timer;
    std::vector<agents::outcome> outcomes;
    std::size_t requests = 0, hubs = 1, released = 0;
    if (hub_locality)
    {
        agents::answers_apart a =
            agents::answer_questions_apart(questions, all_kind, make_model,
                options, vm["kill-hub-after"].as<std::size_t>());
        outcomes = std::move(a.outcomes);
        requests = a.requests;
        hubs = a.hubs;
        released = a.released;
    }
    else
    {
        agents::model const m = make_model(hpx::find_here());
        outcomes = agents::answer_questions(questions, all_kind, m, options);
        requests = m.get_requests();
    }
    double const seconds = timer.elapsed();

    // Print the questions with the answers, and count.
    std::size_t right = 0, moved = 0, parked = 0, restored = 0, cleared = 0;
    std::size_t decided = 0, wrong_kind = 0, no_decision = 0;
    std::map<std::string, std::size_t> reasons;    // for lost agents
    std::map<std::uint32_t, std::size_t> steps;    // on each locality
    for (std::size_t i = 0; i != tasks.size(); ++i)
    {
        auto const& c = outcomes[i].history;
        bool const ok = c.is_done() &&
            std::abs(c.answer() - tasks[i].right) <= tasks[i].error;
        if (c.is_done())
        {
            std::printf("%s\n    %.2f%s\n", c.question.c_str(), c.answer(),
                ok ? "" : ", this is wrong");
        }
        else
        {
            std::printf("%s\n    no answer\n", c.question.c_str());
        }

        // Counted separately from the answers: an agent of the wrong kind
        // can't give a right one.
        if (!outcomes[i].routing.steps.empty())
        {
            if (c.kind.name.empty())
            {
                ++no_decision;
                std::printf("    no decision for a kind of agent\n");
            }
            else if (++decided;
                !tasks[i].kind.empty() && c.kind.name != tasks[i].kind)
            {
                ++wrong_kind;
                std::printf("    the %s agent is wrong for this\n",
                    c.kind.name.c_str());
            }
        }

        right += ok ? 1 : 0;
        moved += outcomes[i].moved;
        parked += outcomes[i].parked;
        restored += outcomes[i].restored;
        cleared += outcomes[i].cleared;
        for (std::string const& reason : outcomes[i].reasons)
            ++reasons[reason];
        for (agents::step const& s : c.steps)
            ++steps[s.locality];
    }

    std::printf("%zu of %zu right, %zu requests to the model, %zu moves, %zu "
                "parked, %zu restored, %zu cleared, %.3f s\nsteps on each "
                "locality:",
        right, tasks.size(), requests, moved, parked, restored, cleared,
        seconds);
    for (auto const& [locality, n] : steps)
        std::printf(" %u: %zu", locality, n);
    std::printf("\n");
    if (hub_locality)
    {
        std::printf("hubs started: %zu, agents of lost hubs released: %zu\n",
            hubs, released);
    }
#if defined(ACCRETIX_HAVE_LLAMA)
    if (kv_store_id)
    {
        agents::kv_store_stats const k =
            agents::get_kv_store_stats(kv_store_id);
        std::printf("KV store: %zu conversations, %zu parts, %.1f MiB, %zu "
                    "parts added, %zu refused, owner epoch %llu\n",
            k.sessions, k.parts,
            static_cast<double>(k.payload_bytes) / (1024.0 * 1024.0), k.added,
            k.refused, static_cast<unsigned long long>(k.owner));
    }
#endif

    // Locality 0 holds the references to all agents (see agent_names). Once
    // the hubs have finished, none may be left, otherwise agents live on.
    std::size_t const names_left = agents::count_agent_names();
    if (names_left != 0)
        std::printf("names of agents left: %zu\n", names_left);
    for (auto const& [reason, n] : reasons)
        std::printf("lost %zu times: %s\n", n, reason.c_str());

    if (definition == nullptr)
    {
        std::printf("kinds of agents: %zu decided, %zu of them wrong, %zu "
                    "not decided\n",
            decided, wrong_kind, no_decision);
    }

#if defined(ACCRETIX_HAVE_TENSIX)
    bool const kernels_ok =
        print_tensix_counts(outcomes, vm["expect-tensix"].as<std::string>());
#else
    bool const kernels_ok = true;
#endif

    // Prepare the end of the started localities: hpx::finalize below ends
    // those that are still there, together with this one.
    if (started)
    {
        std::printf("localities started: %zu, gone during the run: %zu\n",
            started.started(), started.gone());
        started.finish().get();
    }

    // 0 only if all answers are right, the kernels ran where the tests
    // expect, and a killed hub was replaced: otherwise the test of that
    // proves nothing
    hpx::finalize();
    bool const kinds_ok = wrong_kind + no_decision == 0;
    bool const hubs_ok =
        vm["kill-hub-after"].as<std::size_t>() == 0 || hubs > 1;
    if (!hubs_ok)
        std::printf("the hub's locality was to be killed, but wasn't\n");
    return right == tasks.size() && kinds_ok && kernels_ok && hubs_ok &&
            names_left == 0 ?
        0 :
        1;
}

int main(int argc, char* argv[])
{
    using namespace hpx::program_options;

    options_description desc("accretix [options]");
    // clang-format off
    desc.add_options()
        ("questions", value<std::string>()->default_value("questions/heat.txt"),
         "file with a question, its answer and the accepted error in each line")
        ("kind", value<std::string>()->default_value("rod"),
         "the kind of all agents, rod or plate, or auto: the model decides for "
         "each question")
        ("agents", value<std::size_t>()->default_value(16),
         "number of agents that work at the same time")
        ("places", value<std::size_t>()->default_value(4),
         "number of requests the model works on at the same time")
        ("think-us", value<std::int64_t>()->default_value(1000),
         "time the scripted model thinks about a request, in microseconds")
        ("model-file", value<std::string>()->default_value(""),
         "a language model (GGUF) instead of the scripted one, needs a build "
         "with ACCRETIX_WITH_LLAMA")
        ("model-threads", value<int>()->default_value(8),
         "the number of compute threads of the language model, which are "
         "HPX threads: HPX needs at least as many worker threads")
        ("model-grammar", value<bool>()->default_value(false),
         "whether the language model may only write valid calls of tools; "
         "it then can't write arithmetic into an argument, which it "
         "prefers for differences")
        ("model-sessions", value<bool>()->default_value(true),
         "whether the language model keeps the cache of each agent's "
         "conversation between its steps, so that a step prefills only "
         "what is new")
        ("model-kept", value<int>()->default_value(-1),
         "the conversations whose caches the language model keeps beyond "
         "the places, with sessions; -1: one for each agent beyond the "
         "places. Each costs the memory of a place's cache; places and kept "
         "ones are at most 256")
        ("model-kv-store", value<bool>()->default_value(false),
         "whether the language model sends a part of each conversation's "
         "cache to the KV store after each step, and a model created again "
         "restores the conversations from it; needs --model-sessions")
        ("model-kv-unified", value<bool>()->default_value(false),
         "whether all conversations of the language model share one cache, "
         "in which each grows as long as there are free cells, instead of "
         "a stream of the same size for each; a request that doesn't fit "
         "evicts conversations that don't decode, which with --model-kv-store "
         "are imported from the store on their next request")
        ("model-kv-cells", value<std::size_t>()->default_value(0),
         "the cells of the language model's cache in all, for all "
         "conversations together; 0: 4096 for each place and each kept "
         "conversation")
        ("model-prefix-stats", value<std::string>()->default_value(""),
         "a file for a measurement of the prefill that sessions save: one "
         "line for each request, with what it shares with the previous "
         "request of its conversation and how the engine admitted it")
        ("move-every", value<std::size_t>()->default_value(0),
         "agents move to another locality after so many steps")
        ("park-every", value<std::size_t>()->default_value(0),
         "agents are stored and created again after so many steps")
        ("lose-every", value<std::size_t>()->default_value(0),
         "agents are lost after so many steps, to test that they continue")
        ("start-localities", value<std::size_t>()->default_value(0),
         "localities the host starts itself before the agents begin; needs "
         "--hpx:expect-connecting-localities")
        ("hosts", value<std::string>()->default_value(""),
         "where the started localities run, in turn, separated by commas; "
         "empty: on this machine. They are started with ssh")
        ("ssh-options", value<std::string>(),
         "further options of ssh for --hosts, for instance \"-F card.conf\"")
        ("remote-program", value<std::string>(),
         "path of this program on the hosts; default: the one running here")
        ("locality-threads", value<std::size_t>()->default_value(4),
         "number of threads of each started locality")
        ("start-timeout", value<std::size_t>()->default_value(60),
         "seconds a started locality may take to connect and join")
        ("detect-ms", value<std::size_t>()->default_value(0),
         "milliseconds without an answer after which supervision takes a "
         "started locality for gone; 0: HPX's default, 60 s")
        ("kill-every", value<std::size_t>()->default_value(0),
         "a started locality is killed after so many steps of all agents "
         "together, to test that its agents continue elsewhere")
        ("leave-every", value<std::size_t>()->default_value(0),
         "a started locality leaves after so many steps of all agents "
         "together; its agents move away before")
        ("replace-gone",
         value<bool>()->default_value(false)->implicit_value(true),
         "start a new locality for each started one that is gone")
        ("step-timeout", value<std::size_t>()->default_value(600),
         "seconds the hub waits for one step of an agent before it gives "
         "the agent up")
        ("hub-locality",
         value<bool>()->default_value(false)->implicit_value(true),
         "the model and the hub live on a locality of their own, which the "
         "host starts, and starts again if it is lost; needs "
         "--hpx:expect-connecting-localities")
        ("kill-hub-after", value<std::size_t>()->default_value(0),
         "with --hub-locality: its locality is killed once so many questions "
         "have an answer, to test that a new hub answers the others");
    // clang-format on

#if defined(ACCRETIX_HAVE_TENSIX)
    desc.add(agents::tensix::command_line_options());
#endif

    hpx::init_params params;
    params.desc_cmdline = desc;

    // AGAS collects up to 4096 changes of reference counts by default before
    // it sends them, so a released agent may live on for long. With 1, an
    // agent that nobody refers to ends at once, wherever it is. It holds a
    // Tensix core, and a hub releases its agents as soon as their questions
    // are answered.
    params.cfg = {"hpx.agas.max_pending_refcnt_requests!=1"};

#if defined(ACCRETIX_HAVE_TENSIX)
    // Every locality sets up its pool of Tensix cores when it starts, also
    // those that hpxrun.py starts, where hpx_main doesn't run, and releases
    // it before HPX ends
    params.startup = [&desc] { agents::tensix::start_locality(desc); };
    params.shutdown = [] { agents::tensix::stop_locality(); };
#endif

    // Localities may be killed while the application runs. Messages to them
    // fail then, and HPX ignores the failure if nobody waits for it.
    //
    // hpx.enable_fault_tolerance must stay off: with it, the TCP parcelport
    // keeps messages to a locality it can't connect to queued for good,
    // instead of failing them. Supervision waits for such a message when it
    // checks the localities, and then never notices that one has gone.
    return hpx::init(argc, argv, params);
}
