// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file unikey-dataset.cpp
 * @brief Replays the rawkey -> Vietnamese TSV datasets through the Unikey backend.
 */
#include "lotus-engine.h"
#include "test-input-context.h"
#include "test-utils.h"

#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodentry.h>

#include <fstream>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

    struct Dataset {
        std::vector<std::string>                     order;
        std::map<std::string, std::set<std::string>> expected;
    };

    bool loadDataset(const std::string& path, Dataset& dataset) {
        std::ifstream file(path);
        if (!file.is_open()) {
            reportFailure("open dataset " + path, "readable TSV", "missing file", "the test needs the rawkey dataset files");
            return false;
        }
        std::string line;
        if (!std::getline(file, line) || line != "rawkey\tvietnamese") {
            reportFailure("dataset header " + path, "rawkey\\tvietnamese", line, "the TSV must keep its two-column header");
            return false;
        }
        std::size_t lineNumber = 1;
        while (std::getline(file, line)) {
            ++lineNumber;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const auto tab = line.find('\t');
            if (tab == std::string::npos || line.find('\t', tab + 1U) != std::string::npos) {
                reportFailure("dataset row " + path + ":" + std::to_string(lineNumber), "two tab-separated fields", line, "every dataset row must contain rawkey and vietnamese");
                return false;
            }
            const std::string rawkey     = line.substr(0, tab);
            const std::string vietnamese = line.substr(tab + 1U);
            if (rawkey.empty() || vietnamese.empty()) {
                reportFailure("dataset row " + path + ":" + std::to_string(lineNumber), "non-empty rawkey and vietnamese", line,
                              "every dataset row must contain rawkey and vietnamese");
                return false;
            }
            auto [it, inserted] = dataset.expected.emplace(rawkey, std::set<std::string>{});
            if (inserted) {
                dataset.order.push_back(rawkey);
            }
            it->second.insert(vietnamese);
        }
        if (dataset.order.empty()) {
            reportFailure("dataset rows " + path, "at least one row", "empty dataset", "the dataset must contain rawkey rows");
            return false;
        }
        return true;
    }

    void typeKeys(fcitx::LotusEngine& engine, const fcitx::InputMethodEntry& entry, TestInputContext& context, std::string_view keys) {
        for (const char key : keys) {
            fcitx::KeyEvent event(&context, fcitx::Key(static_cast<fcitx::KeySym>(static_cast<unsigned char>(key))), false);
            engine.keyEvent(entry, event);
        }
    }

    bool checkPreset(fcitx::LotusEngine& engine, TestInstance& testInstance, const char* preset, const char* inputMethod, const char* fileName) {
        const std::string path = std::string(LOTUS_DATASET_DIR) + "/" + fileName;
        Dataset           dataset;
        if (!loadDataset(path, dataset)) {
            return false;
        }

        fcitx::RawConfig config;
        config.setValueByPath("Mode", "Preedit");
        config.setValueByPath("InputMethod", inputMethod);
        config.setValueByPath("UseDFA", "False");
        config.setValueByPath("ModernStyle", "False");
        config.setValueByPath("EnableDictionary", "False");
        config.setValueByPath("ModeMenuKey/0", "F35");
        engine.setConfig(config);
        if (engine.config().useDFA.value() || engine.config().inputMethod.value() == fcitx::InputMethodId::Custom) {
            reportFailure("configure Unikey backend", "UseDFA=False with a built-in input method", "configuration did not take effect",
                          "the dataset test must drive the vendored Unikey backend");
            return false;
        }

        auto context = std::make_unique<TestInputContext>(&testInstance.instance);
        context->setCapabilityFlags(fcitx::CapabilityFlag::Preedit);
        context->focusIn();
        fcitx::InputMethodEntry  entry("lotus", "Lotus", "vi", "lotus");
        fcitx::InputContextEvent focus(context.get(), fcitx::EventType::InputContextFocusIn);
        engine.activate(entry, focus);

        std::size_t mismatches = 0;
        std::size_t shown      = 0;
        for (const std::string& rawkey : dataset.order) {
            fcitx::InputContextEvent resetEvent(context.get(), fcitx::EventType::InputContextReset);
            engine.reset(entry, resetEvent);
            typeKeys(engine, entry, *context, rawkey);
            const std::string actual   = context->inputPanel().clientPreedit().toString();
            const auto&       expected = dataset.expected.at(rawkey);
            if (expected.contains(actual)) {
                continue;
            }
            ++mismatches;
            if (shown < 20U) {
                ++shown;
                std::string wanted;
                for (const auto& word : expected) {
                    if (!wanted.empty()) {
                        wanted += " | ";
                    }
                    wanted += word;
                }
                reportFailure(std::string(preset) + " rawkey " + rawkey, wanted, actual, "the Unikey backend must reproduce the dataset's Vietnamese output");
            }
        }
        addSilentFailures(static_cast<int>(mismatches), static_cast<int>(shown));
        return mismatches == 0;
    }

} // namespace

int main() {
    configureTestPaths("fcitx5-lotus-unikey-dataset");

    TestInstance       testInstance;
    fcitx::LotusEngine engine(&testInstance.instance);

    bool               ok = true;
    ok                    = checkPreset(engine, testInstance, "telex", "Telex", "vi-rawkey-telex.tsv") && ok;
    ok                    = checkPreset(engine, testInstance, "vni", "VNI", "vi-rawkey-vni.tsv") && ok;
    ok                    = checkPreset(engine, testInstance, "viqr", "VIQR", "vi-rawkey-viqr.tsv") && ok;
    return checkExitCode(ok ? "lotus unikey dataset: all rawkey rows passed" : "lotus unikey dataset");
}
