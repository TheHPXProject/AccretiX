//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Puts the Tracy recordings of AccretiX's localities on one timeline, that of
// locality 0's steady clock. Each recording has a message "accretix.clock" with
// the offset of its locality's clock (src/agents/clock_offset.hpp). Unlike
// Tracy's own tracy-merge, it keeps the name of each zone, which HPX sets per
// zone, and it shows the zones of devices, but as zones of a thread of their
// own: Tracy's interface for importing has no GPU zones.
//
// accretix-tracy-merge -o merged.tracy [--parcels] a.tracy b.tracy ...
//
// --parcels matches the messages of HPX_WITH_PARCEL_PROFILING across the
// recordings: each parcel created in one and received in another, and the task
// that its action runs in, and tells how long each took on the new timeline.
//
// A recording that can't be used is named and left out: one that Tracy can't
// read, or one without the message.

#include "TracyFileRead.hpp"
#include "TracyFileWrite.hpp"
#include "TracyWorker.hpp"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

    using timeline_event = tracy::Worker::ImportEventTimeline;
    using message_event = tracy::Worker::ImportEventMessages;
    using plot_event = tracy::Worker::ImportEventPlots;

    // One "accretix.clock" message of a recording
    struct clock_message
    {
        std::int64_t time = 0;    // in the recording
        std::uint32_t locality = 0;
        std::int64_t offset_ns = 0;
        std::int64_t round_trip_ns = 0;
        std::int64_t steady_ns = 0;
    };

    std::optional<std::int64_t> number_after(
        std::string_view text, std::string_view key)
    {
        std::size_t const pos = text.find(key);
        if (pos == std::string_view::npos)
            return std::nullopt;
        char* end = nullptr;
        std::string const rest(text.substr(pos + key.size()));
        long long const value = std::strtoll(rest.c_str(), &end, 10);
        if (end == rest.c_str())
            return std::nullopt;
        return value;
    }

    std::optional<clock_message> parse_clock(
        std::string_view text, std::int64_t time)
    {
        if (!text.starts_with("accretix.clock "))
            return std::nullopt;
        auto const locality = number_after(text, "locality=");
        auto const offset = number_after(text, "offset_ns=");
        auto const round_trip = number_after(text, "round_trip_ns=");
        auto const steady = number_after(text, "steady_ns=");
        if (!locality || !offset || !round_trip || !steady)
            return std::nullopt;
        return clock_message{time, static_cast<std::uint32_t>(*locality),
            *offset, *round_trip, *steady};
    }

    // The events of one recording, with times on the common timeline, which
    // may be negative until all recordings are read
    struct recording
    {
        std::string file;
        std::uint32_t locality = 0;
        std::int64_t shift = 0;    // common time minus the recording's time
        std::vector<clock_message> clocks;
        std::vector<std::pair<std::int64_t, timeline_event>> zones;
        std::vector<std::pair<std::int64_t, message_event>> messages;
        std::vector<std::pair<std::string, plot_event>> plots;
        std::unordered_map<std::uint64_t, std::string> threads;
    };

    template <typename Event, typename Visit>
    void for_each_event(
        tracy::Vector<tracy::short_ptr<Event>> const& events, Visit&& visit)
    {
        if (events.is_magic())
        {
            for (Event const& event :
                *reinterpret_cast<tracy::Vector<Event> const*>(&events))
                visit(event);
        }
        else
        {
            for (auto const& event : events)
                visit(*event);
        }
    }

    // A zone and its children as begin and end events, nested as in the
    // recording, which the import needs for each thread
    void add_zone(tracy::Worker const& worker, tracy::ZoneEvent const& zone,
        std::uint64_t thread, recording& r)
    {
        tracy::SourceLocation const& where =
            worker.GetSourceLocation(zone.SrcLoc());
        timeline_event begin;
        begin.tid = thread;
        begin.name = worker.GetZoneName(zone);
        if (worker.HasZoneExtra(zone))
        {
            tracy::ZoneExtra const& extra = worker.GetZoneExtra(zone);
            if (extra.text.Active())
                begin.text = worker.GetString(extra.text);
        }
        begin.locFile = worker.GetString(where.file);
        begin.locLine = where.line;
        begin.isEnd = false;
        r.zones.emplace_back(zone.Start(), begin);

        if (zone.HasChildren())
        {
            for_each_event(worker.GetZoneChildren(zone.Child()),
                [&](tracy::ZoneEvent const& child) {
                    add_zone(worker, child, thread, r);
                });
        }

        timeline_event end = begin;
        end.isEnd = true;
        end.text.clear();
        r.zones.emplace_back(worker.GetZoneEnd(zone), end);
    }

    void add_gpu_zone(tracy::Worker const& worker, tracy::GpuEvent const& zone,
        std::uint64_t thread, recording& r)
    {
        if (zone.GpuStart() < 0)
            return;    // never arrived
        timeline_event begin;
        begin.tid = thread;
        begin.name = worker.GetZoneName(zone);
        begin.locFile = "device";
        begin.locLine = 0;
        begin.isEnd = false;
        r.zones.emplace_back(zone.GpuStart(), begin);

        if (zone.Child() >= 0)
        {
            for_each_event(worker.GetGpuChildren(zone.Child()),
                [&](tracy::GpuEvent const& child) {
                    add_gpu_zone(worker, child, thread, r);
                });
        }

        timeline_event end = begin;
        end.isEnd = true;
        r.zones.emplace_back(worker.GetZoneEnd(zone), end);
    }

    // Threads of each recording get the number of the recording in their
    // upper half, so that those of different processes stay apart
    std::uint64_t thread_of(std::size_t index, std::uint64_t thread)
    {
        return (static_cast<std::uint64_t>(index + 1) << 40) |
            (thread & 0xFFFFFFFFFFull);
    }

    std::optional<recording> read(std::string const& file, std::size_t index)
    {
        std::unique_ptr<tracy::FileRead> input(
            tracy::FileRead::Open(file.c_str()));
        if (!input)
        {
            std::fprintf(stderr, "can't open %s\n", file.c_str());
            return std::nullopt;
        }
        tracy::Worker worker(*input, tracy::EventType::All, false, false);

        recording r;
        r.file = file;

        for (auto const& message : worker.GetMessages())
        {
            std::string const text = worker.GetString(message->ref);
            if (auto clock = parse_clock(text, message->time))
                r.clocks.push_back(*clock);
        }
        if (r.clocks.empty())
        {
            std::fprintf(stderr,
                "%s has no accretix.clock message, was the recorder connected "
                "when the locality started?\n",
                file.c_str());
            return std::nullopt;
        }
        clock_message const& first = r.clocks.front();
        r.locality = first.locality;
        r.shift = first.steady_ns + first.offset_ns - first.time;

        std::string const prefix = "L" + std::to_string(r.locality) + "/";
        for (tracy::ThreadData const* data : worker.GetThreadData())
        {
            std::uint64_t const thread = thread_of(index, data->id);
            char const* name = worker.GetThreadName(data->id);
            r.threads[thread] = prefix +
                (name && *name ? std::string(name) : std::to_string(data->id));
            for_each_event(data->timeline, [&](tracy::ZoneEvent const& zone) {
                add_zone(worker, zone, thread, r);
            });
        }

        // The zones of a device on a thread of their own, after all others
        std::uint64_t device = 0xFF00000000ull;
        for (tracy::GpuCtxData const* context : worker.GetGpuData())
        {
            std::string const name = context->name.Active() ?
                worker.GetString(context->name) :
                std::string("device");
            for (auto const& [ignored, data] : context->threadData)
            {
                std::uint64_t const thread = thread_of(index, device++);
                r.threads[thread] = prefix + "device: " + name;
                for_each_event(data.timeline, [&](tracy::GpuEvent const& zone) {
                    add_gpu_zone(worker, zone, thread, r);
                });
            }
        }

        for (auto const& message : worker.GetMessages())
        {
            std::uint64_t const thread =
                thread_of(index, worker.DecompressThread(message->thread));
            if (!r.threads.contains(thread))
                r.threads[thread] = prefix + "messages";
            r.messages.emplace_back(message->time,
                message_event{thread, 0, worker.GetString(message->ref)});
        }

        for (tracy::PlotData const* plot : worker.GetPlots())
        {
            plot_event p;
            // Tracy's own plot of the CPU usage has no name in the recording
            p.name = prefix +
                (plot->type == tracy::PlotType::SysTime ?
                        "CPU usage" :
                        worker.GetString(plot->name));
            p.format = plot->format;
            for (auto const& point : plot->data)
                p.data.emplace_back(point.time.Val() + r.shift, point.val);
            r.plots.emplace_back(p.name, std::move(p));
        }

        for (auto& [time, event] : r.zones)
            time += r.shift;
        for (auto& [time, event] : r.messages)
            time += r.shift;

        std::printf("%s: locality %u, offset %lld ns, round trip %lld ns, %zu "
                    "zone events, %zu messages\n",
            file.c_str(), r.locality, static_cast<long long>(first.offset_ns),
            static_cast<long long>(first.round_trip_ns), r.zones.size(),
            r.messages.size());

        // A second message, at the end of a shutdown, tells how far Tracy's
        // clock has drifted from the steady clock meanwhile
        if (r.clocks.size() > 1)
        {
            clock_message const& last = r.clocks.back();
            std::printf("  drift of Tracy's clock against the steady clock: "
                        "%lld ns over %.3f s\n",
                static_cast<long long>((last.time - first.time) -
                    (last.steady_ns - first.steady_ns)),
                static_cast<double>(last.steady_ns - first.steady_ns) * 1e-9);
        }
        return r;
    }

    // Ends the process if Tracy's reader makes no progress for a while
    void watch_reader()
    {
        // Far more than any step takes: Tracy reads 100 MB within seconds
        constexpr int at_most = 20;    // seconds
        tracy::LoadProgress const& now = tracy::Worker::GetLoadProgress();
        std::pair<std::uint64_t, std::uint64_t> last;
        bool loading = false;
        for (int still = 0; still != at_most; ++still)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            // the total is 0 before and after loading
            if (now.total.load() != 0)
                loading = true;
            else if (loading)
                return;
            std::pair<std::uint64_t, std::uint64_t> const next(
                now.progress.load(), now.subProgress.load());
            if (next != last)
                still = 0;
            last = next;
        }
        std::_Exit(2);
    }

    // Whether Tracy can read the recording. If a locality is killed while it
    // sends a call stack, Tracy saves a count that is one too high, and its
    // reader then waits forever for data that isn't there, or crashes. So does
    // a file that is cut off. Neither can be stopped from within the process,
    // so another one tries first.
    bool readable(std::string const& file, std::size_t index)
    {
        std::fflush(nullptr);
        pid_t const child = ::fork();
        if (child < 0)
        {
            std::perror("fork");
            return false;
        }
        if (child == 0)
        {
            rlimit const no_core{0, 0};
            ::setrlimit(RLIMIT_CORE, &no_core);
            // the process that merges tells the same
            if (!std::freopen("/dev/null", "w", stdout) ||
                !std::freopen("/dev/null", "w", stderr))
                std::_Exit(1);
            std::thread(watch_reader).detach();
            try
            {
                read(file, index);
            }
            catch (std::exception const&)
            {
                std::_Exit(1);
            }
            std::_Exit(0);
        }

        int status = 0;
        while (::waitpid(child, &status, 0) < 0)
        {
            if (errno != EINTR)
            {
                std::perror("waitpid");
                return false;
            }
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            return true;

        char const* why = "Tracy doesn't accept it";
        if (WIFSIGNALED(status))
            why = "Tracy's reader crashes on it";
        else if (WEXITSTATUS(status) == 2)
            why = "Tracy's reader hangs on it";
        std::fprintf(stderr, "can't read %s: %s\n", file.c_str(), why);
        return false;
    }

    // A field of a parcel message of HPX's Tracy backend, up to the next space
    std::string field(std::string_view text, std::string_view key)
    {
        std::size_t pos = text.find(key);
        if (pos == std::string_view::npos)
            return {};
        pos += key.size();
        std::size_t const end = text.find(' ', pos);
        return std::string(text.substr(pos,
            end == std::string_view::npos ? std::string_view::npos :
                                            end - pos));
    }

    std::uint64_t hex(std::string const& text)
    {
        return std::strtoull(text.c_str(), nullptr, 16);
    }

    void report(char const* what, std::vector<std::int64_t> values)
    {
        if (values.empty())
        {
            std::printf("  %s: none\n", what);
            return;
        }
        std::sort(values.begin(), values.end());
        auto const negative = std::count_if(
            values.begin(), values.end(), [](std::int64_t v) { return v < 0; });
        std::printf("  %s: %zu, min %lld ns, median %lld ns, max %lld ns, "
                    "%lld negative\n",
            what, values.size(), static_cast<long long>(values.front()),
            static_cast<long long>(values[values.size() / 2]),
            static_cast<long long>(values.back()),
            static_cast<long long>(negative));
    }

    // "Task Created: <task> - <name>" and "Task Executing (W<n>): <task> -
    // <name>" give the task and the name
    std::pair<std::uint64_t, std::string> task_and_name(std::string_view text)
    {
        std::size_t const colon = text.find(": ");
        if (colon == std::string_view::npos)
            return {};
        std::string_view const rest = text.substr(colon + 2);
        std::size_t const dash = rest.find(" - ");
        return {hex(std::string(rest.substr(0, dash))),
            dash == std::string_view::npos ?
                std::string() :
                std::string(rest.substr(dash + 3))};
    }

    void check_parcels(
        std::vector<recording> const& recordings, std::int64_t const base)
    {
        struct event
        {
            std::int64_t time;
            std::uint32_t locality;
        };
        struct created_event : event
        {
            std::string action;
        };
        std::map<std::string, created_event> created;
        std::map<std::string, event> sent, received, started;

        for (recording const& r : recordings)
        {
            for (auto const& [time, message] : r.messages)
            {
                std::string_view const text = message.message;
                if (text.starts_with("Parcel Created: "))
                {
                    // the name of the action is last, and may have spaces
                    std::size_t const action = text.find(" action=");
                    created.try_emplace(field(text, "id="),
                        created_event{{time, r.locality},
                            action == std::string_view::npos ?
                                std::string() :
                                std::string(text.substr(action + 8))});
                }
                else if (text.starts_with("Parcel Send: "))
                {
                    sent.try_emplace(
                        field(text, "id="), event{time, r.locality});
                }
                else if (text.starts_with("Parcel Recv: "))
                {
                    received.try_emplace(
                        field(text, "id="), event{time, r.locality});
                }
            }
        }

        // The task of a received parcel's action is created soon after
        // "Parcel Recv", with the action's name, but often on another thread
        // of the recording: each received parcel waits for the next such task,
        // for at most a millisecond. That's a guess, a local call of the same
        // action can take its place. Task addresses are used again, so its
        // start is the first "Task Executing" after that. An action that runs
        // directly has no task.
        constexpr std::int64_t at_most = 1'000'000;
        for (recording const& r : recordings)
        {
            std::unordered_map<std::string,
                std::deque<std::pair<std::int64_t, std::string>>>
                scheduled;
            std::unordered_map<std::uint64_t, std::string> waiting;
            for (auto const& [time, message] : r.messages)
            {
                std::string_view const text = message.message;
                if (text.starts_with("Parcel Recv: "))
                {
                    std::string id = field(text, "id=");
                    auto const parcel = created.find(id);
                    if (parcel != created.end())
                    {
                        scheduled[parcel->second.action].emplace_back(
                            time, std::move(id));
                    }
                }
                else if (text.starts_with("Task Created: "))
                {
                    auto const [task, name] = task_and_name(text);
                    auto const it = scheduled.find(name);
                    if (it == scheduled.end())
                        continue;
                    auto& queue = it->second;
                    while (
                        !queue.empty() && time - queue.front().first > at_most)
                        queue.pop_front();
                    if (queue.empty())
                        continue;
                    waiting[task] = std::move(queue.front().second);
                    queue.pop_front();
                }
                else if (text.starts_with("Task Executing "))
                {
                    auto const it = waiting.find(task_and_name(text).first);
                    if (it == waiting.end())
                        continue;
                    started.try_emplace(it->second, event{time, r.locality});
                    waiting.erase(it);
                }
            }
        }

        std::vector<std::int64_t> from_created, from_sent, until_start;
        // the shortest time from creating to receiving, by the two localities
        std::map<std::pair<std::uint32_t, std::uint32_t>,
            std::pair<std::int64_t, std::size_t>>
            shortest;
        std::optional<std::string> example;
        for (auto const& [id, c] : created)
        {
            auto const r = received.find(id);
            if (r == received.end() || r->second.locality == c.locality)
                continue;
            std::int64_t const flight = r->second.time - c.time;
            from_created.push_back(flight);
            auto const key = std::make_pair(c.locality, r->second.locality);
            auto const it =
                shortest.try_emplace(key, flight, std::size_t(0)).first;
            it->second.first = (std::min) (it->second.first, flight);
            ++it->second.second;

            auto const s = sent.find(id);
            if (s != sent.end())
                from_sent.push_back(r->second.time - s->second.time);
            auto const start = started.find(id);
            if (start == started.end())
                continue;
            until_start.push_back(start->second.time - r->second.time);
            // a step of an agent, which AccretiX sends to the localities
            if (!example && c.action.find("do_step") != std::string::npos)
            {
                char line[512];
                std::snprintf(line, sizeof(line),
                    "  for instance parcel %s of %s: created on locality %u at "
                    "%.6f s, received on locality %u at %.6f s, its task "
                    "starts at %.6f s",
                    id.c_str(), c.action.c_str(), c.locality,
                    static_cast<double>(c.time - base) * 1e-9,
                    r->second.locality,
                    static_cast<double>(r->second.time - base) * 1e-9,
                    static_cast<double>(start->second.time - base) * 1e-9);
                example = line;
            }
        }
        std::printf("parcels between localities:\n");
        report("from creating to receiving", from_created);
        report("from the end of sending to receiving (HPX reports a send once "
               "it has completed)",
            from_sent);
        report("from receiving to the start of the action's task", until_start);
        for (auto const& [key, value] : shortest)
        {
            std::printf("  shortest from locality %u to %u: %lld ns, of %zu\n",
                key.first, key.second, static_cast<long long>(value.first),
                value.second);
        }
        if (example)
            std::printf("%s\n", example->c_str());
    }

    [[noreturn]] void usage()
    {
        std::fprintf(stderr,
            "usage: accretix-tracy-merge -o <merged.tracy> [--parcels] "
            "<recording.tracy>...\n");
        std::exit(2);
    }
}    // namespace

