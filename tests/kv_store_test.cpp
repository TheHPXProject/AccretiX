//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The KV store as a component: parts added and read back through its
// actions, a refused part as an error at the sender, owner epochs and erased
// sessions, and the store moving to every other locality with its sessions
// and its owner. The moves need more than one
// locality: the test kv_store_moved runs it with hpxrun.py on 2, and it
// prints to how many other localities it moved the store.

#include <hpx/hpx.hpp>
#include <hpx/hpx_main.hpp>
#include <hpx/modules/testing.hpp>

#include "model/kv_store.hpp"
#include "model/session_parts_store.hpp"

#include "session_parts.h"
#include "synthetic_parts.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using added = agents::session_parts_store::added;
using synthetic::make_part;
using synthetic::make_tokens;

namespace {

    bool same_parts(
        std::vector<session_part> const& a, std::vector<session_part> const& b)
    {
        return a.size() == b.size() &&
            std::equal(a.begin(), a.end(), b.begin(),
                [](session_part const& x, session_part const& y) {
                    return x.header.session_id == y.header.session_id &&
                        x.header.from == y.header.from &&
                        x.header.to == y.header.to &&
                        x.header.prefix_hash == y.header.prefix_hash &&
                        x.payload == y.payload;
                });
    }

    // the store's parts of `id`, merged, equal the part made for all of
    // `tokens`
    bool holds(agents::kv_store const& store, std::string const& id,
        std::vector<llama_token> const& tokens)
    {
        std::vector<session_part> const parts = store.parts(id).get();
        if (parts.empty())
            return false;
        session_part const merged = session_parts_merge(parts);
        session_part const whole =
            make_part(tokens, 0, static_cast<std::uint32_t>(tokens.size()), id);
        return merged.header.to == whole.header.to &&
            merged.payload == whole.payload;
    }

    // whether the store refuses the part, as an error at the sender
    bool add_refused(agents::kv_store const& store, session_part part,
        std::uint64_t const owner)
    {
        try
        {
            store.add_part(std::move(part), owner).get();
            return false;
        }
        catch (std::exception const&)
        {
            return true;
        }
    }

    // whether the store refuses to erase the session
    bool erase_refused(agents::kv_store const& store, std::string const& id,
        std::uint64_t const owner)
    {
        try
        {
            store.erase(id, owner).get();
            return false;
        }
        catch (std::exception const&)
        {
            return true;
        }
    }

    // a conversation of two turns, the second one trimmed
    void fill(agents::kv_store const& store, std::string const& id,
        std::vector<llama_token>& tokens, std::uint64_t const owner)
    {
        tokens = make_tokens(15, 100);
        HPX_TEST(store.add_part(make_part(tokens, 0, 10, id), owner).get() ==
            added::appended);
        HPX_TEST(store.add_part(make_part(tokens, 10, 15, id), owner).get() ==
            added::appended);
        tokens.resize(12);
        for (llama_token x : make_tokens(8, 500))
            tokens.push_back(x);
        HPX_TEST(store.add_part(make_part(tokens, 12, 20, id), owner).get() ==
            added::truncated);
    }

    void test_here()
    {
        agents::kv_store const store = agents::create_kv_store();
        std::uint64_t const owner = store.claim().get();
        HPX_TEST_EQ(owner, std::uint64_t(1));
        std::vector<llama_token> t;
        fill(store, "a", t, owner);
        HPX_TEST_EQ(store.end("a").get(), 20u);
        HPX_TEST(holds(store, "a", t));

        // a gap: refused at the sender, the session unchanged
        std::vector<session_part> const before = store.parts("a").get();
        HPX_TEST(add_refused(
            store, make_part(make_tokens(40, 1), 30, 35, "a"), owner));
        HPX_TEST(same_parts(store.parts("a").get(), before));

        agents::kv_store_stats const s = store.stats().get();
        HPX_TEST_EQ(s.sessions, std::size_t(1));
        HPX_TEST_EQ(s.parts, std::size_t(3));
        HPX_TEST_EQ(s.added, std::size_t(3));
        HPX_TEST_EQ(s.refused, std::size_t(1));
        HPX_TEST_EQ(s.owner, owner);

        store.erase("a", owner).get();
        HPX_TEST(store.parts("a").get().empty());
        HPX_TEST_EQ(store.stats().get().payload_bytes, std::size_t(0));
    }

