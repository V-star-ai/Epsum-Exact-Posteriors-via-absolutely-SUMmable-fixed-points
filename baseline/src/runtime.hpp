#pragma once
// Global monotonic deadline and mutually exclusive baseline phase totals.
#include <atomic>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace redip::baseline {
static_assert(std::atomic<double>::is_always_lock_free &&
                  std::atomic<unsigned long long>::is_always_lock_free &&
                  std::atomic<long long>::is_always_lock_free,
              "The shared process clock requires lock-free native atomics.");
double monotonic_seconds();
struct DeadlineExceeded : std::runtime_error {
    DeadlineExceeded() : std::runtime_error("The global deadline elapsed.") {}
};
enum class Phase : int { None, Synthesis, Certification, Positivity, FiniteMass, Setup };
enum class Stage : int {
    None,
    Parsing,
    Template,
    Transformation,
    Constraints,
    Solver,
    Candidate,
    Positivity,
    FiniteMass,
    Exit,
    Setup,
    Complete
};
const char *stage_name(Stage);
struct Timings {
    double synthesis = 0, positivity = 0, finite_mass = 0, setup = 0;
    // Setup and the two checks are diagnostic subsets of certification.
    double certification_total = 0;
    double certification() const {
        return certification_total;
    }
};
struct ClockBank {
    std::atomic<int> active{0};
    std::atomic<long long> started{0}, synthesis{0}, certification{0}, positivity{0}, finite_mass{0},
        setup{0};
};
struct SharedClockState {
    std::atomic<unsigned long long> generation{0};
    ClockBank banks[2];
    std::atomic<int> stage{0};
    std::atomic<double> statistics_seconds{0}, certification_started{0};
    std::atomic<long long> run_started{0}, run_finished{0};
    std::atomic<unsigned long long> search{std::numeric_limits<unsigned long long>::max()};
    std::atomic<unsigned long long> requests_started{0}, requests_completed{0};
    std::atomic<unsigned long long> smt_started{0}, smt_completed{0};
};
class PhaseClock {
    SharedClockState *state_;
    double deadline_;
    long long deadline_ticks_;
    std::function<void(const nlohmann::json &)> observer_;
    void switch_phase(Phase phase);

  public:
    PhaseClock(SharedClockState &state, double deadline);
    void start();
    void finish();
    void enter_phase(Phase phase) {
        switch_phase(phase);
    }
    double finished_at() const {
        return static_cast<double>(state_->run_finished.load()) / 1e9;
    }
    double deadline() const {
        return deadline_;
    }
    void check_deadline() const;
    Timings snapshot(double now = 0) const;
    void set_stage(Stage stage) {
        state_->stage.store(static_cast<int>(stage));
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
// Worker descendants share its process group and resource limits.
nlohmann::json run_supervised(const std::function<nlohmann::json(PhaseClock &)> &worker,
                              double timeout = 60.0, size_t memory_limit_bytes = 0,
                              const std::string &log_file = {});
} // namespace redip::baseline