int main(int argc, char* argv[])
{
    std::string output;
    bool parcels = false;
    std::vector<std::string> inputs;
    for (int i = 1; i < argc; ++i)
    {
        std::string_view const arg = argv[i];
        if (arg == "-o" && i + 1 < argc)
            output = argv[++i];
        else if (arg == "--parcels")
            parcels = true;
        else if (arg.starts_with("-"))
            usage();
        else
            inputs.emplace_back(arg);
    }
    if (output.empty() || inputs.empty())
        usage();

    std::vector<recording> recordings;
    for (std::size_t i = 0; i != inputs.size(); ++i)
    {
        std::optional<recording> r;
        if (readable(inputs[i], i))
            r = read(inputs[i], i);
        if (r)
            recordings.push_back(std::move(*r));
        else
            std::fprintf(stderr, "%s is left out\n", inputs[i].c_str());
    }
    if (recordings.empty())
    {
        std::fprintf(stderr, "there is no recording to merge\n");
        return 1;
    }

    // The import takes times from 0 on
    std::int64_t base = (std::numeric_limits<std::int64_t>::max)();
    for (recording const& r : recordings)
    {
        for (auto const& [time, event] : r.zones)
            base = (std::min) (base, time);
        for (auto const& [time, event] : r.messages)
            base = (std::min) (base, time);
        for (auto const& [name, plot] : r.plots)
        {
            for (auto const& point : plot.data)
                base = (std::min) (base, point.first);
        }
    }

    if (parcels)
        check_parcels(recordings, base);

    std::vector<timeline_event> timeline;
    std::vector<message_event> messages;
    std::vector<plot_event> plots;
    std::unordered_map<std::uint64_t, std::string> threads;
    for (recording& r : recordings)
    {
        // each thread's events are nested already, and stay in that order
        for (auto& [time, event] : r.zones)
        {
            event.timestamp = static_cast<std::uint64_t>(time - base);
            timeline.push_back(std::move(event));
        }
        for (auto& [time, message] : r.messages)
        {
            message.timestamp = static_cast<std::uint64_t>(time - base);
            messages.push_back(std::move(message));
        }
        for (auto& [name, plot] : r.plots)
        {
            for (auto& point : plot.data)
                point.first -= base;
            plots.push_back(std::move(plot));
        }
        threads.merge(r.threads);
    }
    std::stable_sort(timeline.begin(), timeline.end(),
        [](timeline_event const& a, timeline_event const& b) {
            return a.timestamp < b.timestamp;
        });
    std::stable_sort(messages.begin(), messages.end(),
        [](message_event const& a, message_event const& b) {
            return a.timestamp < b.timestamp;
        });

    if (std::filesystem::exists(output))
        std::filesystem::remove(output);
    std::unique_ptr<tracy::FileWrite> file(tracy::FileWrite::Open(
        output.c_str(), tracy::FileCompression::Zstd, 3, 4));
    if (!file)
    {
        std::fprintf(stderr, "can't write %s\n", output.c_str());
        return 1;
    }
    tracy::Worker merged("AccretiX, all localities", "accretix", timeline,
        messages, plots, threads);
    merged.Write(*file, false);
    file->Finish();
    std::printf("%s: %zu zone events, %zu messages, %zu plots, %zu threads\n",
        output.c_str(), timeline.size(), messages.size(), plots.size(),
        threads.size());
    return 0;
}
