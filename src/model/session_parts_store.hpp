//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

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
    // This class only keeps the parts; the component around it, which the
    // model's locality sends to and which moves with its locality, comes
    // later.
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

        // the bytes of all parts' payloads
        std::size_t payload_bytes() const noexcept
        {
            return payload_bytes_;
        }

    private:
        struct session
        {
            std::vector<session_part> parts;
        };

        // the hash of the session's tokens before position `at`, in
        // (0, end]
        static std::uint64_t tokens_hash_before(
            session const& s, std::uint32_t at);

        std::map<std::string, session> sessions_;
        std::size_t payload_bytes_ = 0;
    };
}    // namespace agents
