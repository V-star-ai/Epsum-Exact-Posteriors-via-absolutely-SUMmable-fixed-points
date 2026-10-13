#include "runtime.hpp"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <signal.h>
#include <thread>
#include <tuple>
#include <unistd.h>
using namespace redip::baseline;
using nlohmann::json;

static void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
static void delay() {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
static void require_partition(const json &timing) {
    const double certification = timing["certification_seconds"].get<double>();
    const double diagnostic = timing["positivity_seconds"].get<double>() +
                              timing["finite_mass_seconds"].get<double>() +
                              timing["runtime_setup_seconds"].get<double>();
    require(certification + 1e-12 >= diagnostic, "certification includes its diagnostic intervals");
    require(timing["total_seconds"].get<double>() ==
                timing["synthesis_seconds"].get<double>() + certification,
            "continuous phase partition");
}
static json success(PhaseClock &clock) {
    clock.set_stage(Stage::Complete);
    return {{"status", "success"}, {"certificate", "1"}, {"posterior", "1"}};
}
static void begin_candidate(PhaseClock &clock) {
    clock.event("blocks_planned", {{"blocks", {{{"index", 0}, {"kind", "loop"}}}}});
    clock.event("block_started", {{"index", 0}});
    clock.event("candidate_ready", {{"index", 0},
                                    {"positivity", {{"decision", "pending"}}},
                                    {"finite_mass", {{"decision", "pending"}}},
                                    {"certification", {{"decision", "pending"}}}});
    clock.begin_certification();
}
int main() {
    const auto log = std::filesystem::temp_directory_path() /
                     ("baseline-runtime-" + std::to_string(getpid()) + ".jsonl");
    auto result = run_supervised(
        [](PhaseClock &clock) {
            for (const auto phase :
                 {Phase::Synthesis, Phase::Certification, Phase::Setup, Phase::Positivity,
                  Phase::FiniteMass}) {
                clock.enter_phase(phase);
                delay();
            }
            return success(clock);
        },
        2, 0, log.string());
    require(result["status"] == "success" && result["failure_stage"].is_null(), "success status");
    const auto &timing = result["statistics"]["timing"];
    for (const auto *name : {"synthesis_seconds", "positivity_seconds", "finite_mass_seconds",
                             "runtime_setup_seconds"})
        require(timing[name].get<double>() >= 0.009, "phase time");
    require_partition(timing);
    require(timing["certification_seconds"].get<double>() >=
                timing["positivity_seconds"].get<double>() +
                    timing["finite_mass_seconds"].get<double>() +
                    timing["runtime_setup_seconds"].get<double>() + 0.009,
            "certification includes preparation outside the diagnostic intervals");
    std::ifstream stream(log);
    std::string line;
    json last;
    while (std::getline(stream, line))
        last = json::parse(line);
    require(last["event"] == "result" && last["data"] == result, "final log consistency");
    std::filesystem::remove(log);

    for (const auto &[phase, stage, name] :
         {std::tuple{Phase::Synthesis, Stage::Solver, "synthesis"},
          std::tuple{Phase::Positivity, Stage::Positivity, "positivity"},
          std::tuple{Phase::FiniteMass, Stage::FiniteMass, "finite_mass"}}) {
        result = run_supervised(
            [=](PhaseClock &clock) -> json {
                begin_candidate(clock);
                if (phase == Phase::FiniteMass) {
                    clock.enter_phase(Phase::Positivity);
                    clock.set_stage(Stage::Positivity);
                    delay();
                    clock.event("candidate_decision",
                                {{"index", 0},
                                 {"positivity", {{"decision", "accepted"}, {"seconds", 0.01}}}});
                }
                clock.set_stage(stage);
                clock.enter_phase(phase);
                for (;;)
                    pause();
            },
            0.1);
        require(result["status"] == "timeout" && result["failure_stage"] == name,
                "interrupted phase");
        const auto &candidate = result["statistics"]["candidates"][0];
        require(candidate["certification"]["decision"] == "interrupted", "interrupted certificate");
        if (phase == Phase::FiniteMass) {
            require(candidate["positivity"]["decision"] == "accepted",
                    "completed positivity preserved");
            require(candidate["finite_mass"]["decision"] == "interrupted",
                    "interrupted finite mass");
        }
        const auto &times = result["statistics"]["timing"];
        require(times[std::string(name) + "_seconds"].get<double>() > 0.01, "partial phase time");
        require(result["statistics"]["blocks"][0]["status"] == "timeout", "partial block status");
        require_partition(times);
    }

    for (const auto &[phase, stale_stage, expected, aggregate] :
         {std::tuple{Phase::Synthesis, Stage::Positivity, "synthesis", "synthesis"},
          std::tuple{Phase::Certification, Stage::Candidate, "certification", "certification"},
          std::tuple{Phase::Setup, Stage::Solver, "setup", "certification"},
          std::tuple{Phase::Positivity, Stage::Parsing, "positivity", "certification"},
          std::tuple{Phase::FiniteMass, Stage::Solver, "finite_mass", "certification"}}) {
        result = run_supervised(
            [=](PhaseClock &clock) -> json {
                clock.set_stage(stale_stage);
                clock.enter_phase(phase);
                for (;;)
                    pause();
            },
            0.1);
        require(result["status"] == "timeout" && result["failure_stage"] == expected,
                "timeout failure stage must follow the active phase");
        require(result["statistics"]["termination"]["phase"] == aggregate,
                "timeout aggregate phase must agree with its active interval");
        require_partition(result["statistics"]["timing"]);
    }

    result = run_supervised(
        [](PhaseClock &clock) {
            delay();
            clock.enter_phase(Phase::Positivity);
            delay();
            clock.enter_phase(Phase::Synthesis);
            delay();
            clock.enter_phase(Phase::FiniteMass);
            delay();
            auto value = success(clock);
            // Result preparation remains in the last certification interval.
            delay();
            return value;
        },
        2);
    const auto &partition = result["statistics"]["timing"];
    require(partition["synthesis_seconds"].get<double>() >= 0.019, "resumed synthesis interval");
    require(partition["finite_mass_seconds"].get<double>() >= 0.019, "final certification tail");
    require(partition["total_seconds"].get<double>() ==
                partition["synthesis_seconds"].get<double>() +
                    partition["certification_seconds"].get<double>(),
            "alternating phase partition");

    SharedClockState state;
    PhaseClock frozen(state, monotonic_seconds() + 2);
    frozen.start();
    delay();
    frozen.enter_phase(Phase::Certification);
    const auto synthesized = frozen.snapshot();
    delay();
    frozen.enter_phase(Phase::Setup);
    delay();
    frozen.enter_phase(Phase::Positivity);
    delay();
    frozen.enter_phase(Phase::FiniteMass);
    delay();
    frozen.enter_phase(Phase::Certification);
    delay();
    frozen.finish();
    const auto before = frozen.snapshot();
    require(before.synthesis == synthesized.synthesis,
            "backend preparation, setup, checks, and finalization must not accrue synthesis time");
    require(before.certification() >= before.setup + before.positivity + before.finite_mass + 0.019,
            "certification must include its generic preparation and finalization intervals");
    delay();
    const auto after = frozen.snapshot();
    require(before.synthesis == after.synthesis &&
                before.certification() == after.certification(),
            "completed internal clock must exclude later transport");
    const double elapsed = static_cast<double>(state.run_finished.load() - state.run_started.load()) / 1e9;
    require(std::abs(before.synthesis + before.certification() - elapsed) < 1e-12,
            "phase intervals must cover every internal clock tick");

    SharedClockState expired_state;
    PhaseClock expired(expired_state, monotonic_seconds() + 0.005);
    expired.start();
    delay();
    expired.enter_phase(Phase::Positivity);
    const auto expired_timing = expired.snapshot();
    const auto expired_generation = expired_state.generation.load();
    require(expired_state.banks[expired_generation % 2].active.load() ==
                static_cast<int>(Phase::Synthesis) &&
                expired_timing.synthesis > 0 && expired_timing.certification() == 0,
            "a phase switch after the deadline must preserve the interrupted phase");

    result = run_supervised(
        [](PhaseClock &clock) {
            delay();
            return success(clock);
        },
        std::numeric_limits<double>::max());
    require(result["status"] == "success" &&
                result["statistics"]["timing"]["total_seconds"].get<double>() >= 0.009,
            "large finite timeout must not overflow the phase clock");

    result = run_supervised(
        [](PhaseClock &clock) -> json {
            clock.set_stage(Stage::FiniteMass);
            clock.enter_phase(Phase::FiniteMass);
            throw std::runtime_error("finite mass service error");
        },
        1);
    require(result["status"] == "unknown" && result["failure_stage"] == "finite_mass",
            "service exception");

    result = run_supervised(
        [](PhaseClock &clock) {
            auto value = success(clock);
            value["certificate"] = std::string(200000, 'X');
            return value;
        },
        2);
    require(result["certificate"].get<std::string>().size() == 200000, "large pipe frame");

    int descriptor[2];
    require(pipe(descriptor) == 0, "test pipe");
    result = run_supervised(
        [=](PhaseClock &clock) -> json {
            clock.set_stage(Stage::Positivity);
            clock.enter_phase(Phase::Positivity);
            const auto child = fork();
            if (child < 0)
                throw std::runtime_error("test child fork");
            for (;;)
                pause();
        },
        0.1);
    close(descriptor[1]);
    pollfd monitor{descriptor[0], POLLIN | POLLHUP, 0};
    require(poll(&monitor, 1, 1000) > 0, "descendant pipe closed on timeout");
    char byte;
    require(read(descriptor[0], &byte, 1) == 0, "no surviving worker descendant");
    close(descriptor[0]);
    require(result["failure_stage"] == "positivity", "descendant timeout stage");
    std::cout << "Baseline runtime checks passed.\n";
}
