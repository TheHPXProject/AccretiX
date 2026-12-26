//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/mutex.hpp>

#include "model/kv_store.hpp"

#include "model/session_parts_store.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::kv_store>, agents_kv_store)
HPX_REGISTER_ACTION(
    agents::server::kv_store::claim_action, agents_kv_store_claim_action)
HPX_REGISTER_ACTION(
    agents::server::kv_store::add_part_action, agents_kv_store_add_part_action)
HPX_REGISTER_ACTION(
    agents::server::kv_store::parts_action, agents_kv_store_parts_action)
HPX_REGISTER_ACTION(
    agents::server::kv_store::end_action, agents_kv_store_end_action)
HPX_REGISTER_ACTION(
    agents::server::kv_store::erase_action, agents_kv_store_erase_action)
HPX_REGISTER_ACTION(
    agents::server::kv_store::stats_action, agents_kv_store_stats_action)

namespace agents {

    namespace server {

        void kv_store::check_owner(
            std::uint64_t const owner, char const* const what) const
        {
            if (owner == 0 || owner != owner_)
            {
                throw std::runtime_error(hpx::util::format(
                    "the KV store refuses {} of owner epoch {}: its owner "
                    "epoch is {}",
                    what, owner, owner_));
            }
        }

        std::uint64_t kv_store::claim()
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            ended_.clear();
            return ++owner_;
        }

        session_parts_store::added kv_store::add_part(
            session_part part, std::uint64_t const owner)
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            try
            {
                check_owner(owner, "a part");
                if (ended_.contains(part.header.session_id))
                {
                    throw std::runtime_error(hpx::util::format(
                        "the KV store refuses a part of {}: the session was "
                        "erased",
                        part.header.session_id));
                }
                session_parts_store::added const a =
                    store_.add(std::move(part));
                ++added_;
                return a;
            }
            catch (...)
            {
                ++refused_;
                throw;
            }
        }

        std::vector<session_part> kv_store::parts(std::string session_id) const
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            return store_.parts(session_id);
        }

        std::uint32_t kv_store::end(std::string session_id) const
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            return store_.end(session_id);
        }

        void kv_store::erase(std::string session_id, std::uint64_t const owner)
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            check_owner(owner, "an erasure");
            ended_.insert(session_id);    // may throw: before the erasure
            store_.erase(session_id);
        }

        kv_store_stats kv_store::stats() const
        {
            std::lock_guard<hpx::mutex> l(mtx_);
            kv_store_stats s;
            s.sessions = store_.sessions();
            s.parts = store_.part_count();
            s.payload_bytes = store_.payload_bytes();
            s.added = added_;
            s.refused = refused_;
            s.owner = owner_;
            return s;
        }
    }    // namespace server

    kv_store create_kv_store(hpx::id_type const& where)
    {
        return hpx::new_<server::kv_store>(
            hpx::named_target(where, hpx::find_root_locality()));
    }

    hpx::id_type create_kv_store_id(hpx::id_type const& where)
    {
        return create_kv_store(where).get_id();
    }

    kv_store_stats get_kv_store_stats(hpx::id_type const& store)
    {
        return kv_store(store).stats().get();
    }
}    // namespace agents
