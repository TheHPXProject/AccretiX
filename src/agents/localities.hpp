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

#include <chrono>
#include <cstddef>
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

    // The localities that the hub has started, and the HPX supervision that
    // watches them. Only the hub uses this, on locality 0.
    class localities
    {
    public:
        // Starts the supervision of this locality, which the localities that
        // are started later join.
        explicit localities(locality_options options);

        // Asks all localities that are still there to leave, and waits until
        // they have ended.
        ~localities();

        localities(localities const&) = delete;
        localities& operator=(localities const&) = delete;

        // Starts one more locality, on the next host in turn, and waits until
        // it has connected and joined the supervision. Returns its id.
        //
        // Throws if that takes longer than the start_timeout of the options.
        // A locality that connects after that isn't used.
        hpx::id_type start() const;

        // The localities that were started and are still there, are not
        // about to leave, and aren't suspected by supervision of being lost
        std::vector<hpx::id_type> alive() const;

        // How many were started so far, and how many of them are gone
        std::size_t started() const;
        std::size_t gone() const;

        // Becomes ready when the given locality is gone: it has ended, was
        // killed, or doesn't answer the supervision any more. Holds the
        // locality's id.
        hpx::shared_future<hpx::id_type> when_gone(
            hpx::id_type const& locality) const;

        // Waits until supervision suspects the given locality of being lost,
        // or it is gone, at most a little longer than supervision takes to
        // suspect a locality. Returns whether it is suspected or gone; false
        // also for a locality that wasn't started here.
        //
        // For a call to the locality that failed: if the locality is about
        // to be lost, the next agent shouldn't go there.
        bool wait_until_unusable(hpx::id_type const& locality) const;

        // Counts an agent on a locality, as long as the returned token exists.
        // A locality leaves only once no token for it exists any more. Returns
        // nothing for a locality that wasn't started here.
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
        // Returns false if it wasn't started here, or was killed already.
        bool kill(hpx::id_type const& locality) const;

    private:
        struct data;    // the state, shared with the callbacks
        std::shared_ptr<data> data_;
    };

    // Runs on a locality that the hub has started, as its hpx_main: joins the
    // supervision, and waits until the hub asks it to leave. Returns the exit
    // code of hpx_main.
    //
    // \param detect  as in locality_options: the localities watch each other,
    //                 so all of them need the same value
    int run_started_locality(std::chrono::milliseconds detect);
}    // namespace agents
