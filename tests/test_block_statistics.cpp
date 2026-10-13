#include "driver/runtime.hpp"
#include "statistics/record.hpp"
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
#include <unistd.h>

using nlohmann::json;
using namespace redip::driver;

static json plan() {
    return {{"blocks", {{{"index", 0}, {"kind", "loop_free"}, {"statement_count", 2}},
                        {{"index", 1}, {"kind", "loop"}, {"statement_count", 1}},
                        {{"index", 2}, {"kind", "loop_free"}, {"statement_count", 1}}}}};
}

static json finished(size_t index, double synthesis, double certification) {
    return {{"index", index},
            {"status", "success"},
            {"posterior", "X"},
            {"certificate", nullptr},
            {"synthesis_seconds", synthesis},
            {"certification_seconds", certification}};
}

int main() {
    redip::statistics::Record records;
    auto record = [&](const std::string &name, json data, double synthesis = 0,
                      double certification = 0) {
        records.apply({{"event", name},
                       {"data", std::move(data)},
                       {"timing", {{"synthesis_seconds", synthesis},
                                   {"certification_seconds", certification}}}});
    };
    record("blocks_planned", plan());
    record("input_ready", {{"distribution", "1"}, {"synthesis_seconds", 0.1}});
    record("block_started", {{"index", 0}, {"input", "1"}}, 0.1);
    record("block_finished", finished(0, 0.2, 0));
    record("block_started", {{"index", 1}, {"input", "X"}}, 0.3);
    records.interrupt_block("unknown", 0.8, 0.05);
    const auto &blocks = records.value().at("blocks");
    assert(records.value().at("input").at("distribution") == "1");
    assert(blocks[0].at("status") == "success" && blocks[0].at("posterior") == "X");
    assert(blocks[0].at("synthesis_seconds") == 0.2);
    assert(blocks[1].at("status") == "unknown" && blocks[1].at("input") == "X");
    assert(std::abs(blocks[1].at("synthesis_seconds").get<double>() - 0.5) < 1e-12);
    assert(blocks[1].at("certification_seconds") == 0.05);
    assert(blocks[2].at("status") == "pending" && blocks[2].at("posterior").is_null());
    records.interrupt_block("timeout", 1, 1);
    assert(blocks[1].at("status") == "unknown");

    for (const auto phase : {Phase::Synthesis, Phase::Certification}) {
        const auto result = run_supervised(
            [phase](PhaseClock &clock) -> json {
                clock.event("blocks_planned", plan());
                clock.event("input_ready", {{"distribution", "1"}, {"synthesis_seconds", 0}});
                clock.event("block_started", {{"index", 0}, {"input", "1"}});
                const auto start = clock.snapshot();
                clock.enter_phase(Phase::Synthesis);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                const auto end = clock.snapshot();
                clock.event("block_finished", finished(0, end.first - start.first, 0));
                clock.event("block_started", {{"index", 1}, {"input", "X"}});
                clock.set_stage(phase == Phase::Synthesis ? Stage::Solver : Stage::Certification);
                clock.enter_phase(phase);
                for (;;)
                    pause();
            },
            0.1);
        const auto &stats = result.at("statistics");
        const auto &interrupted = stats.at("blocks")[1];
        assert(result.at("status") == "timeout");
        assert(stats.at("blocks")[0].at("status") == "success");
        assert(stats.at("blocks")[0].at("posterior") == "X");
        assert(stats.at("blocks")[2].at("status") == "pending");
        assert(interrupted.at("status") == "timeout");
        const auto active =
            phase == Phase::Synthesis ? "synthesis_seconds" : "certification_seconds";
        const auto inactive =
            phase == Phase::Synthesis ? "certification_seconds" : "synthesis_seconds";
        assert(interrupted.at(active).get<double>() > 0.01);
        if (phase == Phase::Synthesis)
            assert(interrupted.at(inactive) == 0);
        else
            assert(interrupted.at(inactive).get<double>() > 0);
        const double block_synthesis = stats.at("blocks")[0].at("synthesis_seconds").get<double>() +
                                       interrupted.at("synthesis_seconds").get<double>();
        const double total_synthesis = stats.at("timing").at("synthesis_seconds").get<double>();
        assert(block_synthesis <= total_synthesis);
        const double total_certification =
            stats.at("timing").at("certification_seconds").get<double>();
        assert(stats.at("timing").at("total_seconds").get<double>() ==
               total_synthesis + total_certification);
    }
    std::cout << "Sequential block statistics checks passed.\n";
}
