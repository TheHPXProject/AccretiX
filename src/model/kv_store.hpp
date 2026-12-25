//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/mutex.hpp>
#include <hpx/serialization/set.hpp>

#include "model/kv_store_stats.hpp"
#include "model/session_parts_store.hpp"

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace server {

        // The KV store (AccretiX-study, chapter 04): the parts of the
        // model's KV cache for every conversation, from its first turn, on
        // the host. The model's locality sends it a part after every step of
        // a session; when a session's cache is lost (evicted, or with the
        // model's locality), the model imports the session's parts again.
        //
        // Only the current owner writes: a model claims the store when it
        // is created and gets a new owner epoch, and parts and erasures
        // carry it. Those of an earlier owner are refused, so a model taken
        // for lost, or a stale retry of one, can't change a session after
        // its replacement started. An erased session takes no more parts
        // until the next claim, so a part still on its way when the
        // conversation ends can't bring the session back.
        //
        // A component around session_parts_store, so that every locality
        // can reach it. It supports migration, so that it can be created
        // with hpx::named_target (its id is managed on locality 0) and can
        // move with its parts to another locality.
        struct kv_store
          : hpx::components::migration_support<
                hpx::components::component_base<kv_store>>
        {
            kv_store() = default;

            // see the client below
            std::uint64_t claim();
            session_parts_store::added add_part(
                session_part part, std::uint64_t owner);
            std::vector<session_part> parts(std::string session_id) const;
            std::uint32_t end(std::string session_id) const;
            void erase(std::string session_id, std::uint64_t owner);
            kv_store_stats stats() const;

            HPX_DEFINE_COMPONENT_ACTION(kv_store, claim)
            HPX_DEFINE_COMPONENT_ACTION(kv_store, add_part)
            HPX_DEFINE_COMPONENT_ACTION(kv_store, parts)
            HPX_DEFINE_COMPONENT_ACTION(kv_store, end)
            HPX_DEFINE_COMPONENT_ACTION(kv_store, erase)
            HPX_DEFINE_COMPONENT_ACTION(kv_store, stats)

            // HPX needs the rest for the migration: it serializes the store
            // and moves it into a new one on the other locality. The lock
            // doesn't go along.
            kv_store(kv_store&& rhs)
              : store_(std::move(rhs.store_))
              , added_(rhs.added_)
              , refused_(rhs.refused_)
              , owner_(rhs.owner_)
              , ended_(std::move(rhs.ended_))
            {
            }
            kv_store& operator=(kv_store&&) = delete;

            template <typename Archive>
            void serialize(Archive& ar, unsigned)
            {
                // clang-format off
                ar & store_ & added_ & refused_ & owner_ & ended_;
                // clang-format on
            }

        private:
            mutable hpx::mutex mtx_;
            session_parts_store store_;
            std::size_t added_ = 0;
            std::size_t refused_ = 0;
            std::uint64_t owner_ = 0;
            // the sessions erased since the last claim
            std::set<std::string> ended_;

            // throws if `owner` isn't the current owner epoch
            void check_owner(std::uint64_t owner, char const* what) const;
        };
    }    // namespace server

    // The client: refers to the KV store on any locality, and can be copied
    // freely
    class kv_store
      : public hpx::components::client_base<kv_store, server::kv_store>
    {
        using base_type =
            hpx::components::client_base<kv_store, server::kv_store>;

    public:
        kv_store() = default;
        kv_store(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit kv_store(hpx::id_type const& id)
          : base_type(id)
        {
        }

        // Makes the caller the store's owner: returns a new owner epoch,
        // for add_part and erase. Writes with an earlier one are refused
        // from now on, and erased sessions take parts again.
        hpx::future<std::uint64_t> claim() const
        {
            return hpx::async<server::kv_store::claim_action>(this->get_id());
        }

        // Adds a part of a session, see session_parts_store::add. The
        // future holds an error if the store refused the part (also for an
        // earlier owner epoch, or a session erased since the last claim);
        // the session in the store is then as it was.
        hpx::future<session_parts_store::added> add_part(
            session_part part, std::uint64_t owner) const
        {
            return hpx::async<server::kv_store::add_part_action>(
                this->get_id(), std::move(part), owner);
        }

        // The session's parts, in order, for engine::import_parts. Empty for
        // a session the store doesn't have.
        hpx::future<std::vector<session_part>> parts(
            std::string session_id) const
        {
            return hpx::async<server::kv_store::parts_action>(
                this->get_id(), std::move(session_id));
        }

        // where the session's tokens end, 0 for an unknown session
        hpx::future<std::uint32_t> end(std::string session_id) const
        {
            return hpx::async<server::kv_store::end_action>(
                this->get_id(), std::move(session_id));
        }

        // Forgets a session, when its conversation has ended. It takes no
        // more parts until the next claim. The future holds an error for an
        // earlier owner epoch, and the session stays.
        hpx::future<void> erase(
            std::string session_id, std::uint64_t owner) const
        {
            return hpx::async<server::kv_store::erase_action>(
                this->get_id(), std::move(session_id), owner);
        }

        hpx::future<kv_store_stats> stats() const
        {
            return hpx::async<server::kv_store::stats_action>(this->get_id());
        }
    };

    // Creates the KV store on the given locality, with its id managed on
    // locality 0
    kv_store create_kv_store(hpx::id_type const& where = hpx::find_here());
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::claim_action, agents_kv_store_claim_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::add_part_action, agents_kv_store_add_part_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::parts_action, agents_kv_store_parts_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::end_action, agents_kv_store_end_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::erase_action, agents_kv_store_erase_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::stats_action, agents_kv_store_stats_action)
