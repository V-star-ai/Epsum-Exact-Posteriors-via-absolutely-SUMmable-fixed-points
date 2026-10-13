#pragma once
// Global monotonic deadlines and mutually exclusive production phase totals.
#include <atomic>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace redip::driver {
static_assert(std::atomic<double>::is_always_lock_free &&
                  std::atomic<long long>::is_always_lock_free &&
                  std::atomic<unsigned long long>::is_always_lock_free,
              "The shared process clock requires lock-free native atomics.");
double monotonic_seconds();
struct DeadlineExceeded : std::runtime_error {
    DeadlineExceeded() : std::runtime_error("The global deadline elapsed.") {}
};
enum class Phase : int { None = 0, Synthesis = 1, Certification = 2 };
enum class Stage : int {
    None,
    Parsing,
    Template,
    Transformation,
    Constraints,
    Solver,
    Candidate,
    Certification,
    Blocking,
    Exit,
    Complete
};
const char *stage_name(Stage);
struct ClockBank {
    std::atomic<int> active{0};
    std::atomic<long long> started{0}, synthesis{0}, certification{0};
};
struct SharedClockState {
    std::atomic<unsigned long long> generation{0};
    ClockBank banks[2];
    std::atomic<long long> begun{0}, finished{0};
    std::atomic<int> stage{0}, certification_method{0};
    std::atomic<double> statistics_seconds{0}, certification_started{0};
    std::atomic<unsigned long long> search{std::numeric_limits<unsigned long long>::max()};
    std::atomic<unsigned long long> requests_started{0}, requests_completed{0};
    std::atomic<unsigned long long> smt_started{0}, smt_completed{0};
};
class PhaseClock {
    SharedClockState *state_;
    double deadline_;
    long long deadline_tick_;
    std::function<void(const nlohmann::json &)> observer_;

  public:
    PhaseClock(SharedClockState &state, double deadline);
    void begin_run();
    void finish_run();
    void enter_phase(Phase phase);
    double deadline() const {
        return deadline_;
    }
    void check_deadline() const;
    std::pair<double, double> snapshot(double now = 0) const;
    void set_stage(Stage stage) {
        state_->stage.store(static_cast<int>(stage));
    }
    void set_certification_stage(int method) {
        state_->certification_method.store(method);
    }
    void begin_certification() {
        state_->certification_started.store(monotonic_seconds());
    }
    void end_certification() {
        state_->certification_started.store(0);
    }
    void set_observer(std::function<void(const nlohmann::json &)> observer) {
        observer_ = std::move(observer);
    }
    void event(const std::string &name, nlohmann::json data);
    void begin_search(size_t index) {
        state_->requests_started.store(0);
        state_->requests_completed.store(0);
        state_->smt_started.store(0);
        state_->smt_completed.store(0);
        state_->search.store(index);
    }
    void begin_candidate_request() {
        state_->requests_started.fetch_add(1);
    }
    void end_candidate_request() {
        state_->requests_completed.fetch_add(1);
    }
    void set_smt_checks(size_t started, size_t completed) {
        state_->smt_started.store(started);
        state_->smt_completed.store(completed);
    }
    nlohmann::json search_progress() const;
    void add_statistics_seconds(double seconds) {
        state_->statistics_seconds.fetch_add(seconds);
    }
};
// The parent retains completed boundary records even if a native call is killed.
nlohmann::json run_supervised(const std::function<nlohmann::json(PhaseClock &)> &worker,
                              double timeout = 60.0, size_t memory_limit_bytes = 0,
                              const std::string &log_file = {});
} // namespace redip::driver
