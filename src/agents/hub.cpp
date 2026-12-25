//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/include/component_storage.hpp>

#include "agents/hub.hpp"

#include "agents/agent.hpp"
#include "agents/agent_factory.hpp"
#include "agents/conversation.hpp"
#include "agents/definition.hpp"
#include "agents/router.hpp"
#include "model/model.hpp"

#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::hub>, agents_hub)
HPX_REGISTER_ACTION(agents::server::hub::ask_action, agents_hub_ask_action)
HPX_REGISTER_ACTION(
    agents::server::hub::finish_action, agents_hub_finish_action)

namespace agents {

    namespace {

        // Where the next agent lives: on the other localities in turn. Without
        // any, all agents stay here.
        //
        // This asks each time, as localities can join and leave while the
        // application runs. If the hub has started localities, only those
        // that are still there are used. The host itself is only used if it
        // is alone: it must not fail, so it shouldn't do more than managing
        // the agents.
        //
        // Returns the locality with its epoch, for the calls through
        // supervision. Supervision here hasn't joined the localities of
        // hpxrun.py, nor this one: their epoch is unjoined_epoch, calls to
        // them don't go through supervision (see do_step).
        hpx::supervision::joined_peer next_place(hub_options const& options)
        {
            static std::atomic<std::size_t> next{0};

            std::vector<hpx::supervision::joined_peer> places;
            if (options.started && options.started.started() != 0)
            {
                places = options.started.alive();
            }
            else
            {
                for (hpx::id_type const& l : hpx::find_remote_localities())
                {
                    places.push_back(hpx::supervision::joined_peer{.target = l,
                        .join_epoch = hpx::supervision::unjoined_epoch});
                }
            }
            if (places.empty())
            {
                return hpx::supervision::joined_peer{.target = hpx::find_here(),
                    .join_epoch = hpx::supervision::unjoined_epoch};
            }
            // Only a counter: it orders nothing else, so relaxed suffices
            return places[next.fetch_add(1, std::memory_order_relaxed) %
                places.size()];
        }

        // An agent, and the locality it lives on. The hub chooses the place
        // itself, so it knows it without asking AGAS. Its id names locality 0,
        // which manages it, not the place (see create).
        struct placed_agent
        {
            agent a;

            // the locality, with the epoch for the calls through supervision
            // (see next_place)
            hpx::supervision::joined_peer place;

            // counts the agent on a started locality, which leaves only once
            // no agent is there any more (see localities::occupy)
            std::shared_ptr<void> occupancy;
        };

        // An agent that is placed on a locality
        placed_agent placed(agent a, hpx::supervision::joined_peer const& place,
            hub_options const& options)
        {
            std::shared_ptr<void> occupancy;
            if (options.started)
                occupancy = options.started.occupy(place.target);
            return {std::move(a), place, std::move(occupancy)};
        }

        // Moves an agent to the given locality. HPX migrates it, and its name
        // stays the same.
        //
        // Migration involves up to four localities: the one that asks (here),
        // the one managing the name (locality 0, see create), and the
        // old and the new place. If the new place is lost meanwhile, the
        // migration fails and the agent stays where it was. If the old place
        // is lost, the agent is lost with it, and the call throws; the caller
        // creates it anew from its last state then (see answer_question).
        //
        // The agent's state is the same as its last step returned it: only
        // the hub calls an agent, and only one step at a time, so nothing of
        // the agent runs or waits while it moves.
        placed_agent move_to(agent const& a,
            hpx::supervision::joined_peer const& place,
            hub_options const& options)
        {
            return placed(agent(hpx::components::migrate<server::agent>(
                              a.get_id(), place.target)),
                place, options);
        }

        // Moves an agent to the next place in turn (see move_to)
        placed_agent move(placed_agent const& p, hub_options const& options)
        {
            return move_to(p.a, next_place(options), options);
        }

