//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The KV store's parts of a session: appending, cutting back for a part that
// starts inside the session, starting over, and what it refuses. With
// synthetic parts in llama.cpp's part format, whose KV bytes depend on the
// position and the token, so a part of another history differs.

#include "model/session_parts_store.hpp"

#include "session_parts.h"
#include "synthetic_parts.hpp"

#include <hpx/modules/testing.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using agents::session_parts_store;
using synthetic::make_part;
using synthetic::make_tokens;

namespace {

    // the store's parts of "s", merged, equal the part made for all of
    // `tokens`
    bool holds(session_parts_store const& store,
        std::vector<llama_token> const& tokens)
    {
        auto const parts = store.parts("s");
        if (parts.empty())
            return tokens.empty();
        session_part const merged = session_parts_merge(parts);
        session_part const whole =
            make_part(tokens, 0, static_cast<std::uint32_t>(tokens.size()));
        return merged.header.to == whole.header.to &&
            merged.payload == whole.payload;
    }

    std::size_t bytes_of(
        session_parts_store const& store, std::vector<std::string> const& ids)
    {
        std::size_t n = 0;
        for (auto const& id : ids)
            for (auto const& p : store.parts(id))
                n += p.payload.size();
        return n;
    }

    bool refused(session_parts_store& store, session_part part)
    {
        try
        {
            store.add(std::move(part));
            return false;
        }
        catch (std::runtime_error const&)
        {
            return true;
        }
    }
}    // namespace

int main()
{
    using added = session_parts_store::added;
    session_parts_store store;

    // the first turns of a conversation
    std::vector<llama_token> t = make_tokens(15, 100);
    HPX_TEST(store.add(make_part(t, 0, 10)) == added::appended);
    HPX_TEST(store.add(make_part(t, 10, 15)) == added::appended);
    HPX_TEST_EQ(store.end("s"), 15u);
    HPX_TEST_EQ(store.parts("s").size(), std::size_t(2));
    HPX_TEST(holds(store, t));

    // a trimmed history: the next turn keeps 12 tokens, inside the last part
    std::vector<llama_token> t2(t.begin(), t.begin() + 12);
    for (llama_token x : make_tokens(8, 500))
        t2.push_back(x);
    HPX_TEST(store.add(make_part(t2, 12, 20)) == added::truncated);
    HPX_TEST_EQ(store.end("s"), 20u);
    HPX_TEST_EQ(store.parts("s").size(), std::size_t(3));
    HPX_TEST(holds(store, t2));

    // cut back exactly at the end of a part: that part stays whole
    std::vector<llama_token> t3(t2.begin(), t2.begin() + 10);
    for (llama_token x : make_tokens(15, 900))
        t3.push_back(x);
    HPX_TEST(store.add(make_part(t3, 10, 25)) == added::truncated);
    HPX_TEST_EQ(store.parts("s").size(), std::size_t(2));
    HPX_TEST(holds(store, t3));

    // cut back inside the first part
    std::vector<llama_token> t4(t3.begin(), t3.begin() + 4);
    for (llama_token x : make_tokens(6, 1300))
        t4.push_back(x);
    HPX_TEST(store.add(make_part(t4, 4, 10)) == added::truncated);
    HPX_TEST_EQ(store.parts("s").size(), std::size_t(2));
    HPX_TEST(holds(store, t4));
    HPX_TEST_EQ(store.payload_bytes(), bytes_of(store, {"s"}));

    // refused parts leave the session as it was
    std::vector<session_part> const before = store.parts("s");
    auto const unchanged = [&] {
        auto const now = store.parts("s");
        return now.size() == before.size() &&
            std::equal(now.begin(), now.end(), before.begin(),
                [](session_part const& a, session_part const& b) {
                    return a.payload == b.payload &&
                        a.header.from == b.header.from &&
                        a.header.to == b.header.to;
                });
    };
    std::vector<llama_token> t5 = t4;
    for (llama_token x : make_tokens(30, 2000))
        t5.push_back(x);
    HPX_TEST(refused(store, make_part(t5, 12, 20)));    // a gap: ends at 10
    std::vector<llama_token> other = make_tokens(20, 3000);
    HPX_TEST(refused(store, make_part(other, 8, 12)));    // another history
    HPX_TEST(refused(store, make_part(t5, 10, 14, "s", 8)));    // model
    session_kv_layout wide = synthetic::layout();
    wide.head_dim_k = 8;
    HPX_TEST(refused(store, make_part(t5, 10, 14, "s", 7, wide)));    // layout
    session_part corrupt = make_part(t5, 10, 14);
    corrupt.payload.back() ^= 1;
    HPX_TEST(refused(store, corrupt));    // checksum
    session_part bad_start = make_part(t5, 0, 4);
    bad_start.header.prefix_hash ^= 1;
    session_part_seal(bad_start);
    HPX_TEST(refused(store, bad_start));    // tokens before position 0
    HPX_TEST(unchanged());
    HPX_TEST(refused(store, make_part(t5, 4, 8, "unknown")));    // no session
    HPX_TEST_EQ(store.sessions(), std::size_t(1));

    // a second session beside the first, then the first starts over
    std::vector<llama_token> u = make_tokens(9, 4000);
    HPX_TEST(store.add(make_part(u, 0, 9, "u")) == added::appended);
    HPX_TEST_EQ(store.sessions(), std::size_t(2));
    HPX_TEST(store.add(make_part(other, 0, 6)) == added::started_over);
    HPX_TEST_EQ(store.parts("s").size(), std::size_t(1));
    HPX_TEST(holds(
        store, std::vector<llama_token>(other.begin(), other.begin() + 6)));
    HPX_TEST_EQ(store.payload_bytes(), bytes_of(store, {"s", "u"}));

    store.erase("s");
    HPX_TEST(store.parts("s").empty());
    HPX_TEST_EQ(store.end("s"), 0u);
    HPX_TEST_EQ(store.sessions(), std::size_t(1));
    HPX_TEST_EQ(store.payload_bytes(), bytes_of(store, {"u"}));

    return hpx::util::report_errors();
}
