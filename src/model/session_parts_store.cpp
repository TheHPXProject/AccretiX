//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "model/session_parts_store.hpp"

#include <hpx/modules/format.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // the hash of the tokens before `prefix_hash`'s position, continued
        // over the first `n` tokens of `part`
        std::uint64_t continue_hash(std::uint64_t prefix_hash,
            session_part const& part, std::uint32_t n)
        {
            return session_fnv1a(part.payload.data(),
                4 * static_cast<std::size_t>(n), prefix_hash);
        }

        [[noreturn]] void refuse(
            session_part_header const& h, std::string const& why)
        {
            throw std::runtime_error(hpx::util::format(
                "the KV store refuses part [{}, {}) of {}: {}", h.from, h.to,
                h.session_id, why));
        }

        std::size_t parts_bytes(
            std::vector<session_part> const& parts, std::size_t first = 0)
        {
            std::size_t n = 0;
            std::for_each(parts.begin() + static_cast<std::ptrdiff_t>(first),
                parts.end(),
                [&](session_part const& p) { n += p.payload.size(); });
            return n;
        }
    }    // namespace

    std::uint64_t session_parts_store::tokens_hash_before(
        session const& s, std::uint32_t at)
    {
        // the part that holds position `at`, or the one that ends there
        auto const it = std::find_if(s.begin(), s.end(),
            [&](session_part const& p) { return at <= p.header.to; });
        auto const& part = *it;
        return continue_hash(
            part.header.prefix_hash, part, at - part.header.from);
    }

    session_parts_store::added session_parts_store::add(session_part part)
    {
        session_part_header const& h = part.header;
        std::string const problem = session_part_check(part);
        if (!problem.empty())
        {
            refuse(h, problem);
        }

        if (h.from == 0)
        {
            // a new session, or the engine sends it again from the start
            if (h.prefix_hash != session_tokens_hash(nullptr, 0))
            {
                refuse(h, "it starts at 0 with tokens before it");
            }
            // everything that can throw happens before the store changes
            std::size_t const bytes = part.payload.size();
            session fresh;
            fresh.push_back(std::move(part));
            auto const [it, inserted] =
                sessions_.try_emplace(fresh.front().header.session_id);
            payload_bytes_ = payload_bytes_ - parts_bytes(it->second) + bytes;
            it->second.swap(fresh);
            return inserted ? added::appended : added::started_over;
        }

        auto const found = sessions_.find(h.session_id);
        if (found == sessions_.end())
        {
            refuse(h, "the store has no part of the session before it");
        }
        session& s = found->second;
        session_part_header const& first = s.front().header;
        std::uint32_t const end = s.back().header.to;
        if (h.model_id != first.model_id)
        {
            refuse(h, "its model differs from the session's");
        }
        if (h.layout != first.layout)
        {
            refuse(h, "its KV layout differs from the session's");
        }
        if (h.from > end)
        {
            refuse(h,
                hpx::util::format(
                    "the session ends at {}, a part is missing", end));
        }
        if (h.prefix_hash != tokens_hash_before(s, h.from))
        {
            refuse(h, "the tokens before it aren't the session's");
        }

        // Everything that can throw happens before the session changes: the
        // head below, and the room for the parts, so that the push_backs
        // don't allocate. A failed add leaves the session as it was.
        s.reserve(s.size() + 1);
        if (h.from == end)
        {
            payload_bytes_ += part.payload.size();
            s.push_back(std::move(part));
            return added::appended;
        }

        // Cut the session back to h.from: the parts before the one that holds
        // position h.from stay, that one is shortened to its tokens before
        // h.from (or goes, if it starts there), the later ones go. At most
        // the head and the part come after the parts kept, so the session
        // grows by one part at most, which the reserve above made room for.
        auto const holder = std::find_if(s.begin(), s.end(),
            [&](session_part const& p) { return h.from < p.header.to; });
        auto const at = static_cast<std::size_t>(holder - s.begin());
        std::vector<session_part> head;
        if (holder->header.from < h.from)
        {
            head.push_back(session_part_head(*holder, h.from));
        }

        payload_bytes_ -= parts_bytes(s, at);
        s.erase(holder, s.end());
        if (!head.empty())
        {
            payload_bytes_ += head.front().payload.size();
            s.push_back(std::move(head.front()));
        }
        payload_bytes_ += part.payload.size();
        s.push_back(std::move(part));
        return added::truncated;
    }

    std::vector<session_part> session_parts_store::parts(
        std::string const& session_id) const
    {
        auto const found = sessions_.find(session_id);
        return found == sessions_.end() ? std::vector<session_part>{} :
                                          found->second;
    }

    std::uint32_t session_parts_store::end(std::string const& session_id) const
    {
        auto const found = sessions_.find(session_id);
        return found == sessions_.end() ? 0 : found->second.back().header.to;
    }

    std::size_t session_parts_store::part_count() const noexcept
    {
        std::size_t n = 0;
        std::for_each(sessions_.begin(), sessions_.end(),
            [&](auto const& s) { n += s.second.size(); });
        return n;
    }

    void session_parts_store::erase(std::string const& session_id)
    {
        auto const found = sessions_.find(session_id);
        if (found != sessions_.end())
        {
            payload_bytes_ -= parts_bytes(found->second);
            sessions_.erase(found);
        }
    }
}    // namespace agents