        // Creates an agent that starts with the given state, at its place.
        // It gets the hub's id, so that coordinators can ask the hub.
        //
        // Its name is managed by AGAS on locality 0, wherever the agent lives:
        // calls to an agent that can migrate go through the locality managing
        // its name. Locality 0 runs as long as the application, the hub's
        // locality may be lost. So the agents and their names outlive the hub,
        // and no code of the agent runs on locality 0.
        //
        // Locality 0 holds the only reference to it, under the given name
        // (see agent_names), and the hub gets an unmanaged id. An agent the
        // name referred to before, one that was lost, is released.
        placed_agent create(conversation const& c, model const& m,
            hpx::id_type const& hub, std::string const& name,
            hub_options const& options)
        {
            hpx::supervision::joined_peer const place = next_place(options);
            // by the factory of its kind, which knows its type
            agent const a(get_agent_factory(c.kind).create(
                hpx::named_target(place.target, hpx::find_root_locality()), c,
                m.get_id(), hub));

            hpx::error_code ec(hpx::throwmode::lightweight);
            hpx::agas::unregister_name(hpx::launch::sync, name, ec);
            hpx::agas::register_name(hpx::launch::sync, name, a.get_id());

            // a's reference ends here, the name keeps the agent alive
            return placed(agent(a.get_id().make_unmanaged()), place, options);
        }

        // Parks an agent: HPX serializes it and keeps the bytes in the storage.
        // The agent itself is gone then, and needs no thread and no locality.
        // This is for agents that wait for a long time, and to clear a locality
        // before it leaves.
        //
        // The returned id is the agent's name, the only thing that is left of
        // it, and is needed to get it back.
        hpx::id_type park(placed_agent const& p,
            hpx::components::component_storage const& storage)
        {
            hpx::components::migrate_to_storage<server::agent>(
                p.a.get_id(), storage.get_id())
                .get();
            return p.a.get_id();
        }

        // Creates a parked agent again, on any locality. It has the same name
        // as before, so everybody who knows the agent can go on using it.
        placed_agent unpark(hpx::id_type const& id, hub_options const& options)
        {
            hpx::supervision::joined_peer const place = next_place(options);
            return placed(
                agent(hpx::components::migrate_from_storage<server::agent>(
                    id, place.target)),
                place, options);
        }

        // One step of the agent. If its locality is lost before the step has
        // ended, this throws: HPX completes the calls to a component that can
        // migrate once the locality it lives on is lost.
        //
        // On a locality that supervision has joined, the step goes through
        // supervision: it doesn't run if that locality is no longer the
        // incarnation that was joined, or supervision there has latched a
        // terminal event for it. Then this throws hpx::error::target_fenced:
        // the agent is treated as lost, and a new one continues, as for any
        // other error. The check is made on the agent's locality only, as
        // the agent's id names locality 0 (see
        // hpx::supervision::dispatch_work). If the agent itself is gone, it
        // can't be resolved any more, and this throws another error.
        //
        // If the agent's locality is lost, the call may not end before HPX
        // notices it, or at all. So the hub waits at most for
        // options.step_timeout, and then gives the agent up as well: this
        // throws hpx::error::future_wait_timed_out then.
        conversation do_step(placed_agent const& p, hub_options const& options)
        {
            hpx::future<conversation> step =
                p.place.join_epoch == hpx::supervision::unjoined_epoch ?
                p.a.do_step() :
                p.a.do_step(p.place.join_epoch);
            return hpx::wait_or_handle_timeout(
                std::move(step), "agents::do_step", options.step_timeout);
        }

        // What all agents share while they run
        struct shared_state
        {
            // the steps of all agents so far, for kill_every and leave_every
            std::atomic<std::size_t> steps{0};

            // Work that goes on next to the agents: localities that leave,
            // and new ones that take the place of those that are gone. The
            // hub waits for it before it ends.
            hpx::mutex mtx;
            std::vector<hpx::future<void>> background;

            void run_in_background(hpx::future<void> f)
            {
                std::lock_guard<hpx::mutex> l(mtx);

                // A hub can run for a long time, so forget what has ended. Not
                // the errors, the hub reports them when it ends.
                std::erase_if(background,
                    [](hpx::future<void> const& b) { return b.has_value(); });
                background.push_back(std::move(f));
            }
        };

        // Starts a new locality once the given one is gone, if the options
        // ask for it
        hpx::future<void> replace_when_gone(
            hpx::future<void> gone, hub_options const& options)
        {
            if (!options.replace_gone)
                return gone;
            return gone.then([started = options.started](auto&& f) {
                f.get();
                started.start();
            });
        }

        // Kills one of the started localities that are still there, for
        // tests. Its agents have to go on elsewhere.
        void kill_one(hub_options const& options, shared_state& shared)
        {
            if (!options.started)
                return;
            // A killed locality counts as alive until supervision notices
            // that it is gone. Kill each one only once.
            for (hpx::supervision::joined_peer const& peer :
                options.started.alive())
            {
                hpx::id_type const& l = peer.target;
                if (!options.started.kill(l))
                    continue;

                shared.run_in_background(replace_when_gone(
                    options.started.when_gone(l).then(
                        hpx::launch::sync, [](auto&& f) { f.get(); }),
                    options));
                return;
            }
        }

