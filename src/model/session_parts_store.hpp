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
#include <hpx/serialization/traits/is_bitwise_serializable.hpp>
#include <hpx/serialization/vector.hpp>

#include "session_parts.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// A layout is seven 32-bit integers without padding: HPX copies it as it
// is, and calls serialize() only where the two ends differ in endianness.
static_assert(std::has_unique_object_representations_v<session_kv_layout>);
HPX_IS_BITWISE_SERIALIZABLE(session_kv_layout)

template <typename Archive>
void serialize(Archive& ar, session_kv_layout& l, unsigned)
{
    ar & l.n_layer & l.n_head_kv & l.head_dim_k & l.head_dim_v;
    ar & l.k_type & l.v_type & l.v_trans;
}

// HPX serializes a part field by field and its payload as it is, not a
// temporary copy in llama.cpp's wire format: HPX doesn't copy an array above
// its zero-copy threshold (8 KB by default) but sends it from where it is,
// after the serialization has returned. The part itself lives as long as
// the parcel that holds it. A part read isn't checked here: with zero-copy
// receive the payload arrives after this has returned. add() checks it.
template <typename Archive>
void serialize(Archive& ar, session_part& part, unsigned)
{
    session_part_header& h = part.header;
    ar & h.format_version & h.session_id & h.from & h.to & h.model_id;
    ar & h.layout & h.prefix_hash & h.payload_bytes & h.payload_checksum;
    ar & h.header_checksum & part.payload;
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