    // Only the current owner writes, and an erased session takes no parts
    // until the next claim
    void test_owners()
    {
        agents::kv_store const store = agents::create_kv_store();
        std::vector<llama_token> const t = make_tokens(10, 100);

        // nobody has claimed it yet
        HPX_TEST(add_refused(store, make_part(t, 0, 10, "a"), 0));
        HPX_TEST(add_refused(store, make_part(t, 0, 10, "a"), 1));

        std::uint64_t const first = store.claim().get();
        HPX_TEST(store.add_part(make_part(t, 0, 5, "a"), first).get() ==
            added::appended);

        // a new owner: the first one can't add or erase any more, and the
        // session stays as it was
        std::uint64_t const second = store.claim().get();
        HPX_TEST(second > first);
        HPX_TEST(add_refused(store, make_part(t, 5, 10, "a"), first));
        HPX_TEST(erase_refused(store, "a", first));
        HPX_TEST_EQ(store.end("a").get(), 5u);
        HPX_TEST(store.add_part(make_part(t, 5, 10, "a"), second).get() ==
            added::appended);

        // erased: a part still on its way is refused, also one from 0
        store.erase("a", second).get();
        HPX_TEST(add_refused(store, make_part(t, 0, 10, "a"), second));
        HPX_TEST_EQ(store.end("a").get(), 0u);

        // other sessions go on
        HPX_TEST(store.add_part(make_part(t, 0, 10, "b"), second).get() ==
            added::appended);

        // the next owner may start the session again
        std::uint64_t const third = store.claim().get();
        HPX_TEST(store.add_part(make_part(t, 0, 10, "a"), third).get() ==
            added::appended);

        agents::kv_store_stats const s = store.stats().get();
        HPX_TEST_EQ(s.sessions, std::size_t(2));
        HPX_TEST_EQ(s.added, std::size_t(4));
        HPX_TEST_EQ(s.refused, std::size_t(4));
        HPX_TEST_EQ(s.owner, third);
    }

    // created on another locality, then moved here and back, with its
    // sessions; parts added on the way continue them
    void test_moved(hpx::id_type const& there)
    {
        agents::kv_store const store = agents::create_kv_store(there);
        std::uint64_t const owner = store.claim().get();
        std::vector<llama_token> t;
        fill(store, "b", t, owner);
        HPX_TEST(add_refused(
            store, make_part(make_tokens(40, 1), 30, 35, "b"), owner));
        std::vector<session_part> const before = store.parts("b").get();

        // A part larger than HPX's zero-copy threshold (8 KB): its payload
        // is sent from the part, not copied, both ways
        std::vector<llama_token> const big = make_tokens(2000, 1000);
        HPX_TEST(store.add_part(make_part(big, 0, 2000, "big"), owner).get() ==
            added::appended);
        HPX_TEST(holds(store, "big", big));

        // an erased session, which stays erased after the moves
        std::vector<llama_token> const c = make_tokens(10, 900);
        HPX_TEST(store.add_part(make_part(c, 0, 10, "c"), owner).get() ==
            added::appended);
        store.erase("c", owner).get();

        hpx::components::migrate<agents::server::kv_store>(
            store.get_id(), hpx::find_here())
            .get();
        HPX_TEST(
            hpx::get_colocation_id(store.get_id()).get() == hpx::find_here());
        HPX_TEST(same_parts(store.parts("b").get(), before));
        for (llama_token x : make_tokens(5, 700))
            t.push_back(x);
        HPX_TEST(store.add_part(make_part(t, 20, 25, "b"), owner).get() ==
            added::appended);

        hpx::components::migrate<agents::server::kv_store>(
            store.get_id(), there)
            .get();
        HPX_TEST(hpx::get_colocation_id(store.get_id()).get() == there);
        HPX_TEST(holds(store, "b", t));
        HPX_TEST(holds(store, "big", big));
        HPX_TEST(add_refused(store, make_part(c, 0, 10, "c"), owner));
        agents::kv_store_stats const s = store.stats().get();
        HPX_TEST_EQ(s.parts, std::size_t(5));
        HPX_TEST_EQ(s.added, std::size_t(6));
        HPX_TEST_EQ(s.refused, std::size_t(2));
        HPX_TEST_EQ(s.owner, owner);
    }
}    // namespace

int main()
{
    test_here();
    test_owners();
    std::vector<hpx::id_type> const others = hpx::find_remote_localities();
    for (hpx::id_type const& there : others)
        test_moved(there);
    std::cout << "kv_store_test: moved to " << others.size()
              << " other localities\n";
    return hpx::util::report_errors();
}
