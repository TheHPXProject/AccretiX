//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/mutex.hpp>

#include "model/session_parts_store.hpp"

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    // How much the KV store holds
    struct kv_store_stats
    {
        std::size_t sessions = 0;
        std::size_t parts = 0;
        std::size_t payload_bytes = 0;
        std::size_t added = 0;      // parts accepted so far
        std::size_t refused = 0;    // parts refused so far

        template <typename Archive>
        void serialize(Archive& ar, unsigned)
        {
            // clang-format off
            ar & sessions & parts & payload_bytes & added & refused;
            // clang-format on
        }
    };

    namespace server {

        // The KV store (AccretiX-study, chapter 04): the parts of the
        // model's KV cache for every conversation, from its first turn, on
        // the host. The model's locality sends it a part after every step of
        // a session; when a session's cache is lost (evicted, or with the
        // model's locality), the model imports the session's parts again.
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
            session_parts_store::added add_part(session_part part);
            std::vector<session_part> parts(std::string session_id) const;
            std::uint32_t end(std::string session_id) const;
            void erase(std::string session_id);
            kv_store_stats stats() const;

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
            {
            }
            kv_store& operator=(kv_store&&) = delete;

            template <typename Archive>
            void serialize(Archive& ar, unsigned)
            {
                // clang-format off
                ar & store_ & added_ & refused_;
                // clang-format on
            }

        private:
            mutable hpx::mutex mtx_;
            session_parts_store store_;
            std::size_t added_ = 0;
            std::size_t refused_ = 0;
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

        // Adds a part of a session, see session_parts_store::add. The
        // future holds an error if the store refused the part; the session
        // in the store is then as it was.
        hpx::future<session_parts_store::added> add_part(
            session_part part) const
        {
            return hpx::async<server::kv_store::add_part_action>(
                this->get_id(), std::move(part));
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

        // Forgets a session, when its conversation has ended
        hpx::future<void> erase(std::string session_id) const
        {
            return hpx::async<server::kv_store::erase_action>(
                this->get_id(), std::move(session_id));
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
    agents::server::kv_store::add_part_action, agents_kv_store_add_part_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::parts_action, agents_kv_store_parts_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::end_action, agents_kv_store_end_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::erase_action, agents_kv_store_erase_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::kv_store::stats_action, agents_kv_store_stats_action)
