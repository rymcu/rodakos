// Differential and concurrency checks for the generated cJSON overlay. The reference is the
// unmodified upstream cJSON.c compiled in the same binary under an upstream_ prefix.
#include <cJSON.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "test_framework.h"

extern "C" {
cJSON* upstream_cJSON_Parse(const char* value);
cJSON* upstream_cJSON_ParseWithLength(const char* value, size_t length);
cJSON* upstream_cJSON_ParseWithOpts(const char* value, const char** end, cJSON_bool strict);
cJSON* upstream_cJSON_ParseWithLengthOpts(const char* value, size_t length, const char** end,
                                          cJSON_bool strict);
const char* upstream_cJSON_GetErrorPtr(void);
char* upstream_cJSON_PrintUnformatted(const cJSON* item);
void upstream_cJSON_Delete(cJSON* item);
void upstream_cJSON_free(void* object);
void upstream_cJSON_InitHooks(cJSON_Hooks* hooks);
}

namespace {

struct Input {
    std::string bytes;
    bool has_terminator = true;  // false: the length excludes the trailing NUL
};

std::vector<Input> Corpus() {
    std::vector<Input> corpus;
    for (const char* text : {
             "{\"a\":[1,2.5,-3e2,true,false,null,\"x\\u00e9\\n\"],\"b\":{}}", "[]", "0", "\"s\"",
             "  [1, 2]  ", "[1]x", "[1]   trailing", "{", "[1,", "{\"a\" 1}", "nul", "\"open",
             "1e", "-", "{\"a\":1,}", "[\"\\ud800\"]", "\t\r\n", "", "\xEF\xBB\xBF{\"k\":1}",
             "\xEF\xBB\xBF", "\xEF\xBB\xBF ", "\xEF\xBB{}", "{\"k\":\"\xEF\xBB\xBF\"}"}) {
        corpus.push_back({text, true});
    }
    corpus.push_back({std::string(1001, '[') + std::string(1001, ']'), true});
    corpus.push_back({std::string(999, '[') + std::string(999, ']'), true});
    corpus.push_back({std::string("[1]\0garbage", 11), true});
    corpus.push_back({std::string("[1,\0 2]", 7), true});
    corpus.push_back({"[1,2]", false});
    corpus.push_back({"[1", false});
    corpus.push_back({"7", false});
    return corpus;
}

std::string Printed(char* text, void (*release)(void*)) {
    std::string value = text ? text : "<print failed>";
    release(text);
    return value;
}

struct Outcome {
    bool parsed = false;
    std::string ast;
    long end = -2;  // -1: end pointer left untouched
    bool operator==(const Outcome& other) const {
        return parsed == other.parsed && ast == other.ast && end == other.end;
    }
};

std::ostream& operator<<(std::ostream& out, const Outcome& outcome) {
    return out << (outcome.parsed ? "parsed " : "failed ") << outcome.ast << " end=" << outcome.end;
}

enum class Api { Length, LengthOpts, Opts, Plain };

template <bool Upstream>
Outcome Run(const Input& input, Api api, bool strict, size_t length, bool want_end) {
    const char* value = input.bytes.c_str();
    const char* sentinel = reinterpret_cast<const char*>(&input);
    const char* end = sentinel;
    const char** end_arg = want_end ? &end : nullptr;
    cJSON* item = nullptr;
    if constexpr (Upstream) {
        switch (api) {
            case Api::Length: item = upstream_cJSON_ParseWithLength(value, length); break;
            case Api::LengthOpts:
                item = upstream_cJSON_ParseWithLengthOpts(value, length, end_arg, strict);
                break;
            case Api::Opts: item = upstream_cJSON_ParseWithOpts(value, end_arg, strict); break;
            case Api::Plain: item = upstream_cJSON_Parse(value); break;
        }
    } else {
        switch (api) {
            case Api::Length: item = cJSON_ParseWithLength(value, length); break;
            case Api::LengthOpts: item = cJSON_ParseWithLengthOpts(value, length, end_arg, strict); break;
            case Api::Opts: item = cJSON_ParseWithOpts(value, end_arg, strict); break;
            case Api::Plain: item = cJSON_Parse(value); break;
        }
    }
    Outcome outcome;
    outcome.parsed = item != nullptr;
    if (item) {
        if constexpr (Upstream) {
            outcome.ast = Printed(upstream_cJSON_PrintUnformatted(item), upstream_cJSON_free);
            upstream_cJSON_Delete(item);
        } else {
            outcome.ast = Printed(cJSON_PrintUnformatted(item), cJSON_free);
            cJSON_Delete(item);
        }
    }
    outcome.end = end == sentinel ? -1 : static_cast<long>(end - value);
    return outcome;
}

size_t LengthOf(const Input& input) {
    return input.bytes.size() + (input.has_terminator ? 1 : 0);
}

void CompareAll(const char* label) {
    size_t comparisons = 0;
    for (const Input& input : Corpus()) {
        const size_t full = LengthOf(input);
        std::vector<size_t> lengths = {full, 0};
        if (full > 1) lengths.push_back(full - 1);
        for (size_t length : lengths) {
            for (bool strict : {false, true}) {
                for (bool want_end : {false, true}) {
                    const Outcome patched = Run<false>(input, Api::LengthOpts, strict, length, want_end);
                    const Outcome upstream = Run<true>(input, Api::LengthOpts, strict, length, want_end);
                    if (!(patched == upstream)) {
                        std::cerr << label << " mismatch for " << input.bytes.substr(0, 40) << " len="
                                  << length << " strict=" << strict << ": " << patched << " vs "
                                  << upstream << '\n';
                    }
                    RODAK_CHECK(patched == upstream);
                    ++comparisons;
                }
            }
            RODAK_CHECK(Run<false>(input, Api::Length, false, length, false) ==
                        Run<true>(input, Api::Length, false, length, false));
        }
        // NUL-terminated entry points stop at the first NUL like strlen in upstream.
        if (input.has_terminator) {
            for (bool strict : {false, true}) {
                RODAK_CHECK(Run<false>(input, Api::Opts, strict, 0, true) ==
                            Run<true>(input, Api::Opts, strict, 0, true));
            }
            RODAK_CHECK(Run<false>(input, Api::Plain, false, 0, false) ==
                        Run<true>(input, Api::Plain, false, 0, false));
        }
    }
    RODAK_CHECK(comparisons > 200);
}

RODAK_TEST("overlay matches upstream AST, BOM, parse end, length and strict NUL semantics") {
    CompareAll("default hooks");
}

RODAK_TEST("overlay reports the upstream error position only through return_parse_end") {
    for (const Input& input : Corpus()) {
        const char* end = nullptr;
        cJSON* item = upstream_cJSON_ParseWithLengthOpts(input.bytes.c_str(), LengthOf(input), &end, true);
        if (item == nullptr && LengthOf(input) != 0) {
            // The removed global diagnostic and return_parse_end always named the same byte.
            RODAK_CHECK_EQ(upstream_cJSON_GetErrorPtr(), end);
        }
        upstream_cJSON_Delete(item);
        const char* patched_end = nullptr;
        item = cJSON_ParseWithLengthOpts(input.bytes.c_str(), LengthOf(input), &patched_end, true);
        RODAK_CHECK_EQ(patched_end, end);
        // A non-NULL value here means an unpatched cJSON.c was compiled in.
        RODAK_CHECK(cJSON_GetErrorPtr() == nullptr);
        cJSON_Delete(item);
    }
    RODAK_CHECK(cJSON_Parse(nullptr) == nullptr);
    RODAK_CHECK(cJSON_ParseWithLengthOpts(nullptr, 4, nullptr, false) == nullptr);
    RODAK_CHECK(cJSON_GetErrorPtr() == nullptr);
}

std::atomic<long> g_budget{-1};
std::atomic<long> g_live{0};

void* LimitedAllocate(size_t size) {
    if (g_budget.load() == 0) return nullptr;
    if (g_budget.load() > 0) g_budget.fetch_sub(1);
    void* pointer = std::malloc(size);
    if (pointer) g_live.fetch_add(1);
    return pointer;
}

void CountedFree(void* pointer) {
    if (pointer) g_live.fetch_sub(1);
    std::free(pointer);
}

RODAK_TEST("overlay matches upstream under every allocation failure point and custom hooks") {
    cJSON_Hooks hooks = {LimitedAllocate, CountedFree};
    cJSON_InitHooks(&hooks);
    upstream_cJSON_InitHooks(&hooks);
    const Input input = {"\xEF\xBB\xBF{\"a\":[1,\"two\",{\"three\":[null,true]}],\"b\":\"\\u00e9\"}", true};
    bool reached_success = false;
    for (long budget = 0; budget < 64 && !reached_success; ++budget) {
        for (bool strict : {false, true}) {
            g_budget = budget;
            const Outcome patched = Run<false>(input, Api::LengthOpts, strict, LengthOf(input), true);
            RODAK_CHECK_EQ(g_live.load(), 0L);
            g_budget = budget;
            const Outcome upstream = Run<true>(input, Api::LengthOpts, strict, LengthOf(input), true);
            RODAK_CHECK_EQ(g_live.load(), 0L);
            RODAK_CHECK(patched == upstream);
            reached_success = reached_success || patched.parsed;
        }
    }
    RODAK_CHECK(reached_success);
    g_budget = -1;
    CompareAll("custom hooks");
    RODAK_CHECK_EQ(g_live.load(), 0L);
    cJSON_InitHooks(nullptr);
    upstream_cJSON_InitHooks(nullptr);
}

template <bool Upstream>
void Stress(int threads, int iterations, std::atomic<int>* failures) {
    const std::string good = "{\"ok\":[1,2,3],\"s\":\"value\"}";
    const std::string bad = "{\"ok\":[1,2,3],\"s\":value}";
    const size_t bad_offset = bad.find("value}");
    std::atomic<int> ready{0};
    std::vector<std::thread> workers;
    for (int index = 0; index < threads; ++index) {
        workers.emplace_back([&, index] {
            ready.fetch_add(1);
            while (ready.load() < threads) std::this_thread::yield();
            for (int iteration = 0; iteration < iterations; ++iteration) {
                const bool fail = ((index + iteration) & 1) != 0;
                const std::string& text = fail ? bad : good;
                const char* end = nullptr;
                cJSON* item = Upstream
                    ? upstream_cJSON_ParseWithLengthOpts(text.c_str(), text.size() + 1, &end, true)
                    : cJSON_ParseWithLengthOpts(text.c_str(), text.size() + 1, &end, true);
                const size_t offset = static_cast<size_t>(end - text.c_str());
                const bool correct = fail ? item == nullptr && offset == bad_offset
                                          : item != nullptr && offset == text.size();
                if (!correct) failures->fetch_add(1);
                if (Upstream) {
                    upstream_cJSON_Delete(item);
                } else {
                    cJSON_Delete(item);
                }
            }
        });
    }
    for (auto& worker : workers) worker.join();
}

RODAK_TEST("concurrent successful and failing parses do not share error state") {
    std::atomic<int> failures{0};
    Stress<false>(8, 2000, &failures);
    RODAK_CHECK_EQ(failures.load(), 0);
    RODAK_CHECK(cJSON_GetErrorPtr() == nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--upstream-race") == 0) {
        std::atomic<int> failures{0};
        Stress<true>(4, 200, &failures);
        std::cout << "upstream stress completed, failures=" << failures.load() << '\n';
        return 0;
    }
    return rodakos_test::RunAllTests();
}
