//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The hub creates an agent for each question, asks it for one step after the
// other, and collects the answers. It runs on locality 0, or on a locality of
// its own (answer_questions_apart).
//
// After each step it has a copy of the agent's state. So it can continue the
// work with a new agent if one is lost, for instance because its locality has
// ended.

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/include/component_storage.hpp>
#include <hpx/modules/serialization.hpp>

#include "agents/conversation.hpp"
#include "agents/conversation_store.hpp"
#include "agents/export_definitions.hpp"
#include "agents/localities.hpp"
#include "model/model.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <hpx/synchronization/condition_variable.hpp>
#include <hpx/synchronization/mutex.hpp>

#include <cstdint>
#include <optional>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    class state_locality;    // see state_locality.hpp

    // move_every to leave_every and replace_gone are for tests, and show
    // what the design can do.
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

        // Questions numbered by whoever asks them, 1 to numbered (see
        // hub::ask); the hub numbers the others after them. A conversation
        // keeps its number on every hub that is asked it: the model's caches
        // and the KV store know a conversation by its number.
        std::uint64_t numbered = 0;

        // How long the model may work on the answer for one step of an agent,
        // and how long the agent's tool may take. The time that the step waits
        // for a place at the model doesn't count. If the agent's locality is
        // lost, the call may not end before supervision notices it, or at all:
        // the hub then gives the agent up, and a new one continues (see
        // wait_for_step in hub.cpp).
        std::chrono::seconds step_timeout{600};

        // The localities that locality 0 has started, see
        // create_started_localities() in localities.hpp. If this is set,
        // agents live only on those of them that were started for agents and
        // are still there, or next to the hub while there are none. If it
        // isn't, on all other localities that HPX knows, for instance those
        // of hpxrun.py.
        started_localities started;

        // The locality of the model, if it lives on a started locality of
        // its own (see kept_model); invalid: next to the hub. An agent that
        // is lost while that locality is about to be lost waits for the next
        // model (hub::replace_model).
        hpx::id_type model_locality;

        // The conversation store on the state locality (see state_locality),
        // with its generation; invalid: none. The hub writes the
        // conversation of each numbered question there after every step,
        // and continues a numbered question from there if the store has it
        // (a lost hub worked on it). Questions the hub numbers itself, those
        // of coordinators, have other numbers on another hub, so they aren't
        // kept (#37). One member, as HPX serializes an aggregate of at most
        // 15.
        struct stored_conversations
        {
            hpx::id_type store;
            std::uint64_t generation = 0;
        } conversations;

        bool replace_gone = false;    // start a new locality for each one
                                      // that is gone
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
        std::size_t restored = 0;     // how often a new agent had to continue
        std::size_t cleared = 0;      // how often it left a locality that
                                      // was about to leave
        std::size_t continued = 0;    // the steps taken over from the
                                      // conversation store

        // why the agents were lost, one for each time. Without this, the hub
        // would hide all errors by continuing with a new agent.
        std::vector<std::string> reasons;

        // Why the question was given up: its last step failed again and again
        // although no locality was lost. Empty otherwise, also if the agent has
        // no answer after max_steps.
        std::string failure;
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

        // The model of a hub as it is at some time, with its locality if it
        // has one of its own. The generation increases with every change of
        // the model, also when it is lost (an empty model).
        struct model_in_use
        {
            model m;
            hpx::id_type where;
            std::uint64_t generation = 0;
        };

        // The hub's model, which locality 0 replaces once the model's
        // locality is lost (see kept_model)
        class current_model
        {
        public:
            current_model() = default;    // only needed by HPX
            current_model(model const& m, hpx::id_type const& where);

            // The model, waits while there is none: after its locality was
            // lost, until locality 0 has created the next one. Throws if
            // there will be none (see fail).
            model_in_use get();

            // The same, but throws if there is still no model at the given
            // time
            model_in_use get(std::chrono::steady_clock::time_point until);

            // For a call to the given model that failed: whether to ask
            // again. If the model's locality is lost, waits until there is a
            // model of a later generation. If supervision only suspected the
            // locality and has heard from it again, the same model goes on.
            // Returns false at once for a model without a locality of its
            // own, and after a wait if its locality was never suspected (see
            // started_localities::wait_for_fate). Throws if there will be no
            // later model.
            bool wait_to_ask_again(
                model_in_use const& used, started_localities const& started);

            // The next model; an empty one: the model is lost, the next one
            // follows
            void replace(model const& m, hpx::id_type const& where);

            // The model is lost, and no next one follows, for the given
            // reason: whoever waits for it gets an error, and so does
            // everybody who asks for the model from now on. This is final:
            // locality 0 creates no more models.
            void fail(std::string const& why);

        private:
            // Waits until the hub has a newer model than the given one
            void wait_after(std::uint64_t generation);

            hpx::mutex mtx;
            hpx::condition_variable changed;
            model_in_use current;
            std::string failure;    // see fail; empty: there is a model, or
                                    // the next one follows
        };

        // The hub's conversation store with the hub's owner epoch there. The
        // state locality replaces it once it is lost (see state_locality).
        class current_conversations
        {
        public:
            struct in_use
            {
                conversation_store store;    // empty: none
                std::uint64_t owner = 0;
                std::uint64_t generation = 0;

                // ready once the store is replaced: calls to a lost store
                // may never complete, nobody waits for them longer
                hpx::shared_future<void> replaced;
            };

            current_conversations();    // only needed by HPX

            // claims the store, if there is one
            current_conversations(
                hpx::id_type const& store, std::uint64_t generation);

            in_use get() const;

            // Claims the next store and writes there from now on. One older
            // than the current one is left alone.
            void replace(hpx::id_type const& store, std::uint64_t generation);

        private:
            mutable hpx::mutex mtx;
            hpx::promise<void> replacing;    // sets current.replaced
            in_use current;
        };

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

            // Waits for all of it, and throws its first error
            void wait_background()
            {
                std::vector<hpx::future<void>> all;
                {
                    std::lock_guard<hpx::mutex> l(mtx);
                    all = std::exchange(background, {});
                }
                hpx::wait_all(all);
                for (hpx::future<void>& f : all)
                    f.get();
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
        // and outlives the hub's locality.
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
                question_key key, std::uint64_t given);
            void finish();
            void replace_model(agents::model m, hpx::id_type where);
            void fail_model(std::string const& why);
            void replace_conversation_store(
                hpx::id_type store, std::uint64_t generation);

            HPX_DEFINE_COMPONENT_ACTION(hub, ask)
            HPX_DEFINE_COMPONENT_ACTION(hub, finish)
            HPX_DEFINE_COMPONENT_ACTION(hub, replace_model)
            HPX_DEFINE_COMPONENT_ACTION(hub, fail_model)
            HPX_DEFINE_COMPONENT_ACTION(hub, replace_conversation_store)

        private:
            // Takes no more questions, and waits until the open ones count
            // as answered
            void close_and_wait();

            // The life of an agent, from the question to the answer. One HPX
            // thread runs this for each question, and is suspended most of
            // the time. self: this hub's id, for the agents.
            outcome answer(std::string const& question, agent_kind const& kind,
                std::uint64_t number, hpx::id_type const& self);

            // What a hub consists of. The threads that answer the questions
            // use it until the question counts as answered, which finish()
            // and the destructor wait for.
            struct state
            {
                state() = default;    // for hub(), creates no storage
                state(agents::model const& m, hub_options const& options);

                detail::current_model model;
                hub_options const options;
                detail::current_conversations conversations;

                // Where parked agents are kept. It is created like every
                // component (its id is managed on locality 0, see
                // named_target), and lives on locality 0 as well, so that
                // parked agents outlive the hub's locality; it only holds
                // their bytes, and runs no code of them.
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

        // Gives the hub the next model, on the given locality, after the
        // locality of its model was lost (see kept_model). An empty model:
        // the model is lost, and the hub waits for the next one.
        hpx::future<void> replace_model(
            model const& m, hpx::id_type const& where) const
        {
            return hpx::async<server::hub::replace_model_action>(
                this->get_id(), m, where);
        }

        // The hub's model is lost, and there will be no next one, for the
        // given reason: the questions that wait for it, and all later ones,
        // end with an error that says so
        hpx::future<void> fail_model(std::string const& why) const
        {
            return hpx::async<server::hub::fail_model_action>(
                this->get_id(), why);
        }

        // Gives the hub the next conversation store, with its generation,
        // after the state locality was lost (see state_locality). The hub
        // claims it, and writes each open question there with its next step.
        hpx::future<void> replace_conversation_store(
            hpx::id_type const& store, std::uint64_t generation) const
        {
            return hpx::async<server::hub::replace_conversation_store_action>(
                this->get_id(), store, generation);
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

    // Creates a model on the given locality
    using model_maker = std::function<model(hpx::id_type const&)>;

    // A model on a started locality of its own, so that the hub's locality
    // and the model's are lost independently. Lives on locality 0: creates
    // the model on a locality it starts, and once that locality is gone
    // creates a new model on another new one, and gives it to the hub it
    // serves (hub::replace_model). The new model has the same KV store, if
    // there is one, so it restores the open conversations from there at
    // their next turns; without one it prefills them again. If the new model
    // can't be created, there is none from then on: the questions that wait
    // for it, and all later ones, end with an error (hub::fail_model). The
    // reason is only printed here, not told to whoever asks.
    class kept_model
    {
    public:
        // \param make     creates the model on the given locality
        // \param started  the started localities, on locality 0
        kept_model(model_maker make, started_localities const& started);

        // Stops watching the model's locality, and stops the model
        ~kept_model();

        kept_model(kept_model const&) = delete;
        kept_model& operator=(kept_model const&) = delete;

        // The model and its locality. Waits while its locality is lost,
        // until the next model is there; throws if there will be none. The
        // generation counts the models created by this kept model; it differs
        // from that of the hub.
        detail::model_in_use get() const;

        // Whether the locality of the given model (see get) was lost. Then
        // this waits until get returns the next one, or throws as there will
        // be none.
        bool wait_if_lost(detail::model_in_use const& used) const;

        // The hub that gets the next model; generation: that of the model
        // the hub was created with (see get), the hub gets a newer one at
        // once. An empty hub: none.
        void serve(hub const& h, std::uint64_t generation);

        // For tests: kills the model's locality, see started_localities.
        // Returns false if that didn't happen.
        bool kill() const;

        // The requests to the current model. Unlike get, doesn't wait for the
        // next one: 0 if the model's locality is lost.
        std::size_t get_requests() const;

        // How many models were created so far
        std::size_t created() const;

        // What the kept model shares with the thread that watches the
        // model's locality, see hub.cpp
        struct shared;

    private:
        std::shared_ptr<shared> shared_;
        hpx::future<void> watching_;
    };

    // For tests: something to kill once so many questions have an answer
    // (the state locality, see state_locality)
    struct kill_after_answers
    {
        std::size_t answers = 0;       // 0: never
        std::function<bool()> kill;    // returns whether it killed it
    };

    // What the hubs did with the questions
    struct answered_questions
    {
        std::vector<outcome> outcomes;    // in the order of the questions
        std::size_t hubs = 1;             // how many hubs were created
        std::size_t requests = 0;         // to the models that weren't lost
        std::size_t released = 0;         // agents of lost hubs
    };

    // Lets a hub here answer all questions, and waits until it is done. Then
    // stops the model (server::model::stop).
    //
    // \param kind  of all agents. Empty: the model decides for each question
    answered_questions answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model const& m, hub_options const& options);

    // The same with a kept model: the hub gets the model of kept, and the
    // next one once its locality is lost.
    //
    // \param kill_model_after  for tests: kills the model's locality once
    //                          this many answers are there, once. 0: never
    // \param kill_state       for tests: kills the state locality
    answered_questions answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        kept_model& kept, hub_options const& options,
        std::size_t kill_model_after = 0,
        kill_after_answers const& kill_state = {});

    // Lets a hub here answer questions as they come: calls serve with the hub,
    // and once it returns, waits until the hub has answered the questions
    // that are still open, and stops the model. Returns the requests to the
    // model.
    std::size_t serve_questions(model const& m, hub_options const& options,
        std::function<void(hub const&)> const& serve);

    // The same with a kept model
    std::size_t serve_questions(kept_model& kept, hub_options const& options,
        std::function<void(hub const&)> const& serve);

    // A hub handle paired with its generation, so callers can detect when a
    // newer hub has replaced a lost one.
    struct hub_slot
    {
        std::uint64_t gen = 0;
        hub h;
    };

    // Thread-safe handoff slot for the current hub. The manager publishes a
    // new hub whenever the active hub locality is replaced; callers wait for
    // a newer generation if their current hub fails.
    class hub_provider
    {
    public:
        hub_slot current()
        {
            std::lock_guard<hpx::mutex> lock(mtx_);
            return current_;
        }

        std::optional<hub_slot> wait_for_newer(std::uint64_t old_gen)
        {
            std::unique_lock<hpx::mutex> lock(mtx_);
            cv_.wait(lock,
                [&] { return stopping_ || current_.gen > old_gen; });
            if (stopping_)
                return std::nullopt;
            return current_;
        }

        void publish(hub new_hub)
        {
            {
                std::lock_guard<hpx::mutex> lock(mtx_);
                current_ = hub_slot{current_.gen + 1, std::move(new_hub)};
            }
            cv_.notify_all();
        }

        void shutdown()
        {
            {
                std::lock_guard<hpx::mutex> lock(mtx_);
                stopping_ = true;
            }
            cv_.notify_all();
        }

    private:
        hpx::mutex mtx_;
        hpx::condition_variable cv_;
        hub_slot current_;
        bool stopping_ = false;
    };

    // Lets a hub on a locality of its own answer questions as they come,
    // replacing the hub locality via supervision if it is lost.
    std::size_t serve_questions_apart(model_maker const& make_model,
        hub_options const& options,
        std::function<void(hub_provider&)> const& serve,
        kept_model* kept = nullptr);

    // Lets a hub on a locality of its own answer all questions, so that
    // nothing of the hub, the model and the connection to the outside can
    // crash locality 0. Locality 0 starts that locality, and creates the hub
    // there, and the model unless it is kept elsewhere. Agents live there only
    // while there are no localities for them (see hub_options::started).
    //
    // If that locality is lost, locality 0 starts a new one, with a new model
    // and hub, and asks the questions that have no answer yet again. The
    // agents of the lost hub are released. With the state locality the new
    // hub continues each question from the last step the conversation store
    // has of it; without it, their work starts over. A question's number is
    // its index plus 1 on every hub, so that a new hub and a new model find
    // its conversation in the stores.
    //
    // \param make_model     creates the model on the given locality
    // \param options        options.started has to refer to the started
    //                       localities
    // \param kill_after     for tests: kills the hub's locality once this
    //                       many answers are there, once. 0: never
    // \param kept           a model on a locality of its own, which every
    //                       hub uses instead of a model of its own; then the
    //                       model outlives a lost hub. nullptr: none
    // \param kill_model_after  for tests, with kept: kills the model's
    //                       locality once this many answers are there,
    //                       once. 0: never
    // \param kill_state     for tests: kills the state locality
    // \param state          the state locality, whose conversation store
    //                       each hub gets: a new hub continues the questions
    //                       of a lost one from their stored steps. nullptr:
    //                       none, a new hub starts them over
    answered_questions answer_questions_apart(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model_maker const& make_model, hub_options const& options,
        std::size_t kill_after = 0, kept_model* kept = nullptr,
        std::size_t kill_model_after = 0,
        kill_after_answers const& kill_state = {},
        state_locality* state = nullptr);

    // How many names of agents are left, of all hubs: locality 0 keeps the
    // only reference to each agent under a name (see hub.cpp). 0 once all
    // hubs have finished, or their agents were released.
    std::size_t count_agent_names();
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::ask_action, agents_hub_ask_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::finish_action, agents_hub_finish_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::replace_model_action, agents_hub_replace_model_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::fail_model_action, agents_hub_fail_model_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::hub::replace_conversation_store_action,
    agents_hub_replace_conversation_store_action)
