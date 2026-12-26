//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The hub runs on the host. It creates an agent for each question, asks it for
// one step after the other, and collects the answers.
//
// After each step it has a copy of the agent's state. So it can continue the
// work with a new agent if one is lost, for instance because its locality has
// ended.

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/include/component_storage.hpp>
#include <hpx/serialization/chrono.hpp>

#include "agents/conversation.hpp"
#include "agents/export_definitions.hpp"
#include "agents/localities.hpp"
#include "model/model.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    // The last six are for tests, and show what the design can do.
    struct hub_options
    {
        std::size_t agents = 16;        // that work at the same time
        std::size_t max_steps = 30;     // of an agent, before it gives up
        std::size_t move_every = 0;     // steps, 0: agents don't move
        std::size_t park_every = 0;     // steps, 0: agents aren't parked
        std::size_t lose_every = 0;     // steps, 0: no agent is lost
        std::size_t kill_every = 0;     // steps of all agents together, 0: no
                                        // started locality is killed
        std::size_t leave_every = 0;    // steps of all agents together, 0: no
                                        // started locality leaves
        bool replace_gone = false;      // start a new locality for each one
                                        // that is gone

        // Questions numbered by whoever asks them, 1 to numbered (see
        // hub::ask); the hub numbers the others after them. A conversation
        // keeps its number on every hub that is asked it: the model's caches
        // and the KV store know a conversation by its number.
        std::uint64_t numbered = 0;

        // How long the hub waits for one step of an agent. A step includes
        // the model's answer, which takes long with a real model. If the
        // agent's locality is lost, the call may not end before supervision
        // notices it, or at all: the hub then gives the agent up, and a new
        // one continues (see do_step in hub.cpp).
        std::chrono::seconds step_timeout{600};

        // The localities that locality 0 has started, see
        // create_started_localities() in localities.hpp. If there are any,
        // agents live only on those of them that are still there. Without
        // any, on all other localities that HPX knows, for instance those of
        // hpxrun.py.
        started_localities started;
    };

    // What has become of a question
    struct outcome
    {
        conversation history;      // all steps, and the answer if there is one
        conversation routing;      // how the model decided for its kind, if it
                                   // was asked. Without a valid decision there
                                   // is no agent
        std::size_t moved = 0;     // how often its agent has moved
        std::size_t parked = 0;    // how often it was in the storage
        std::size_t restored = 0;    // how often a new agent had to continue
        std::size_t cleared = 0;     // how often it left a locality that
                                     // was about to leave

        // why the agents were lost, one for each time. Without this, the hub
        // would hide all errors by continuing with a new agent.
        std::vector<std::string> reasons;
    };

    // Identifies a question that a coordinator asks, so that it is asked only
    // once. If the coordinator is lost and continued by a new one, the same
    // question gets the same answer, and the agent that works on it goes on.
    struct question_key
    {
        // The number of the coordinator's own question (conversation::number).
        // 0: no key, the question is asked each time.
        std::uint64_t owner = 0;

        // Tells the questions of one coordinator apart, for instance the name
        // of its tool and its question
        std::string name;
    };

    namespace detail {

        // What all agents of a hub share while they run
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
    }    // namespace detail

    namespace server {

        // Answers questions as long as it exists. For each one it creates an
        // agent, and looks after it until the answer is there. Questions can
        // come at any time, from several clients and from any locality.
        //
        // It is a component, so that it can live on any locality and that
        // agents can ask it as well. It supports migration, so that it can be
        // created with hpx::named_target: its id is managed on locality 0,
        // and outlives the hub's locality. Moving it comes later.
        struct hub
          : hpx::components::migration_support<
                hpx::components::component_base<hub>>
        {
            hub();    // refers to nothing, only needed by HPX
            hub(agents::model const& m, hub_options const& options);

            // Waits until the questions are answered, as finish() does, but
            // not for what runs in the background: call finish() before
            ~hub();

            // see the client below
            hpx::future<outcome> ask(std::string question, agent_kind kind,
                question_key key, std::uint64_t number);
            void finish();

            HPX_DEFINE_COMPONENT_ACTION(hub, ask)
            HPX_DEFINE_COMPONENT_ACTION(hub, finish)

        private:
            // What a hub consists of. The threads that answer the questions
            // use it until the question counts as answered, which finish()
            // and the destructor wait for.
            struct state
            {
                state() = default;    // for hub(), creates no storage
                state(agents::model const& m, hub_options const& options);

                agents::model const m;
                hub_options const options;

                // Where parked agents are kept. It is created like every
                // component (its id is managed on locality 0, see
                // named_target), and lives on locality 0 as well, so that
                // parked agents outlive the hub's locality; it only holds
                // their bytes, and runs no code of them. (A storage is
                // created with hpx::new_: given the id of a locality, its
                // client constructor doesn't create one anymore.)
                hpx::components::component_storage const storage;

                detail::shared_state shared;

                // limits how many agents exist at the same time
                hpx::counting_semaphore_var<> places{0};

                // The questions that aren't answered yet, and whether there
                // can be new ones
                hpx::mutex mtx;
                hpx::condition_variable all_answered;
                std::size_t open = 0;
                bool finished = false;

                // Guarded by mtx as well: the numbers of the open questions,
                // the numbered ones given so far, the last number the hub
                // gave (after options.numbered), and the answers to the
                // questions of coordinators, by key
                std::set<std::uint64_t> open_numbers;
                std::set<std::uint64_t> used_numbers;
                std::uint64_t last_number = 0;
                std::map<std::pair<std::uint64_t, std::string>,
                    hpx::shared_future<outcome>>
                    keyed;
            };

            state state_;
        };
    }    // namespace server

    // The client: refers to a hub on any locality, and can be copied freely
    class hub : public hpx::components::client_base<hub, server::hub>
    {
        using base_type = hpx::components::client_base<hub, server::hub>;

    public:
        hub() = default;
        hub(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit hub(hpx::id_type const& id)
          : base_type(id)
        {
        }

        // Asks a question, and returns at once. If the hub has as many agents
        // at work as its options allow, the question waits until one of them
        // has ended. Coordinators (definition::coordinates) don't count, as
        // they mostly wait for the agents they ask.
        //
        // \param kind  the kind of the agent, for instance if whoever asks has
        //              chosen it. Empty: the model decides, see router.hpp
        // \param key   for the questions of a coordinator: if the hub has a
        //              question with this key, it gives its answer again
        //              instead of asking it once more. It forgets the key when
        //              the question of the owner has ended. A key is ignored if
        //              the hub has no open question with the owner's number.
        // \param number the conversation's number, 1 to options.numbered, if
        //              whoever asks numbers its questions. 0: the hub numbers
        //              it. The future holds an error for a number outside that
        //              range, or one given before (a numbered conversation is
        //              asked once on each hub), and if the hub has to number
        //              a new question but has no number left.
        //
        // The question is answered also if the returned future is dropped. The
        // future holds an error if finish() was called before, or if the hub
        // has no agent of the kind, or in another version.
        hpx::future<outcome> ask(std::string question, agent_kind kind = {},
            question_key key = {}, std::uint64_t number = 0) const
        {
            return hpx::async<server::hub::ask_action>(this->get_id(),
                std::move(question), std::move(kind), std::move(key), number);
        }

        // The hub takes no more questions. The returned future becomes ready
        // once all questions are answered, and the localities that are leaving
        // or starting have done so. It holds the first error of the latter, for
        // instance if a new locality didn't start.
        hpx::future<void> finish() const
        {
            return hpx::async<server::hub::finish_action>(this->get_id());
        }
    };

    // Whether the hub has refused a question (hub::ask) because it has no
    // agents of its kind, has them in another version, or has no number left
    // for it. That error belongs to the question, not to an agent: a
    // coordinator reports it as the result of its tool, and the hub doesn't do
    // the step again. The refusal has an error code of its own,
    // hpx::error::version_unknown, which HPX itself doesn't throw, and which
    // survives the way to another locality.
    ACCRETIX_EXPORT bool is_refused_question(hpx::exception const& e);

    // Creates a hub on the given locality, with its id managed on locality 0.
    // The started localities of the options have to exist until the hub has
    // finished. A model with a KV store serves one hub: its store knows a
    // conversation by kind, number and question, without the hub, and
    // refuses the parts of a conversation another hub has ended (until the
    // next model claims it).
    hub create_hub(model const& m, hub_options const& options,
        hpx::id_type const& where = hpx::find_here());

    // Lets a hub answer all questions, and waits until it is done. The outcomes
    // have the same order as the questions.
    //
    // \param kind  of all agents. Empty: the model decides for each question
    std::vector<outcome> answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model const& m, hub_options const& options);

    // The names under which locality 0 keeps the references to the agents of
    // a hub: /0/accretix/hub-<id of the hub>/<number of the question>. The
    // hub itself holds no reference, only unmanaged ids, so nothing of its
    // agents is lost with its locality: HPX can't give back the credits of a
    // lost locality, and the agents would live for good.
    std::string agent_names(hpx::id_type const& hub);

    // Releases the agents of a hub that was lost, by removing their names.
    // Returns how many there were.
    std::size_t release_agents(hpx::id_type const& hub);

    // How many names of agents are left, of all hubs. 0 once all hubs have
    // finished, or their agents were released.
    std::size_t count_agent_names();

    // What answer_questions_apart() did
    struct answers_apart
    {
        std::vector<outcome> outcomes;    // in the order of the questions
        std::size_t hubs = 0;             // how many hubs were started
        std::size_t requests = 0;         // to the models that weren't lost
        std::size_t released = 0;         // agents of lost hubs
    };

    // Lets a hub on a locality of its own answer all questions, so that
    // nothing of the hub, the model and the connection to the outside can
    // crash locality 0. Locality 0 starts that locality, which gets no
    // agents, and creates the model and the hub there.
    //
    // If that locality is lost, locality 0 starts a new one, with a new model
    // and hub, and asks the questions that have no answer yet again. Their
    // work starts over: the agents of the lost hub are released (until 21a3,
    // where the new hub goes on with them). A question's number is its index
    // plus 1 on every hub, so that a new model finds its conversation in the
    // KV store.
    //
    // \param make_model     creates the model on the given locality
    // \param options        options.started has to refer to the started
    //                       localities
    // \param kill_after     for tests: kills the hub's locality once this
    //                       many answers are there, once. 0: never
    answers_apart answer_questions_apart(
        std::vector<std::string> const& questions, agent_kind const& kind,
        std::function<model(hpx::id_type const&)> const& make_model,
        hub_options const& options, std::size_t kill_after = 0);
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::ask_action, agents_hub_ask_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::finish_action, agents_hub_finish_action)
