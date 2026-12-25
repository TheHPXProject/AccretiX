//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include <hpx/serialization/input_archive.hpp>
#include <hpx/serialization/map.hpp>
#include <hpx/serialization/output_archive.hpp>
#include <hpx/serialization/serialize.hpp>
#include <hpx/serialization/string.hpp>
#include <hpx/serialization/vector.hpp>

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// HPX serializes a part in llama.cpp's wire format (session_part_to_bytes),
// checked again when it is read
inline void serialize(
    hpx::serialization::output_archive& ar, session_part& part, unsigned)
{
    std::vector<std::uint8_t> bytes = session_part_to_bytes(part);
    ar << bytes;
}

inline void serialize(
    hpx::serialization::input_archive& ar, session_part& part, unsigned)
{
    std::vector<std::uint8_t> bytes;
    ar >> bytes;
    session_part read = session_part_from_bytes(bytes.data(), bytes.size());
    // from_bytes checks only the framing: the checksums, the layout and the
    // range as add() does, so that a moved store holds only valid parts
    std::string const problem = session_part_check(read);
    if (!problem.empty())
    {
        throw std::runtime_error("a serialized KV part is invalid: " + problem);
    }
    part = std::move(read);
}

namespace agents {

    // The parts of the model's KV cache for each conversation, from its first
    // turn: what the KV store (AccretiX-study, chapter 04) keeps on the host.
    //
    // The engine of llama.cpp sends a part after every step of a session
    // (library_options::part_sink): the tokens and the KV cache for positions
    // [from, to). A part continues the session where the previous one ended,
    // or, when the step reused only a prefix of the session's tokens (a
    // trimmed history), it starts inside what the store has. Each part
    // carries the hash of the tokens before it, so the store can tell
    // whether it continues the conversation it has.
    //
    // This class only keeps the parts; the component around it is kv_store
    // (model/kv_store.hpp). Not thread-safe.
    class session_parts_store
    {
    public:
        // What add() did with a part
        enum class added
        {
            appended,       // it continued the session where it ended
            truncated,      // it started inside the session, which was cut
                            // back to its beginning first
            started_over    // it started at 0, the session was replaced
        };

        // Add a part of a session. Throws std::runtime_error, and keeps the
        // session as it was, if the part fails session_part_check, if it
        // doesn't start at 0 and the store has no part of its session, if
        // it starts past the session's end (a part is missing), if its model
        // or KV layout differ from the session's, or if the tokens before it
        // aren't the session's tokens before that position. The engine then
        // sends the session again from 0 with its next part.
        added add(session_part part);

        // The session's parts, in order, for engine::import_parts. Empty
        // for a session the store doesn't have.
        std::vector<session_part> parts(std::string const& session_id) const;

        // where the session's tokens end, 0 for an unknown session
        std::uint32_t end(std::string const& session_id) const;

        // Forget a session, when its conversation has ended
        void erase(std::string const& session_id);

        std::size_t sessions() const noexcept
        {
            return sessions_.size();
        }

        // the parts of all sessions
        std::size_t part_count() const noexcept;

        // the bytes of all parts' payloads
        std::size_t payload_bytes() const noexcept
        {
            return payload_bytes_;
        }

    private:
        // the parts of a session, in order, from 0 without a gap
        using session = std::vector<session_part>;

        // the hash of the session's tokens before position `at`, in
        // (0, end]
        static std::uint64_t tokens_hash_before(
            session const& s, std::uint32_t at);

        friend class hpx::serialization::access;

        // for the component around the store, which moves with its locality
        template <typename Archive>
        void serialize(Archive& ar, unsigned)
        {
            // clang-format off
            ar & sessions_ & payload_bytes_;
            // clang-format on
        }

        std::map<std::string, session> sessions_;
        std::size_t payload_bytes_ = 0;
    };
}    // namespace agents