        // Lets one of the started localities that are still there leave on
        // purpose. Its agents move away before it leaves, see answer_question.
        // That takes a while, so it doesn't wait for it.
        void leave_one(hub_options const& options, shared_state& shared)
        {
            if (!options.started)
                return;
            auto const alive = options.started.alive();
            if (alive.empty())
                return;

            shared.run_in_background(replace_when_gone(
                options.started.leave(alive.front().target), options));
        }

        // The life of an agent, from the question to the answer. One HPX thread
        // runs this for each agent, and is suspended most of the time.
        //
        // \param places  limits how many agents work at the same time
        outcome answer_question(std::string const& question,
            agent_kind const& kind, std::uint64_t const number, model const& m,
            hpx::id_type const& hub,
            hpx::components::component_storage const& storage,
            hub_options const& options, shared_state& shared,
            hpx::counting_semaphore_var<>& places)
        {
            outcome o;
            conversation& c = o.history;    // the latest state of the agent
            c.kind = kind;
            c.question = question;
            c.number = number;

            // The decision is made once. It stays in the conversation, also
            // when the agent moves or is lost.
            if (c.kind.name.empty())
            {
                o.routing = route(question,
                    [&m](conversation const& r) { return m.ask(r).get(); });
                definition const* const d = get_decision(o.routing);
                if (d == nullptr)
                    return o;
                c.kind = d->kind();
            }

            // Waits until there is room for one more agent. Only this thread
            // is suspended. Not for a coordinator: if all places were taken by
            // coordinators, the agents they wait for would never start.
            bool const counts = !get_definition(c.kind).coordinates;
            if (counts)
                places.acquire();
            auto const release = hpx::experimental::scope_exit([&]() {
                if (counts)
                    places.release();
            });

            // The name under which locality 0 keeps the agent (see create).
            // Removing it at the end releases the agent, wherever it is: on a
            // locality or in the storage.
            std::string const name =
                agent_names(hub) + "/" + std::to_string(number);
            auto const release_agent = hpx::experimental::scope_exit([&]() {
                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::agas::unregister_name(hpx::launch::sync, name, ec);
            });

            // without an agent (p.a is empty) at the start, and after one was
            // lost
            placed_agent p;

            // whether the hub gave up the agent itself, for tests
            bool lost_on_purpose = false;

            // The limit is for real models, which can go round in circles.
            while (!c.is_done() && c.steps.size() != options.max_steps)
            {
                try
                {
                    // Creating can fail as well: the agent moves at once, and
                    // its new locality may have ended just now, before
                    // supervision has noticed it.
                    if (!p.a)
                        p = create(c, m, hub, name, options);

                    // A locality that is about to leave waits until its
                    // agents have gone. They are parked here, with all their
                    // state, and come back on another locality.
                    if (options.started &&
                        options.started.leaving(p.place.target))
                    {
                        hpx::id_type const id = park(p, storage);
                        p = {};    // gives up its place there
                        p = unpark(id, options);
                        ++o.cleared;
                    }

                    c = do_step(p, options);
                    if (c.is_done())
                        break;

                    // The rest of this block only happens if it is asked for.
                    // only a counter, see next_place()
                    std::size_t const all =
                        shared.steps.fetch_add(1, std::memory_order_relaxed) +
                        1;
                    if (options.kill_every != 0 &&
                        all % options.kill_every == 0)
                    {
                        kill_one(options, shared);
                    }
                    if (options.leave_every != 0 &&
                        all % options.leave_every == 0)
                    {
                        leave_one(options, shared);
                    }

                    std::size_t const n = c.steps.size();
                    if (options.lose_every != 0 && n % options.lose_every == 0)
                    {
                        // Stands in for a locality that has ended. Only the
                        // hub gives up the agent, it isn't really gone.
                        lost_on_purpose = true;
                        HPX_THROW_EXCEPTION(hpx::error::network_error,
                            "answer_question", "the agent is lost");
                    }
                    if (options.move_every != 0 && n % options.move_every == 0)
                    {
                        p = move(p, options);
                        ++o.moved;
                    }
                    if (options.park_every != 0 && n % options.park_every == 0)
                    {
                        // A real hub would wait here until there is something
                        // to do for the agent, or a locality to live on.
                        hpx::id_type const id = park(p, storage);
                        p = unpark(id, options);
                        ++o.parked;
                    }
                }
                catch (hpx::exception const& e)
                {
                    // A question of the agent that the hub has refused, which
                    // its tool hasn't reported: it would be refused again.
                    if (is_refused_question(e))
                        throw;

                    // The agent can't be reached any more. A new one continues
                    // after the last step that the hub knows of. At most one
                    // step is done twice, which does no harm: all tools give
                    // the same result again.
                    o.reasons.push_back(hpx::get_error_what(e));
                    // the agent's locality, empty if there was no agent
                    hpx::id_type where;
                    if (p.a)
                    {
                        ++o.restored;
                        where = p.place.target;
                        p = {};
                    }

                    // The locality of the agent may have ended just now. Until
                    // supervision suspects it, it stays among those agents are
                    // placed on (see localities::alive), and the next agent
                    // could go there again. So wait until it is suspected, or
                    // until it is clear that it still answers. Not for an
                    // agent the hub gave up itself, or one that wasn't on a
                    // started locality.
                    if (!std::exchange(lost_on_purpose, false) && where &&
                        options.started)
                    {
                        options.started.wait_until_unusable(where);
                    }
                }
            }

            // The outcome stands, the hub won't ask for this conversation
            // again: the model forgets it (its KV store), also without an
            // answer. If that fails, it only costs memory, so the hub waits
            // for it no longer than for a step, and returns the outcome.
            try
            {
                hpx::future<void> ended = m.end(c);
                if (ended.wait_for(options.step_timeout) ==
                    hpx::future_status::timeout)
                {
                    std::fprintf(stderr,
                        "hub: the model doesn't end conversation %" PRIu64
                        " in time\n",
                        number);
                }
                else
                {
                    ended.get();
                }
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr,
                    "hub: the model keeps conversation %" PRIu64 ": %s\n",
                    number, e.what());
            }
            return o;
        }
    }    // namespace

    // What a hub consists of
    struct server::hub::state
    {
        state(agents::model const& m, hub_options const& options)
          : m(m)
          , options(options)
          , storage(
                hpx::new_<hpx::components::component_storage>(hpx::named_target(
                    hpx::find_root_locality(), hpx::find_root_locality())))
          , places(static_cast<std::ptrdiff_t>(options.agents))
          , last_number(options.numbered)
        {
        }

        agents::model const m;
        hub_options const options;

        // Where parked agents are kept. It is created like every component
        // (its id is managed on locality 0, see named_target), and lives on
        // locality 0 as well, so that parked agents outlive the hub's
        // locality; it only holds their bytes, and runs no code of them.
        // (A storage is created with hpx::new_: given the id of a locality,
        // its client constructor doesn't create one anymore.)
        hpx::components::component_storage const storage;

        shared_state shared;

        // limits how many agents exist at the same time
        hpx::counting_semaphore_var<> places;

        // The questions that aren't answered yet, and whether there can be
        // new ones
        hpx::mutex mtx;
        hpx::condition_variable all_answered;
        std::size_t open = 0;
        bool finished = false;

        // Guarded by mtx as well: the numbers of the open questions, the
        // numbered ones given so far, the last number the hub gave (after
        // options.numbered), and the answers to the questions of
        // coordinators, by key
        std::set<std::uint64_t> open_numbers;
        std::set<std::uint64_t> used_numbers;
        std::uint64_t last_number = 0;
        std::map<std::pair<std::uint64_t, std::string>,
            hpx::shared_future<outcome>>
            keyed;
    };

    server::hub::hub() = default;

    bool is_refused_question(hpx::exception const& e)
    {
        return e.get_error() == hpx::error::version_unknown;
    }

    server::hub::hub(agents::model const& m, hub_options const& options)
      : state_(std::make_shared<state>(m, options))
    {
    }

    server::hub::~hub() = default;

    hpx::future<outcome> server::hub::ask(std::string question, agent_kind kind,
        question_key key, std::uint64_t const given)
    {
        // A kind that a client gives may be wrong. Only an empty one is
        // decided later, by the model.
        if (!kind.name.empty())
        {
            try
            {
                get_definition(kind);
            }
            catch (std::runtime_error const& e)
            {
                // the error code of a refusal, see is_refused_question
                HPX_THROW_EXCEPTION(hpx::error::version_unknown,
                    "agents::server::hub::ask", e.what());
            }
        }

        std::unique_lock<hpx::mutex> l(state_->mtx);
        if (state_->finished)
        {
            l.unlock();
            HPX_THROW_EXCEPTION(hpx::error::invalid_status,
                "agents::server::hub::ask", "the hub takes no more questions");
        }
        // A numbered conversation is asked once on each hub: the model's
        // caches and the KV store know it by its number
        if (given > state_->options.numbered ||
            (given != 0 && state_->used_numbers.contains(given)))
        {
            l.unlock();
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::server::hub::ask",
                "the number of a question is not one of the hub's numbered "
                "ones, or was given before");
        }

        // Gives the answer from a shared future, which can't be returned as is
        auto const from = [](hpx::shared_future<outcome> const& answer) {
            return answer.then(hpx::launch::sync,
                [](hpx::shared_future<outcome> const& f) { return f.get(); });
        };

        // The same question of the same coordinator: the same answer
        bool const keyed =
            key.owner != 0 && state_->open_numbers.contains(key.owner);
        hpx::promise<outcome> promise;
        hpx::shared_future<outcome> answer;
        std::pair<std::uint64_t, std::string> k;
        if (keyed)
        {
            k = std::make_pair(key.owner, std::move(key.name));
            if (auto const it = state_->keyed.find(k);
                it != state_->keyed.end())
            {
                answer = it->second;
                l.unlock();
                return from(answer);
            }
        }

        // A new question: the hub numbers it unless it has a number, and
        // refuses it, without any change, if it has no number left. That is
        // a refusal of the question: a coordinator that asks it reports it
        // to its model, and the hub doesn't do the step again.
        if (given == 0 &&
            state_->last_number == std::numeric_limits<std::uint64_t>::max())
        {
            l.unlock();
            HPX_THROW_EXCEPTION(hpx::error::version_unknown,
                "agents::server::hub::ask", "the hub has no number left");
        }
        if (keyed)
        {
            // Stands for the answer until the thread for it exists, which is
            // created without the lock
            answer = promise.get_future().share();
            state_->keyed.emplace(std::move(k), answer);
        }

        std::uint64_t const number = given != 0 ? given : ++state_->last_number;
        if (given != 0)
            state_->used_numbers.insert(given);
        state_->open_numbers.insert(number);
        ++state_->open;
        l.unlock();

        // Counts the question as answered, whatever happens to it: also if the
        // agent fails, or if no thread can be created for it. The keys of the
        // questions it has asked are forgotten then.
        auto answered = [number](state* s) {
            std::lock_guard<hpx::mutex> l(s->mtx);
            s->open_numbers.erase(number);
            std::erase_if(s->keyed,
                [&](auto const& e) { return e.first.first == number; });
            if (--s->open == 0)
                s->all_answered.notify_all();
        };
        std::unique_ptr<state, decltype(answered)> open(state_.get(), answered);

        // For the agents, so that coordinators can ask this hub. Unmanaged:
        // agents don't keep it alive, and it outlives them (see finish()).
        hpx::future<outcome> f = hpx::async(
            [s = state_, open = std::move(open), question = std::move(question),
                kind = std::move(kind), number,
                hub = this->get_unmanaged_id()]() mutable {
                // The future owns this function as long as somebody holds
                // it. So take these out of it: they have to end with the
                // answer.
                std::shared_ptr<state> const self = std::move(s);
                auto const answered_at_end = std::move(open);
                return answer_question(question, kind, number, self->m, hub,
                    self->storage, self->options, self->shared, self->places);
            });
        if (!keyed)
            return f;

        f.then(hpx::launch::sync,
            [promise = std::move(promise)](hpx::future<outcome>&& r) mutable {
                try
                {
                    promise.set_value(r.get());
                }
                catch (...)
                {
                    promise.set_exception(std::current_exception());
                }
            });
        return from(answer);
    }

    void server::hub::finish()
    {
        {
            std::unique_lock<hpx::mutex> l(state_->mtx);
            state_->finished = true;
            state_->all_answered.wait(l, [&]() { return state_->open == 0; });
        }

        // The agents are done, so localities that leave have no agents left and
        // can go. No agent adds anything here any more.
        std::vector<hpx::future<void>> background;
        {
            std::lock_guard<hpx::mutex> l(state_->shared.mtx);
            background = std::exchange(state_->shared.background, {});
        }
        hpx::wait_all(background);
        for (auto& f : background)
            f.get();
    }

    hub create_hub(
        model const& m, hub_options const& options, hpx::id_type const& where)
    {
        return hpx::new_<hub>(
            hpx::named_target(where, hpx::find_root_locality()), m, options);
    }

    std::vector<outcome> answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model const& m, hub_options const& options)
    {
        hub const h = create_hub(m, options);

        std::vector<hpx::future<outcome>> answers;
        answers.reserve(questions.size());
        for (std::string const& question : questions)
            answers.push_back(h.ask(question, kind));

        // The hub takes no question once it finishes, so wait for the answers
        // before. Don't look for errors yet: the options have to exist until
        // the hub has finished.
        hpx::wait_all(answers);

        // An error of a locality, for instance one that doesn't start, ends the
        // program.
        h.finish().get();

        std::vector<outcome> outcomes;
        outcomes.reserve(answers.size());
        for (auto& answer : answers)
            outcomes.push_back(answer.get());
        return outcomes;
    }

    std::string agent_names(hpx::id_type const& hub)
    {
        // The id without the bits for credits and caching, so that it is the
        // same for every reference to the hub
        hpx::naming::gid_type const id =
            hpx::naming::detail::get_stripped_gid(hub.get_gid());
        char digits[33];
        std::snprintf(digits, sizeof(digits), "%016" PRIx64 "%016" PRIx64,
            id.get_msb(), id.get_lsb());
        return std::string("/0/accretix/hub-") + digits;
    }

    std::size_t release_agents(hpx::id_type const& hub)
    {
        // The references that find_symbols returns end with the map
        auto const names =
            hpx::agas::find_symbols(hpx::launch::sync, agent_names(hub) + "/*");
        for (auto const& entry : names)
        {
            hpx::error_code ec(hpx::throwmode::lightweight);
            hpx::agas::unregister_name(hpx::launch::sync, entry.first, ec);
        }
        return names.size();
    }

    std::size_t count_agent_names()
    {
        return hpx::agas::find_symbols(hpx::launch::sync, "/0/accretix/hub-*")
            .size();
    }

    answers_apart answer_questions_apart(
        std::vector<std::string> const& questions, agent_kind const& kind,
        std::function<model(hpx::id_type const&)> const& make_model,
        hub_options const& options, std::size_t const kill_after)
    {
        if (!options.started)
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::answer_questions_apart",
                "the hub's locality is started, this needs started localities");
        }

        answers_apart result;
        std::vector<std::optional<outcome>> outcomes(questions.size());
        std::size_t answered = 0;
        bool killed = false;

        // A question has the same number on every hub, see hub_options
        hub_options numbered = options;
        numbered.numbered = questions.size();

        // One round for each hub: until all questions have an answer
        while (answered != questions.size())
        {
            hpx::id_type const where = options.started.start(false).target;
            ++result.hubs;
            model const m = make_model(where);
            hub const h = create_hub(m, numbered, where);

            // The questions without an answer, and their futures
            std::vector<std::size_t> asked;
            std::vector<hpx::future<outcome>> answers;
            for (std::size_t i = 0; i != questions.size(); ++i)
            {
                if (!outcomes[i])
                {
                    asked.push_back(i);
                    answers.push_back(h.ask(questions[i], kind, {}, i + 1));
                }
            }

            // If the hub's locality is lost, HPX completes the calls to the
            // hub with an error, as for any component that can migrate. The
            // other answers are kept.
            std::exception_ptr error;
            for (std::size_t j = 0; j != answers.size(); ++j)
            {
                answers[j].wait();
                if (answers[j].has_exception())
                {
                    if (!error)
                        error = answers[j].get_exception_ptr();
                    continue;
                }

                outcomes[asked[j]] = answers[j].get();
                ++answered;
                if (!killed && kill_after != 0 && answered >= kill_after)
                {
                    killed = options.started.kill(where);
                }
            }

            if (!error)
            {
                // all answered: an error of a locality ends the program
                h.finish().get();
                result.requests += m.get_requests();
                break;
            }

            // An error that doesn't come from the loss of the hub's locality
            // belongs to the one who asked, for instance a wrong kind
            if (!options.started.wait_until_unusable(where))
                std::rethrow_exception(error);

            // The new hub starts the work of the lost one over, so its agents
            // aren't needed any more
            result.released += release_agents(h.get_id());
        }

        result.outcomes.reserve(outcomes.size());
        for (auto& o : outcomes)
            result.outcomes.push_back(*std::move(o));
        return result;
    }
}    // namespace agents
