#pragma once
// Compact boundary records retained by the supervising process.
#include <algorithm>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace redip::statistics {
class Record {
    using Json = nlohmann::json;
    Json value_{{"template", Json::object()},
                {"blocks", Json::array()},
                {"searches", Json::array()},
                {"candidates", Json::array()}};
    std::optional<size_t> active_block_;
    double block_synthesis_start_ = 0, block_certification_start_ = 0;

  public:
    void apply(const Json &event) {
        const auto type = event.at("event").get<std::string>();
        const auto &data = event.at("data");
        if (type == "configuration" || type == "program")
            value_["template"].update(data);
        else if (type == "input_ready")
            value_["input"] = data;
        else if (type == "blocks_planned") {
            value_["blocks"] = data.at("blocks");
            for (auto &block : value_["blocks"]) {
                block["status"] = "pending";
                block["synthesis_seconds"] = 0;
                block["certification_seconds"] = 0;
                block["posterior"] = nullptr;
                block["certificate"] = nullptr;
            }
        } else if (type == "block_started") {
            active_block_ = data.at("index").get<size_t>();
            auto &block = value_["blocks"].at(*active_block_);
            block.update(data);
            block["status"] = "running";
            block_synthesis_start_ = event.at("timing").at("synthesis_seconds").get<double>();
            block_certification_start_ =
                event.at("timing").at("certification_seconds").get<double>();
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
        else if (type == "candidate_decision")
            value_["candidates"].at(data.at("index").get<size_t>()).update(data);
    }
    void interrupt(const std::string &stage, const std::string &method) {
        for (auto &candidate : value_["candidates"]) {
            auto &certification = candidate["certification"];
            if (certification.at("decision") != "pending")
                continue;
            certification["decision"] = "interrupted";
            certification["method"] = method;
            certification["interrupted_stage"] = stage;
            certification["stages_complete"] = false;
            certification["seconds"] = nullptr;
            // No completed decision is inferred from an interrupted kernel.
        }
    }
    void interrupt_block(const std::string &status, double synthesis, double certification) {
        if (!active_block_)
            return;
        auto &block = value_["blocks"].at(*active_block_);
        block["status"] = status;
        block["synthesis_seconds"] = std::max(0.0, synthesis - block_synthesis_start_);
        block["certification_seconds"] =
            std::max(0.0, certification - block_certification_start_);
        active_block_.reset();
    }
    Json &value() {
        return value_;
    }
};
} // namespace redip::statistics
