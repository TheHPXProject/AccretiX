//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// An executor that decides for each call whether a kernel (see
// kernel_statistics.hpp) runs on the CPUs of the node or on a Tensix core.
//
// It is made of the two executors that HPX has for this: the module
// async_tensix's tensix_executor, on the cores that it takes from the pool of
// the locality, and HPX's parallel_executor for the CPUs. To run on one side
// only, use that executor instead.
//
// The decision is made by a hint, as HPX's guided_pool_executor chooses a
// thread pool with pool_numa_hint. measured_hint, the default, uses the time
// that calls took on each side, separately for each size of work if the
// kernel estimates its work.
//
// A call on the Tensix side that fails (a kernel times out, or a core can't
// be used) retires the executor's cores and runs again on the CPUs.

#pragma once

#include <hpx/execution.hpp>
#include <hpx/future.hpp>
#include <hpx/modules/async_tensix.hpp>

#include "tensix/kernel_statistics.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace agents::tensix {

    struct choice
    {
        side where;
        reason why;
    };

    // The result of a call, and where it ran and why, for those who count
    // the calls themselves (see choosing_executor::async_run)
    template <typename T>
    struct ran
    {
        T value;
        choice where;
    };

    // The faster side so far. A side that hasn't run yet is tried first, and
    // every try_every-th call runs on the slower side, so that its time stays
    // current; a change of load can make it the faster one.
    struct measured_hint
    {
        std::size_t try_every = 16;

        choice operator()(kernel_statistics::times const& t) const
        {
            auto const tried = [&](side s) {
                return t.calls[static_cast<std::size_t>(s)] != 0;
            };
            if (!tried(side::tensix))
                return {side::tensix, reason::trying};
            if (!tried(side::cpus))
                return {side::cpus, reason::trying};

            auto const mean = [&](side s) {
                return t.mean[static_cast<std::size_t>(s)];
            };
            side const faster = mean(side::cpus) <= mean(side::tensix) ?
                side::cpus :
                side::tensix;
            side const slower =
                faster == side::cpus ? side::tensix : side::cpus;
            if (try_every != 0 && t.all % try_every == try_every - 1)
                return {slower, reason::trying};
            return {faster, reason::measured};
        }
    };

    namespace detail {

        // Runs the kernel here, and measures and counts the call
        template <typename F>
        auto run_on_cpus(F const& f, kernel_key const& key, reason const why)
        {
            auto const start = std::chrono::steady_clock::now();

            // A call after a failure isn't measured: it would count the time
            // of the failure for the CPUs
            auto const done = [&] {
                kernel_statistics& stats = this_locality_statistics();
                if (why != reason::failed)
                    stats.add_time(key, side::cpus, seconds_since(start));
                stats.count(side::cpus, why);
            };

            if constexpr (std::is_void_v<decltype(f())>)
            {
                f();
                done();
            }
            else
            {
                auto r = f();
                done();
                return r;
            }
        }
    }    // namespace detail

    template <typename Hint = measured_hint>
    class choosing_executor
    {
    public:
        using execution_category = hpx::execution::parallel_execution_tag;

        // Takes up to `cores` Tensix cores with the program from the pool of
        // this locality, or none if fewer than `min_cores` are free. Without
        // any, every call runs on the CPUs.
        explicit choosing_executor(hpx::tensix::experimental::program const& p,
            std::size_t const cores = 1, std::size_t const min_cores = 1,
            Hint hint = {})
          : program_(p.id)
          , state_(std::make_shared<state>())
          , hint_(std::move(hint))
        {
            state_->pool = hpx::tensix::experimental::get_local_pool();
            if (!state_->pool)
                return;

            hpx::tensix::experimental::leased_targets t =
                state_->pool->acquire(p, cores, min_cores);
            if (t.targets.empty())
                return;

            state_->tensix.emplace(t);
            state_->leased = std::move(t);
        }

        // Whether calls can run on Tensix cores: it got cores, and they
        // haven't failed
        bool has_cores() const noexcept
        {
            return state_->tensix &&
                !state_->retired.load(std::memory_order_acquire);
        }

        std::size_t num_cores() const noexcept
        {
            return has_cores() ? state_->leased.targets.size() : 0;
        }

        // Runs the kernel on the side that the hint chooses
        template <typename F>
            requires hpx::tensix::experimental::is_call_kernel_v<F>
        auto async_execute(F const& f) const
        {
            return execute(f, [](choice) {});
        }

        // The same, and tells where the call ran and why: on the CPUs with
        // reason::failed if it failed on the Tensix side
        template <typename F>
            requires hpx::tensix::experimental::is_call_kernel_v<F> &&
            (!std::is_void_v<typename hpx::tensix::experimental::call_kernel<
                    F>::result_type>)
        auto async_run(F const& f) const
        {
            using result_type =
                typename hpx::tensix::experimental::call_kernel<F>::result_type;

            // set by execute before the result is ready
            auto where = std::make_shared<choice>();
            return execute(f, [where](choice const c) {
                *where = c;
            }).then(hpx::launch::sync, [where](hpx::future<result_type>&& r) {
                return ran<result_type>{r.get(), *where};
            });
        }

        template <typename F>
            requires hpx::tensix::experimental::is_call_kernel_v<F>
        auto sync_execute(F const& f) const
        {
            return async_execute(f).get();
        }

        // The cores failed: calls of this executor and its copies run on the
        // CPUs from now on, and the pool doesn't hand out the cores again once
        // all copies are gone
        void retire() const
        {
            state_->retire();
        }

        friend bool operator==(
            choosing_executor const& lhs, choosing_executor const& rhs) noexcept
        {
            return lhs.state_ == rhs.state_;
        }

    private:
        // Runs the kernel where the hint chooses, and calls report(choice)
        // with where it ran before the result is ready
        template <typename F, typename Report>
        auto execute(F const& f, Report report) const
        {
            using result_type =
                typename hpx::tensix::experimental::call_kernel<F>::result_type;

            kernel_key const key = detail::key_of(program_, f);
            choice c = hint_(this_locality_statistics().get(key));
            if (c.where == side::tensix && !has_cores())
                c = {side::cpus, reason::no_cores};

            if (c.where == side::cpus)
            {
                report(c);
                return hpx::async(cpus_, [f, key, why = c.why]() {
                    return detail::run_on_cpus(f, key, why);
                });
            }

            auto const start = std::chrono::steady_clock::now();
            hpx::future<result_type> r = state_->tensix->async_execute(f);

            // The state is shared with the copies of the executor: retiring
            // the cores takes them from all copies
            return r.then(hpx::launch::sync,
                [s = state_, f, key, why = c.why, start, report](
                    hpx::future<result_type>&& r) -> result_type {
                    if (!r.has_exception())
                    {
                        kernel_statistics& stats = this_locality_statistics();
                        stats.add_time(
                            key, side::tensix, detail::seconds_since(start));
                        stats.count(side::tensix, why);
                        report(choice{side::tensix, why});
                        return r.get();
                    }

                    // The cores failed: don't use them again, and run this
                    // call on the CPUs instead
                    s->retire();
                    report(choice{side::cpus, reason::failed});
                    return detail::run_on_cpus(f, key, reason::failed);
                });
        }

        // What the copies of an executor share
        struct state
        {
            std::shared_ptr<hpx::tensix::experimental::core_pool> pool;
            hpx::tensix::experimental::leased_targets leased;    // for retire
            std::optional<hpx::tensix::experimental::tensix_executor> tensix;
            std::atomic<bool> retired{false};

            void retire()
            {
                // once, whichever call fails first
                if (tensix &&
                    !retired.exchange(true, std::memory_order_acq_rel))
                {
                    pool->retire(leased);
                }
            }
        };

        std::uint64_t program_ = 0;
        std::shared_ptr<state> state_;
        hpx::execution::parallel_executor cpus_;
        Hint hint_;
    };
}    // namespace agents::tensix

template <typename Hint>
struct hpx::execution::experimental::is_two_way_executor<
    agents::tensix::choosing_executor<Hint>> : std::true_type
{
};
