//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The KV store as a component: parts added and read back through its
// actions, a refused part as an error at the sender, and the store moving to
// every other locality with its sessions. The moves need more than one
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
    bool add_refused(agents::kv_store const& store, session_part part)
    {
        try
        {
            store.add_part(std::move(part)).get();
            return false;
        }
        catch (std::exception const&)
        {
            return true;
        }
    }

    // a conversation of two turns, the second one trimmed
    void fill(agents::kv_store const& store, std::string const& id,
        std::vector<llama_token>& tokens)
    {
        tokens = make_tokens(15, 100);
        HPX_TEST(store.add_part(make_part(tokens, 0, 10, id)).get() ==
            added::appended);
        HPX_TEST(store.add_part(make_part(tokens, 10, 15, id)).get() ==
            added::appended);
        tokens.resize(12);
        for (llama_token x : make_tokens(8, 500))
            tokens.push_back(x);
        HPX_TEST(store.add_part(make_part(tokens, 12, 20, id)).get() ==
            added::truncated);
    }

    void test_here()
    {
        agents::kv_store const store = agents::create_kv_store();
        std::vector<llama_token> t;
        fill(store, "a", t);
        HPX_TEST_EQ(store.end("a").get(), 20u);
        HPX_TEST(holds(store, "a", t));

        // a gap: refused at the sender, the session unchanged
        std::vector<session_part> const before = store.parts("a").get();
        HPX_TEST(
            add_refused(store, make_part(make_tokens(40, 1), 30, 35, "a")));
        HPX_TEST(same_parts(store.parts("a").get(), before));

        agents::kv_store_stats const s = store.stats().get();
        HPX_TEST_EQ(s.sessions, std::size_t(1));
        HPX_TEST_EQ(s.parts, std::size_t(3));
        HPX_TEST_EQ(s.added, std::size_t(3));
        HPX_TEST_EQ(s.refused, std::size_t(1));

        store.erase("a").get();
        HPX_TEST(store.parts("a").get().empty());
        HPX_TEST_EQ(store.stats().get().payload_bytes, std::size_t(0));
    }

    // created on another locality, then moved here and back, with its
    // sessions; parts added on the way continue them
    void test_moved(hpx::id_type const& there)
    {
        agents::kv_store const store = agents::create_kv_store(there);
        std::vector<llama_token> t;
        fill(store, "b", t);
        HPX_TEST(
            add_refused(store, make_part(make_tokens(40, 1), 30, 35, "b")));
        std::vector<session_part> const before = store.parts("b").get();

        hpx::components::migrate<agents::server::kv_store>(
            store.get_id(), hpx::find_here())
            .get();
        HPX_TEST(
            hpx::get_colocation_id(store.get_id()).get() == hpx::find_here());
        HPX_TEST(same_parts(store.parts("b").get(), before));
        for (llama_token x : make_tokens(5, 700))
            t.push_back(x);
        HPX_TEST(
            store.add_part(make_part(t, 20, 25, "b")).get() == added::appended);

        hpx::components::migrate<agents::server::kv_store>(
            store.get_id(), there)
            .get();
        HPX_TEST(hpx::get_colocation_id(store.get_id()).get() == there);
        HPX_TEST(holds(store, "b", t));
        agents::kv_store_stats const s = store.stats().get();
        HPX_TEST_EQ(s.parts, std::size_t(4));
        HPX_TEST_EQ(s.added, std::size_t(4));
        HPX_TEST_EQ(s.refused, std::size_t(1));
    }
}    // namespace

int main()
{
    test_here();
    std::vector<hpx::id_type> const others = hpx::find_remote_localities();
    for (hpx::id_type const& there : others)
        test_moved(there);
    std::cout << "kv_store_test: moved to " << others.size()
              << " other localities\n";
    return hpx::util::report_errors();
}
