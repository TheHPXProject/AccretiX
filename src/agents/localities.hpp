//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The localities that the hub starts while the application runs: on this
// machine, or on other hosts like the nodes of the card. None of them has to
// exist when the hub starts.
//
// Each new locality connects to the hub, and the hub adds it to HPX's
// supervision. Supervision tells when a locality is gone, for instance because
// it was killed. Agents are placed only on localities that are still there.
//
// The other side, the part that runs on a started locality, is
// run_started_locality() below.

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/supervision_dispatch.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace agents {

    // How the localities are started
    struct locality_options
    {
        // the program, normally this one. On other hosts, its path there
        std::string program;

        // where the localities run, in turn. Empty: on this machine
        std::vector<std::string> hosts;

        // further options of ssh, which starts the localities on the hosts,
        // for instance {"-F", "card-ssh.conf"}. ssh uses the first value it
        // gets for an option, so these come before HPX's own.
        std::vector<std::string> ssh_options;

        // further arguments of each locality, for instance --hpx:threads=4
        std::vector<std::string> arguments;

        // how long a new locality may take until it has connected and joined.
        // HPX's launch_connecting_locality has no limit of its own.
        std::chrono::seconds start_timeout{60};

        // how long a locality may take to end once it was asked to leave.
        // After that, its process is ended.
        std::chrono::seconds leave_timeout{10};

        // How long supervision waits for an answer of a locality before it
        // takes it for gone. Zero: HPX's default of 60 s. The started
        // localities need the same value, see run_started_locality().
        std::chrono::milliseconds detect{0};
    };

    class localities;    // does the work, see localities.cpp

    namespace server {

        // The localities that locality 0 has started, and the HPX supervision
        // that watches them. Lives on locality 0, the hub uses it through the
        // client below, wherever the hub lives.
        //
        // The tokens of occupy() can't cross localities, so they are kept
        // here, and the hub refers to them by number. If the hub's locality is
        // lost, its tokens are released, otherwise no locality could leave.
        struct started_localities
          : hpx::components::component_base<started_localities>
        {
            started_localities();    // refers to nothing, only needed by HPX

            // Starts the supervision of this locality, which the localities
            // that are started later join.
            explicit started_localities(locality_options options);

            // Calls finish() if that hasn't happened yet
            ~started_localities();

            // see the client below
            std::vector<hpx::supervision::joined_peer> alive() const;
            std::size_t started() const;
            std::size_t gone() const;
            hpx::supervision::joined_peer start(bool for_agents) const;
            hpx::future<hpx::id_type> when_gone(
                hpx::id_type const& locality) const;
            bool wait_until_unusable(hpx::id_type const& locality) const;
            bool leaving(hpx::id_type const& locality) const;
            hpx::future<void> leave(hpx::id_type const& locality) const;
            bool kill(hpx::id_type const& locality) const;
            void finish();

            // Counts an agent on a locality until release() is called with
            // the returned number, or until the given locality of the holder
            // is gone. 0 for a locality that wasn't started here.
            std::uint64_t occupy(
                hpx::id_type const& locality, hpx::id_type const& holder);
            void release(std::uint64_t token);

            HPX_DEFINE_COMPONENT_ACTION(started_localities, alive)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, started)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, gone)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, start)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, when_gone)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, wait_until_unusable)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, leaving)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, leave)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, kill)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, finish)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, occupy)
            HPX_DEFINE_COMPONENT_ACTION(started_localities, release)

        private:
            struct tokens;    // the tokens of occupy(), with their holders

            // Both are shared with callbacks that may run after this object
            // has ended
            std::shared_ptr<localities> started_;
            std::shared_ptr<tokens> tokens_;
        };
    }    // namespace server

    // The client: refers to the started localities on locality 0, and works
    // from any locality. An empty one stands for no started localities, for
    // instance with hpxrun.py.
    //
    // Most functions wait for the answer. The hub calls them only on its own
    // HPX threads.
    class started_localities
      : public hpx::components::client_base<started_localities,
            server::started_localities>
    {
        using base_type = hpx::components::client_base<started_localities,
            server::started_localities>;

    public:
        started_localities() = default;
        started_localities(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit started_localities(hpx::id_type const& id)
          : base_type(id)
        {
        }

        // Starts one more locality, on the next host in turn, and waits until
        // it has connected and joined the supervision. Returns how locality 0
        // has joined it: its id (target), and its epoch (join_epoch), which
        // calls through supervision need, see hpx::supervision::dispatch_work.
        //
        // \param for_agents  false: no agent is placed there, alive() leaves
        //                    it out. For the hub's own locality.
        //
        // Throws if that takes longer than the start_timeout of the options.
        // A locality that connects after that isn't used.
        hpx::supervision::joined_peer start(bool for_agents = true) const;

        // The localities that were started for agents and are still there,
        // are not about to leave, and aren't suspected by supervision of being
        // lost, with their epochs (see start)
        std::vector<hpx::supervision::joined_peer> alive() const;

        // How many were started so far, and how many of them are gone
        std::size_t started() const;
        std::size_t gone() const;

        // Becomes ready when the given locality is gone: it has ended, was
        // killed, or doesn't answer the supervision any more. Holds the
        // locality's id. Holds an error for a locality that wasn't started on
        // locality 0.
        hpx::shared_future<hpx::id_type> when_gone(
            hpx::id_type const& locality) const;

        // Waits until supervision suspects the given locality of being lost,
        // or it is gone, at most a little longer than supervision takes to
        // suspect a locality. Returns whether it is suspected or gone; false
        // also for a locality that wasn't started on locality 0.
        //
        // For a call to the locality that failed: if the locality is about
        // to be lost, the next agent shouldn't go there.
        bool wait_until_unusable(hpx::id_type const& locality) const;

        // Counts an agent on a locality, as long as the returned token exists,
        // on any locality. A locality leaves only once no token for it exists
        // any more. Returns nothing for a locality that wasn't started on
        // locality 0.
        std::shared_ptr<void> occupy(hpx::id_type const& locality) const;

        // Whether a locality is about to leave: its agents have to move away
        bool leaving(hpx::id_type const& locality) const;

        // Lets a started locality leave on purpose. From now on, no agent is
        // placed there. Once no agent is there any more (see occupy), the
        // locality is asked to leave. The returned future becomes ready when
        // it is gone.
        hpx::future<void> leave(hpx::id_type const& locality) const;

        // Kills a started locality, for tests: it ends at once, without
        // telling anybody, as if it had crashed. Supervision notices it
        // after the time set by the detect option.
        //
        // Returns false if it wasn't started on locality 0, or was killed
        // already.
        bool kill(hpx::id_type const& locality) const;

        // Prepares the end of the application, when the hub has finished:
        // waits for the localities that leave, ends those that supervision
        // took for lost, and removes those that were killed. Becomes ready
        // once only localities that are there are left. hpx::finalize on
        // locality 0 then ends them together with this one.
        hpx::future<void> finish() const;
    };

    // Creates the started localities, with none started yet, on this
    // locality. Call it on locality 0.
    started_localities create_started_localities(locality_options options);

    // Runs on a locality that the hub has started, as its hpx_main: starts
    // the supervision, which the hub joins, and returns at once with the exit
    // code of hpx_main. The locality runs on until the hub asks it to leave,
    // hpx::finalize on locality 0 ends it, or the hub is lost.
    //
    // \param detect  as in locality_options: the localities watch each other,
    //                 so all of them need the same value
    int run_started_locality(std::chrono::milliseconds detect);
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::alive_action,
    agents_started_alive_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::started_action,
    agents_started_started_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::gone_action, agents_started_gone_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::start_action,
    agents_started_start_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::when_gone_action,
    agents_started_when_gone_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::wait_until_unusable_action,
    agents_started_wait_until_unusable_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::leaving_action,
    agents_started_leaving_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::leave_action,
    agents_started_leave_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::kill_action, agents_started_kill_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::finish_action,
    agents_started_finish_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::occupy_action,
    agents_started_occupy_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::started_localities::release_action,
    agents_started_release_action)
