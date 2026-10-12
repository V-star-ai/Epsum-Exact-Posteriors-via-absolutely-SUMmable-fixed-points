// POSIX process supervision preserves interrupted-phase time and explicit errors.
#include "runtime.hpp"
#include "algebra/algebra.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <optional>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace redip::baseline {
double monotonic_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
void PhaseClock::switch_phase(Phase phase) {
    const double now = std::min(monotonic_seconds(), deadline_);
    const auto generation = state_->generation.load();
    auto &previous = state_->banks[generation % 2];
    auto &next = state_->banks[(generation + 1) % 2];
    const auto old_phase = static_cast<Phase>(previous.active.load());
    const double elapsed = std::max(0.0, now - previous.started.load());
    next.synthesis.store(previous.synthesis.load() + (old_phase == Phase::Synthesis ? elapsed : 0));
    next.positivity.store(previous.positivity.load() +
                          (old_phase == Phase::Positivity ? elapsed : 0));
    next.finite_mass.store(previous.finite_mass.load() +
                           (old_phase == Phase::FiniteMass ? elapsed : 0));
    next.setup.store(previous.setup.load() + (old_phase == Phase::Setup ? elapsed : 0));
    next.started.store(now);
    next.active.store(static_cast<int>(phase));
    // Publish a complete bank atomically; interruption during updates is harmless.
    state_->generation.store(generation + 1);
}
PhaseClock::Guard::Guard(PhaseClock &clock, Phase phase)
    : clock_(&clock), previous_(static_cast<Phase>(
                          clock.state_->banks[clock.state_->generation.load() % 2].active.load())) {
    clock.switch_phase(phase);
}
PhaseClock::Guard::Guard(Guard &&other) noexcept
    : clock_(other.clock_), previous_(other.previous_) {
    other.clock_ = nullptr;
}
PhaseClock::Guard::~Guard() {
    if (clock_)
        clock_->switch_phase(previous_);
}
void PhaseClock::check_deadline() const {
    if (monotonic_seconds() >= deadline_)
        throw DeadlineExceeded();
}
Timings PhaseClock::snapshot(double now) const {
    now = std::min(now == 0 ? monotonic_seconds() : now, deadline_);
    Timings timing;
    double started;
    Phase active;
    for (;;) {
        const auto before = state_->generation.load();
        const auto &bank = state_->banks[before % 2];
        timing = {bank.synthesis.load(), bank.positivity.load(), bank.finite_mass.load(),
                  bank.setup.load()};
        active = static_cast<Phase>(bank.active.load());
        started = bank.started.load();
        if (before == state_->generation.load())
            break;
    }
    const double elapsed = std::max(0.0, now - started);
    switch (active) {
    case Phase::Synthesis:
        timing.synthesis += elapsed;
        break;
    case Phase::Positivity:
        timing.positivity += elapsed;
        break;
    case Phase::FiniteMass:
        timing.finite_mass += elapsed;
        break;
    case Phase::Setup:
        timing.setup += elapsed;
        break;
    case Phase::None:
        break;
    }
    return timing;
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
    case Stage::Positivity:
        return "positivity";
    case Stage::FiniteMass:
        return "finite_mass";
    case Stage::Setup:
        return "setup";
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
    auto inactive = phase(Phase::None);
    const auto timing = snapshot();
    observer_({{"event", name},
               {"elapsed_seconds", started - started_},
               {"timing",
                {{"synthesis_seconds", timing.synthesis},
                 {"positivity_seconds", timing.positivity},
                 {"finite_mass_seconds", timing.finite_mass},
                 {"certification_seconds", timing.certification()},
                 {"runtime_setup_seconds", timing.setup}}},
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
// Descendants are sampled once each; vanished processes contribute no resident pages.
static std::optional<size_t> resident_bytes(pid_t worker) {
    std::vector<pid_t> pending{worker};
    std::set<pid_t> visited;
    size_t total = 0;
    bool observed = false;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        return std::nullopt;
    while (!pending.empty()) {
        const pid_t pid = pending.back();
        pending.pop_back();
        if (!visited.insert(pid).second)
            continue;
        const std::string path = "/proc/" + std::to_string(pid);
        std::ifstream children(path + "/task/" + std::to_string(pid) + "/children");
        pid_t child;
        while (children >> child)
            pending.push_back(child);
        std::ifstream status(path + "/statm");
        size_t virtual_pages, resident_pages;
        if (!(status >> virtual_pages >> resident_pages))
            continue;
        observed = true;
        const size_t page = static_cast<size_t>(page_size);
        if (resident_pages > (std::numeric_limits<size_t>::max() - total) / page)
            return std::numeric_limits<size_t>::max();
        total += resident_pages * page;
    }
    return observed ? std::optional<size_t>(total) : std::nullopt;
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
namespace {
using Json = nlohmann::json;
std::string failure_stage(Stage stage, Phase phase) {
    if (stage == Stage::Parsing)
        return "frontend";
    if (stage == Stage::Positivity || phase == Phase::Positivity)
        return "positivity";
    if (stage == Stage::FiniteMass || phase == Phase::FiniteMass)
        return "finite_mass";
    if (stage == Stage::Setup || phase == Phase::Setup)
        return "setup";
    if (phase == Phase::Synthesis || (stage != Stage::None && stage != Stage::Complete))
        return "synthesis";
    return stage == Stage::Complete ? "none" : "setup";
}

// Completed event records are retained independently of the worker process.
class Record {
    Json value_{{"template", Json::object()},
                {"blocks", Json::array()},
                {"searches", Json::array()},
                {"candidates", Json::array()}};
    std::optional<size_t> active_block_;
    Timings block_started_;

  public:
    void apply(const Json &event) {
        const auto type = event.at("event").get<std::string>();
        const auto &data = event.at("data");
        if (type == "configuration" || type == "program")
            value_["template"].update(data);
        else if (type == "input_ready")
            value_["input"] = data;
        else if (type == "positivity_runtime")
            value_["positivity_runtime"] = data;
        else if (type == "blocks_planned") {
            value_["blocks"] = data.at("blocks");
            for (auto &block : value_["blocks"]) {
                block["status"] = "pending";
                block["synthesis_seconds"] = 0;
                block["positivity_seconds"] = 0;
                block["finite_mass_seconds"] = 0;
                block["certification_seconds"] = 0;
                block["runtime_setup_seconds"] = 0;
                block["failure_stage"] = nullptr;
                block["posterior"] = nullptr;
                block["certificate"] = nullptr;
            }
        } else if (type == "block_started") {
            active_block_ = data.at("index").get<size_t>();
            auto &block = value_["blocks"].at(*active_block_);
            block.update(data);
            block["status"] = "running";
            const auto &timing = event.at("timing");
            block_started_ = {timing.at("synthesis_seconds"), timing.at("positivity_seconds"),
                              timing.at("finite_mass_seconds"), timing.at("runtime_setup_seconds")};
        } else if (type == "block_finished") {
            value_["blocks"].at(data.at("index").get<size_t>()).update(data);
            active_block_.reset();
        } else if (type == "search_started")
            value_["searches"].push_back(data);
        else if (type == "constraints_raw")
            value_["searches"].at(data.at("search").get<size_t>())["constraints"]["raw"] =
                data.at("raw");
        else if (type == "constraints_ready")
            value_["searches"].at(data.at("search").get<size_t>())["constraints"]["preprocessed"] =
                data.at("preprocessed");
        else if (type == "search_template" || type == "search_prepared" ||
                 type == "search_finished") {
            auto &search = value_["searches"].at(data.at("search").get<size_t>());
            search.update(data);
            if (type == "search_finished")
                search["completed"] = true;
        } else if (type == "candidate_ready")
            value_["candidates"].push_back(data);
        else if (type == "candidate_decision") {
            auto &candidate = value_["candidates"].at(data.at("index").get<size_t>());
            candidate.update(data, true);
        }
    }
    void interrupt(const std::string &stage, double certification_started, double stopped) {
        for (auto &candidate : value_["candidates"]) {
            auto &certification = candidate["certification"];
            if (!certification.is_object() || certification.value("decision", "") != "pending")
                continue;
            certification["decision"] = "interrupted";
            certification["interrupted_stage"] = stage;
            certification["stages_complete"] = false;
            certification["seconds"] = certification_started > 0
                                           ? Json(std::max(0.0, stopped - certification_started))
                                           : Json(nullptr);
            if ((stage == "positivity" || stage == "finite_mass") && candidate.contains(stage)) {
                auto &active = candidate[stage];
                if (active.is_object() && active.value("decision", "") == "pending") {
                    active["decision"] = "interrupted";
                    active["seconds"] = nullptr;
                }
            }
        }
    }
    void interrupt_block(const std::string &status, const Timings &timing, const Json &failure) {
        if (!active_block_)
            return;
        auto &block = value_["blocks"].at(*active_block_);
        block["status"] = status;
        block["failure_stage"] = failure;
        block["runtime_setup_seconds"] = std::max(0.0, timing.setup - block_started_.setup);
        block["synthesis_seconds"] = std::max(0.0, timing.synthesis - block_started_.synthesis);
        block["positivity_seconds"] = std::max(0.0, timing.positivity - block_started_.positivity);
        block["finite_mass_seconds"] =
            std::max(0.0, timing.finite_mass - block_started_.finite_mass);
        block["certification_seconds"] =
            std::max(0.0, timing.certification() - block_started_.certification());
        active_block_.reset();
    }
    Json &value() {
        return value_;
    }
};
} // namespace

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
        setpgid(0, 0);
        close(pipefd[0]);
        clock.set_observer([&](const json &event) { write_frame(pipefd[1], event); });
        json payload;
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
            payload = result("unknown", "runtime_error", error.what());
        }
        try {
            write_frame(pipefd[1], {{"event", "worker_result"}, {"data", payload}});
        } catch (...) {
            close(pipefd[1]);
            _exit(1);
        }
        close(pipefd[1]);
        _exit(0);
    }
    setpgid(pid, pid);
    close(pipefd[1]);
    Record records;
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
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            reaped = true;
            worker_stopped_at = monotonic_seconds();
        }
        kill(-pid, SIGKILL);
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
            if (!reaped && (chunks++ >= 4 || monotonic_seconds() >= deadline))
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
                kill(-pid, SIGKILL);
                drain();
                if (monotonic_seconds() >= deadline)
                    payload = result("timeout", "deadline");
                else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                    payload = result("unknown", "worker_failure",
                                     "The inference worker terminated abnormally.");
                break;
            }
            if (waited < 0 && errno != EINTR)
                throw std::runtime_error("Cannot reap the inference worker.");
            const double remaining = deadline - monotonic_seconds();
            if (remaining <= 0) {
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
                        payload = result("unknown", "memory_limit",
                                         "The inference worker and descendants exceeded their "
                                         "resident-memory budget.");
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
        json termination = payload.value(
            "termination", json{{"reason", payload.at("status") == "success"    ? "completed"
                                           : payload.at("status") == "notfound" ? "template_unsat"
                                                                                : "inconclusive"}});
        payload.erase("termination");
        const std::string failed = failure_stage(stage, static_cast<Phase>(phase));
        if (payload.at("status") == "success")
            payload["failure_stage"] = nullptr;
        else if (!payload.contains("failure_stage") || payload["failure_stage"].is_null())
            payload["failure_stage"] = failed;
        termination["phase"] = failed;
        termination["stage"] = stage_name(stage);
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
        records.interrupt(stage_name(stage), state->certification_started.load(),
                          std::min(worker_stopped_at, deadline));
        const auto timing = clock.snapshot(worker_stopped_at);
        records.interrupt_block(payload.at("status").get<std::string>(), timing,
                                payload.at("failure_stage"));
        stats["timing"] = {
            {"synthesis_seconds", timing.synthesis},
            {"positivity_seconds", timing.positivity},
            {"finite_mass_seconds", timing.finite_mass},
            {"certification_seconds", timing.certification()},
            {"runtime_setup_seconds", timing.setup},
            {"wall_seconds", monotonic_seconds() - started},
            {"statistics_seconds", state->statistics_seconds.load() + parent_statistics},
            {"logging_seconds", logging_seconds}};
        stats["termination"] = std::move(termination);
        stats["failure_stage"] = payload.at("failure_stage");
        stats["timeout_seconds"] = timeout;
        stats["resident_memory_scope"] = "worker_and_descendants";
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
} // namespace redip::baseline
