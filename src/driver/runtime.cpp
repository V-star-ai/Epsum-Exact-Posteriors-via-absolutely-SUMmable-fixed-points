// POSIX process supervision preserves interrupted-phase time and explicit errors.
#include "driver/runtime.hpp"
#include "algebra/algebra.hpp"
#include "certification/polydisc.hpp"
#include "statistics/record.hpp"
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

namespace redip::driver {
static long long monotonic_ticks() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}
double monotonic_seconds() {
    return static_cast<double>(monotonic_ticks()) / 1e9;
}
PhaseClock::PhaseClock(SharedClockState &state, double deadline)
    : state_(&state), deadline_(deadline) {
    const long double ticks = static_cast<long double>(deadline) * 1e9L;
    deadline_tick_ = ticks >= std::numeric_limits<long long>::max()
                         ? std::numeric_limits<long long>::max()
                         : static_cast<long long>(ticks);
}
void PhaseClock::begin_run() {
    const auto now = monotonic_ticks();
    auto &bank = state_->banks[0];
    bank.started.store(now);
    bank.synthesis.store(0);
    bank.certification.store(0);
    bank.active.store(static_cast<int>(Phase::Synthesis));
    state_->generation.store(0);
    state_->finished.store(0);
    state_->begun.store(now);
}
void PhaseClock::finish_run() {
    state_->finished.store(monotonic_ticks());
}
void PhaseClock::enter_phase(Phase phase) {
    if (phase == Phase::None)
        throw std::invalid_argument("An inference interval must belong to a phase.");
    const auto now = monotonic_ticks();
    // Preserve the phase that was active when the deadline expired.
    if (now >= deadline_tick_)
        return;
    const auto generation = state_->generation.load();
    auto &previous = state_->banks[generation % 2];
    auto &next = state_->banks[(generation + 1) % 2];
    const auto old_phase = static_cast<Phase>(previous.active.load());
    const auto elapsed = std::max(0LL, now - previous.started.load());
    next.synthesis.store(previous.synthesis.load() + (old_phase == Phase::Synthesis ? elapsed : 0));
    next.certification.store(previous.certification.load() +
                             (old_phase == Phase::Certification ? elapsed : 0));
    next.started.store(now);
    next.active.store(static_cast<int>(phase));
    // Publish a complete bank atomically; interruption during updates is harmless.
    state_->generation.store(generation + 1);
}
void PhaseClock::check_deadline() const {
    if (monotonic_seconds() >= deadline_)
        throw DeadlineExceeded();
}
std::pair<double, double> PhaseClock::snapshot(double now) const {
    if (state_->begun.load() == 0)
        return {0, 0};
    auto end = std::min(now == 0 ? monotonic_ticks() : static_cast<long long>(now * 1e9),
                        deadline_tick_);
    const auto finished = state_->finished.load();
    if (finished > 0)
        end = std::min(end, finished);
    long long syn, cert, started;
    int phase;
    for (;;) {
        const auto before = state_->generation.load();
        const auto &bank = state_->banks[before % 2];
        syn = bank.synthesis.load();
        cert = bank.certification.load();
        phase = bank.active.load();
        started = bank.started.load();
        if (before == state_->generation.load())
            break;
    }
    const auto elapsed = std::max(0LL, end - started);
    if (phase == static_cast<int>(Phase::Synthesis))
        syn += elapsed;
    if (phase == static_cast<int>(Phase::Certification))
        cert += elapsed;
    return {static_cast<double>(syn) / 1e9, static_cast<double>(cert) / 1e9};
}
const char *stage_name(Stage stage) {
    switch (stage) {
    case Stage::None:
        return "none";
    case Stage::Parsing:
        return "parsing";
    case Stage::Template:
        return "template";
    case Stage::Transformation:
        return "symbolic_transformation";
    case Stage::Constraints:
        return "constraint_generation";
    case Stage::Solver:
        return "candidate_solver";
    case Stage::Candidate:
        return "candidate_record";
    case Stage::Certification:
        return "certification";
    case Stage::Blocking:
        return "blocking";
    case Stage::Exit:
        return "exit_measure";
    case Stage::Complete:
        return "complete";
    }
    return "none";
}
void PhaseClock::event(const std::string &name, nlohmann::json data) {
    if (!observer_)
        return;
    const double started = monotonic_seconds();
    const auto [synthesis, certification] = snapshot();
    observer_({{"event", name},
               {"elapsed_seconds", started - static_cast<double>(state_->begun.load()) / 1e9},
               {"timing", {{"synthesis_seconds", synthesis},
                           {"certification_seconds", certification}}},
               {"data", std::move(data)}});
    add_statistics_seconds(monotonic_seconds() - started);
}
nlohmann::json PhaseClock::search_progress() const {
    return {
        {"search", state_->search.load()},
        {"candidate_requests",
         {{"started", state_->requests_started.load()},
          {"completed", state_->requests_completed.load()}}},
        {"smt_checks",
         {{"started", state_->smt_started.load()}, {"completed", state_->smt_completed.load()}}}};
}
static nlohmann::json result(const char *status, const char *reason,
                             const std::string &detail = {}) {
    nlohmann::json payload{{"status", status}, {"certificate", nullptr}, {"posterior", nullptr}};
    payload["termination"] = {{"reason", reason}};
    if (!detail.empty())
        payload["termination"]["detail"] = detail;
    return payload;
}
// Linux reports resident pages without scanning the worker's address space.
static std::optional<size_t> resident_bytes(pid_t worker) {
    std::ifstream status("/proc/" + std::to_string(worker) + "/statm");
    size_t virtual_pages = 0, resident_pages = 0;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (!(status >> virtual_pages >> resident_pages) || page_size <= 0)
        return std::nullopt;
    const auto page = static_cast<size_t>(page_size);
    if (resident_pages > std::numeric_limits<size_t>::max() / page)
        return std::numeric_limits<size_t>::max();
    return resident_pages * page;
}
static void write_frame(int descriptor, const nlohmann::json &frame) {
    const std::string encoded = frame.dump() + '\n';
    size_t offset = 0;
    while (offset < encoded.size()) {
        const ssize_t count = write(descriptor, encoded.data() + offset, encoded.size() - offset);
        if (count > 0)
            offset += static_cast<size_t>(count);
        else if (count < 0 && errno == EINTR)
            continue;
        else
            throw std::runtime_error("Cannot send an inference statistics record.");
    }
}
nlohmann::json run_supervised(const std::function<nlohmann::json(PhaseClock &)> &worker,
                              double timeout, size_t memory_limit_bytes,
                              const std::string &log_file) {
    using nlohmann::json;
    if (!std::isfinite(timeout) || timeout <= 0)
        throw std::invalid_argument("The timeout must be a positive finite number of seconds.");
    const double started = monotonic_seconds(), deadline = started + timeout;
    std::ofstream log;
    if (!log_file.empty()) {
        log.open(log_file, std::ios::out | std::ios::trunc);
        if (!log)
            throw std::invalid_argument("Cannot open statistics log: " + log_file);
    }
    void *allocation = mmap(nullptr, sizeof(SharedClockState), PROT_READ | PROT_WRITE,
                            MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (allocation == MAP_FAILED)
        throw std::runtime_error("Cannot allocate the shared phase clock.");
    auto *state = new (allocation) SharedClockState;
    PhaseClock clock(*state, deadline);
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        munmap(allocation, sizeof(*state));
        throw std::runtime_error("Cannot create the statistics pipe.");
    }
    int flags;
    do {
        flags = fcntl(pipefd[0], F_GETFL);
    } while (flags < 0 && errno == EINTR);
    int configured = -1;
    if (flags >= 0) {
        do {
            configured = fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
        } while (configured < 0 && errno == EINTR);
    }
    if (flags < 0 || configured < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        state->~SharedClockState();
        munmap(allocation, sizeof(*state));
        throw std::runtime_error("Cannot configure the nonblocking statistics pipe.");
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        munmap(allocation, sizeof(*state));
        throw std::runtime_error("Cannot start the inference worker.");
    }
    if (pid == 0) {
        close(pipefd[0]);
        clock.set_observer([&](const json &event) { write_frame(pipefd[1], event); });
        json payload;
        clock.begin_run();
        try {
            payload = worker(clock);
        } catch (const DeadlineExceeded &) {
            payload = result("timeout", "deadline");
        } catch (const CapacityError &error) {
            payload = result("unknown", "capacity", error.what());
        } catch (const std::bad_alloc &) {
            payload = result("unknown", "capacity", "Native allocation failed.");
        } catch (const std::invalid_argument &error) {
            payload = {{"error_type", "invalid_argument"}, {"error", error.what()}};
        } catch (const std::exception &error) {
            payload = {{"error_type", "internal"}, {"error", error.what()}};
        }
        // Freeze the complete algorithmic interval before result transport.
        clock.finish_run();
        try {
            write_frame(pipefd[1], {{"event", "worker_result"}, {"data", payload}});
        } catch (...) {
            close(pipefd[1]);
            _exit(1);
        }
        close(pipefd[1]);
        _exit(0);
    }
    close(pipefd[1]);
    statistics::Record records;
    std::string pending;
    size_t scanned = 0;
    json payload;
    double parent_statistics = 0, logging_seconds = 0, worker_stopped_at = 0;
    std::optional<size_t> peak_rss;
    int status = 0;
    bool reaped = false;
    auto cleanup = [&] {
        close(pipefd[0]);
        state->~SharedClockState();
        munmap(allocation, sizeof(*state));
    };
    auto stop = [&] {
        if (!reaped) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            reaped = true;
            worker_stopped_at = monotonic_seconds();
        }
    };
    auto persist = [&](const json &event) {
        if (!log.is_open())
            return;
        const double begin = monotonic_seconds();
        log << event.dump() << '\n';
        log.flush();
        logging_seconds += monotonic_seconds() - begin;
        if (!log)
            throw std::runtime_error("Cannot write statistics log: " + log_file);
    };
    auto drain = [&] {
        const double begin = monotonic_seconds();
        const double previous_logging = logging_seconds;
        char buffer[16384];
        size_t chunks = 0;
        for (;;) {
            if (!reaped && (chunks++ >= 4 ||
                            (state->finished.load() == 0 && monotonic_seconds() >= deadline)))
                break;
            const ssize_t count = read(pipefd[0], buffer, sizeof(buffer));
            if (count > 0)
                pending.append(buffer, static_cast<size_t>(count));
            else if (count < 0 && errno == EINTR)
                continue;
            else if (count == 0 || (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
                break;
            else
                throw std::runtime_error("Cannot read inference statistics.");
            size_t consumed = 0;
            for (;;) {
                const size_t newline = pending.find('\n', std::max(consumed, scanned));
                if (newline == std::string::npos) {
                    scanned = pending.size();
                    break;
                }
                auto frame = json::parse(pending.begin() + static_cast<ptrdiff_t>(consumed),
                                         pending.begin() + static_cast<ptrdiff_t>(newline));
                consumed = newline + 1;
                if (frame.at("event") == "worker_result")
                    payload = std::move(frame["data"]);
                else {
                    records.apply(frame);
                    persist(frame);
                }
            }
            pending.erase(0, consumed);
            scanned -= consumed;
        }
        parent_statistics += monotonic_seconds() - begin - (logging_seconds - previous_logging);
    };
    try {
        for (;;) {
            drain();
            const pid_t waited = waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                reaped = true;
                worker_stopped_at = monotonic_seconds();
                drain();
                const auto finished = state->finished.load();
                if ((finished == 0 || finished >
                         static_cast<long double>(deadline) * 1e9L) &&
                    monotonic_seconds() >= deadline)
                    payload = result("timeout", "deadline");
                else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                    throw std::runtime_error("The inference worker terminated abnormally.");
                break;
            }
            if (waited < 0 && errno != EINTR)
                throw std::runtime_error("Cannot reap the inference worker.");
            const auto finished = state->finished.load();
            const double remaining = finished > 0 &&
                                             finished <= static_cast<long double>(deadline) * 1e9L
                                         ? 0.01 : deadline - monotonic_seconds();
            if (remaining <= 0) {
                const auto completed = state->finished.load();
                if (completed > 0 && completed <= static_cast<long double>(deadline) * 1e9L)
                    continue;
                stop();
                drain();
                payload = result("timeout", "deadline");
                break;
            }
            if (memory_limit_bytes) {
                const auto rss = resident_bytes(pid);
                if (rss) {
                    peak_rss = std::max(peak_rss.value_or(0), *rss);
                    if (*rss > memory_limit_bytes) {
                        stop();
                        drain();
                        payload =
                            result("unknown", "memory_limit",
                                   "The inference worker exceeded its resident-memory budget.");
                        break;
                    }
                }
            }
            pollfd descriptor{pipefd[0], POLLIN, 0};
            const int polled =
                poll(&descriptor, 1,
                     static_cast<int>(std::max(1.0, std::ceil(std::min(remaining, 0.01) * 1000))));
            if (polled < 0 && errno != EINTR)
                throw std::runtime_error("Cannot monitor the inference statistics pipe.");
            if (polled > 0 && (descriptor.revents & (POLLERR | POLLNVAL)))
                throw std::runtime_error("The inference statistics pipe failed.");
        }
        if (payload.is_null())
            throw std::runtime_error("The inference worker returned no result.");
        if (payload.contains("error_type")) {
            persist({{"event", "error"},
                     {"elapsed_seconds", monotonic_seconds() - started},
                     {"data", payload}});
            if (payload["error_type"] == "invalid_argument")
                throw std::invalid_argument(payload.at("error").get<std::string>());
            throw std::runtime_error(payload.at("error").get<std::string>());
        }
        auto &stats = records.value();
        const auto generation = state->generation.load();
        const int phase = state->banks[generation % 2].active.load();
        const auto stage = static_cast<Stage>(state->stage.load());
        const auto method = static_cast<certification::Method>(state->certification_method.load());
        json termination = payload.value(
            "termination", json{{"reason", payload.at("status") == "success"    ? "completed"
                                           : payload.at("status") == "notfound" ? "template_unsat"
                                                                                : "inconclusive"}});
        payload.erase("termination");
        termination["phase"] = phase == static_cast<int>(Phase::Synthesis) ? "synthesis"
                               : phase == static_cast<int>(Phase::Certification)
                                   ? "certification" : "none";
        termination["stage"] = stage_name(stage);
        if (stage == Stage::Certification) {
            termination["method"] = certification::method_name(method);
        }
        const auto search_id = state->search.load();
        if (search_id < stats["searches"].size()) {
            auto &search = stats["searches"][static_cast<size_t>(search_id)];
            // A completed boundary owns its final counters. During the next search's
            // initialization the shared counters may already be resetting.
            if (!search.contains("status")) {
                search.update(clock.search_progress());
                search["completed"] = false;
                search["status"] = "interrupted";
            }
        }
        records.interrupt(stage_name(stage), certification::method_name(method));
        const double certification_started = state->certification_started.load();
        if (certification_started > 0 && !stats["candidates"].empty()) {
            double certification_stopped = std::min(worker_stopped_at, deadline);
            const auto finished = state->finished.load();
            if (finished > 0)
                certification_stopped =
                    std::min(certification_stopped, static_cast<double>(finished) / 1e9);
            auto &candidate = stats["candidates"].back()["certification"];
            if (candidate["decision"] == "interrupted")
                candidate["seconds"] = std::max(0.0, certification_stopped - certification_started);
        }
        const auto [syn, cert] = clock.snapshot(worker_stopped_at);
        records.interrupt_block(payload.at("status").get<std::string>(), syn, cert);
        stats["timing"] = {
            {"total_seconds", syn + cert},
            {"synthesis_seconds", syn},
            {"certification_seconds", cert},
            {"statistics_seconds", state->statistics_seconds.load() + parent_statistics},
            {"logging_seconds", logging_seconds}};
        stats["termination"] = std::move(termination);
        stats["timeout_seconds"] = timeout;
        stats["resident_memory_limit_mib"] = memory_limit_bytes / (1024 * 1024);
        stats["sampled_peak_rss_mib"] =
            peak_rss ? json(double(*peak_rss) / (1024 * 1024)) : json(nullptr);
        payload["schema_version"] = 2;
        payload["statistics"] = std::move(stats);
        persist({{"event", "result"},
                 {"elapsed_seconds", monotonic_seconds() - started},
                 {"data", payload}});
        if (log.is_open()) {
            log.close();
            if (!log)
                throw std::runtime_error("Cannot close statistics log: " + log_file);
        }
        cleanup();
        return payload;
    } catch (...) {
        stop();
        cleanup();
        throw;
    }
}
} // namespace redip::driver
