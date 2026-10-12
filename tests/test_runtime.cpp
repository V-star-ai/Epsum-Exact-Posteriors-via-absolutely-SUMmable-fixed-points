// Deadline supervision must remain effective inside noncooperative native work.
#include "algebra/algebra.hpp"
#include "certification/polydisc.hpp"
#include "driver/options.hpp"
#include "driver/runtime.hpp"
#include <cassert>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <signal.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
using namespace redip::driver;
using nlohmann::json;
static json completed(PhaseClock &clock) {
    clock.set_stage(Stage::Complete);
    return {{"status", "success"}, {"certificate", "1"}, {"posterior", "1"}};
}
static std::pair<int, std::string> cli_call(const std::vector<std::string> &arguments) {
    int pipefd[2];
    assert(pipe(pipefd) == 0);
    const auto pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        const int sink = open("/dev/null", O_WRONLY);
        dup2(sink, STDOUT_FILENO);
        close(sink);
        std::vector<char *> argv;
        for (const auto &argument : arguments)
            argv.push_back(const_cast<char *>(argument.c_str()));
        argv.push_back(nullptr);
        execv(argv[0], argv.data());
        _exit(127);
    }
    close(pipefd[1]);
    std::string diagnostic;
    char buffer[1024];
    ssize_t size;
    while ((size = read(pipefd[0], buffer, sizeof(buffer))) > 0)
        diagnostic.append(buffer, static_cast<size_t>(size));
    close(pipefd[0]);
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, diagnostic};
}
int main() {
    assert(parse_degrees("0, 2,+3") == std::vector<int>({0, 2, 3}));
    assert(parse_memory_limit("0") == 0);
    assert(parse_memory_limit("8192") == size_t(8192) * 1024 * 1024);
    for (const auto &value : {"", "-1", "2junk", "18446744073709551615"}) {
        bool rejected = false;
        try {
            parse_memory_limit(value);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        assert(rejected);
    }
    for (const auto &value : {"", "1,", "1,-2", "x", "1.5"}) {
        bool bad = false;
        try {
            parse_degrees(value);
        } catch (const std::invalid_argument &) {
            bad = true;
        }
        assert(bad);
    }
    for (const auto &value : {"nan", "inf", "0", "-1", "x"}) {
        bool bad = false;
        try {
            parse_timeout(value);
        } catch (const std::invalid_argument &) {
            bad = true;
        }
        assert(bad);
    }
    auto result = run_supervised(
        [](PhaseClock &clock) {
            {
                auto phase = clock.phase(Phase::Synthesis);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            {
                auto phase = clock.phase(Phase::Polydisc);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return completed(clock);
        },
        2);
    assert(result.size() == 5 && result["status"] == "success");
    assert(result["schema_version"] == 2);
    assert(result["statistics"]["sampled_peak_rss_mib"].is_null());
    assert(result["statistics"]["timing"]["synthesis_seconds"].get<double>() >= 0.009);
    assert(result["statistics"]["timing"]["polydisc_seconds"].get<double>() >= 0.009);
    for (const auto phase : {Phase::Synthesis, Phase::Polydisc}) {
        const double start = monotonic_seconds();
        result = run_supervised(
            [phase](PhaseClock &clock) -> json {
                auto guard = clock.phase(phase);
                for (;;)
                    pause();
            },
            0.05);
        assert(result["status"] == "timeout");
        const auto active = phase == Phase::Synthesis ? "synthesis_seconds" : "polydisc_seconds";
        const auto inactive = phase == Phase::Synthesis ? "polydisc_seconds" : "synthesis_seconds";
        assert(result["statistics"]["timing"][active].get<double>() > 0.01 &&
               result["statistics"]["timing"][active].get<double>() <= 0.05);
        assert(result["statistics"]["timing"][inactive] == 0);
        assert(monotonic_seconds() - start < 1);
    }
    bool invalid = false;
    try {
        run_supervised([](PhaseClock &) -> json { throw std::invalid_argument("invalid input"); },
                       1);
    } catch (const std::invalid_argument &e) {
        invalid = std::string(e.what()) == "invalid input";
    }
    assert(invalid);
    bool internal = false;
    try {
        run_supervised([](PhaseClock &) -> json { throw std::runtime_error("native failure"); }, 1);
    } catch (const std::runtime_error &e) {
        internal = std::string(e.what()) == "native failure";
    }
    assert(internal);
    internal = false;
    try {
        run_supervised(
            [](PhaseClock &) -> json {
                raise(SIGKILL);
                return nullptr;
            },
            1);
    } catch (const std::runtime_error &) {
        internal = true;
    }
    assert(internal);
    result = run_supervised(
        [](PhaseClock &clock) {
            auto output = completed(clock);
            output["certificate"] = std::string(200000, 'x');
            return output;
        },
        2);
    assert(result["certificate"].get<std::string>().size() == 200000);
    result = run_supervised(
        [](PhaseClock &clock) -> json {
            auto phase = clock.phase(Phase::Synthesis);
            throw redip::CapacityError("Exact exponent capacity exceeded in test.");
        },
        2);
    assert(result.size() == 5 && result["status"] == "unknown");
    assert(result["certificate"].is_null() && result["posterior"].is_null());
    result = run_supervised(
        [](PhaseClock &clock) -> json {
            auto phase = clock.phase(Phase::Synthesis);
            std::vector<unsigned char> memory(256 * 1024 * 1024, 1);
            for (;;)
                pause();
        },
        3, 64 * 1024 * 1024);
    assert(result.size() == 5 && result["status"] == "unknown");
    assert(result["statistics"]["timing"]["synthesis_seconds"].get<double>() > 0 &&
           result["statistics"]["timing"]["polydisc_seconds"] == 0);
    assert(result["statistics"]["sampled_peak_rss_mib"].get<double>() > 64);
    result = run_supervised(
        [](PhaseClock &clock) -> json {
            clock.begin_search(0);
            clock.event("search_started", {{"search", 0}});
            clock.set_stage(Stage::Solver);
            clock.begin_candidate_request();
            clock.set_smt_checks(1, 0);
            auto phase = clock.phase(Phase::Synthesis);
            for (;;)
                pause();
        },
        0.05);
    const auto &unfinished = result["statistics"]["searches"][0];
    assert(unfinished["candidate_requests"]["started"] == 1);
    assert(unfinished["candidate_requests"]["completed"] == 0);
    assert(unfinished["smt_checks"]["started"] == 1 && unfinished["smt_checks"]["completed"] == 0);
    assert(unfinished["completed"] == false && unfinished["status"] == "interrupted");
    assert(result["statistics"]["candidates"].empty());
    const double traffic_start = monotonic_seconds();
    result = run_supervised(
        [](PhaseClock &clock) -> json {
            for (size_t index = 0;; ++index)
                clock.event("configuration", {{"iteration", index}});
        },
        0.05);
    assert(result["status"] == "timeout" && monotonic_seconds() - traffic_start < 1);
    assert(result["statistics"]["template"].contains("iteration"));
    const auto executable_directory = std::filesystem::read_symlink("/proc/self/exe").parent_path();
    {
        const auto [code, diagnostic] =
            cli_call({(executable_directory / "redip-infer").string(), "--unsupported-option"});
        assert(code == 2 && diagnostic.find("Unknown option:") != std::string::npos);
    }
    const auto source = std::filesystem::temp_directory_path() /
                        ("redip-source-protection-" + std::to_string(getpid()) + ".pgcl");
    const std::string program = "nat x:=0; while(false){skip;}";
    {
        std::ofstream stream(source);
        stream << program;
    }
    const auto [code, diagnostic] =
        cli_call({(executable_directory / "redip-infer").string(), source.string(), "--numerator",
                  "0", "--denominator", "0", "--log", source.string()});
    assert(code == 2 && diagnostic.find("must not overwrite") != std::string::npos);
    {
        std::ifstream stream(source);
        std::string content((std::istreambuf_iterator<char>(stream)), {});
        assert(content == program);
    }
    std::filesystem::remove(source);
    result = run_supervised(
        [](PhaseClock &clock) {
            for (size_t index = 0; index < 2; ++index) {
                clock.event("candidate_ready", {{"index", index},
                                                {"certificate", std::to_string(index)},
                                                {"generation_seconds", 0.001},
                                                {"certification", {{"decision", "pending"}}}});
                clock.event("candidate_decision",
                            {{"index", index},
                             {"certification",
                              {{"decision", index == 0 ? "has_zero" : "zero_free"},
                               {"method", index == 0 ? "exact_point" : "coefficient_dominance"},
                               {"seconds", 0.001}}}});
            }
            return completed(clock);
        },
        1);
    assert(result["statistics"]["candidates"].size() == 2);
    assert(result["statistics"]["candidates"][0]["certification"]["decision"] == "has_zero");
    assert(result["statistics"]["candidates"][1]["certification"]["decision"] == "zero_free");
    const auto log = std::filesystem::temp_directory_path() /
                     ("redip-statistics-" + std::to_string(getpid()) + ".jsonl");
    result = run_supervised(
        [](PhaseClock &clock) -> json {
            clock.event("search_started", {{"search", 0}, {"template_parameters", 11}});
            clock.event("constraints_raw", {{"search", 0}, {"raw", {{"equations", 17}}}});
            clock.event("candidate_ready", {{"index", 0},
                                            {"certificate", "(1)/(2-X)"},
                                            {"generation_seconds", 0.001},
                                            {"certification", {{"decision", "pending"}}}});
            clock.event(
                "candidate_decision",
                {{"index", 0},
                 {"certification",
                  {{"decision", "has_zero"}, {"method", "exact_point"}, {"seconds", 0.002}}}});
            clock.event("candidate_ready", {{"index", 1},
                                            {"certificate", std::string(200000, 'y')},
                                            {"generation_seconds", 0.003},
                                            {"certification", {{"decision", "pending"}}}});
            clock.set_stage(Stage::Certification);
            clock.begin_certification();
            clock.set_certification_stage(
                static_cast<int>(redip::certification::Method::nra_direct));
            auto phase = clock.phase(Phase::Polydisc);
            for (;;)
                pause();
        },
        0.15, 0, log.string());
    const auto &stats = result.at("statistics");
    assert(result["status"] == "timeout");
    assert(stats["searches"].size() == 1 &&
           stats["searches"][0]["constraints"]["raw"]["equations"] == 17);
    assert(stats["candidates"].size() == 2);
    assert(stats["candidates"][0]["certification"]["decision"] == "has_zero");
    assert(stats["candidates"][1]["certificate"].get<std::string>().size() == 200000);
    assert(stats["candidates"][1]["certification"]["decision"] == "interrupted");
    assert(stats["candidates"][1]["certification"]["method"] == "nra_direct");
    assert(stats["candidates"][1]["certification"]["seconds"].get<double>() > 0);
    assert(stats["termination"]["stage"] == "certification");
    std::ifstream input(log);
    std::string line;
    size_t frames = 0;
    json last;
    while (std::getline(input, line)) {
        last = json::parse(line);
        ++frames;
    }
    assert(frames == 6 && last["event"] == "result");
    assert(last["data"] == result);
    assert(stats["timing"]["logging_seconds"].get<double>() > 0);
    assert(stats["timing"]["statistics_seconds"].get<double>() > 0);
    std::filesystem::remove(log);
    bool log_error = false;
    try {
        run_supervised([](PhaseClock &clock) { return completed(clock); }, 1, 0,
                       "/does-not-exist/redip.jsonl");
    } catch (const std::invalid_argument &) {
        log_error = true;
    }
    assert(log_error);
    log_error = false;
    try {
        run_supervised([](PhaseClock &clock) { return completed(clock); }, 1, 0, "/dev/full");
    } catch (const std::runtime_error &) {
        log_error = true;
    }
    assert(log_error);
    std::cout << "Runtime supervision and CLI value checks passed.\n";
}
