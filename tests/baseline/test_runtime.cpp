#include "runtime.hpp"
#include <chrono>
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
                 {Phase::Setup, Phase::Synthesis, Phase::Positivity, Phase::FiniteMass}) {
                auto guard = clock.phase(phase);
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
    require(timing["certification_seconds"].get<double>() ==
                timing["positivity_seconds"].get<double>() +
                    timing["finite_mass_seconds"].get<double>(),
            "certification sum");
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
                    auto guard = clock.phase(Phase::Positivity);
                    clock.set_stage(Stage::Positivity);
                    delay();
                    clock.event("candidate_decision",
                                {{"index", 0},
                                 {"positivity", {{"decision", "accepted"}, {"seconds", 0.01}}}});
                }
                clock.set_stage(stage);
                auto guard = clock.phase(phase);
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
        require(times["certification_seconds"].get<double>() ==
                    times["positivity_seconds"].get<double>() +
                        times["finite_mass_seconds"].get<double>(),
                "interrupted certification sum");
    }

    result = run_supervised(
        [](PhaseClock &clock) -> json {
            clock.set_stage(Stage::FiniteMass);
            auto phase = clock.phase(Phase::FiniteMass);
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
            auto phase = clock.phase(Phase::Positivity);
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
