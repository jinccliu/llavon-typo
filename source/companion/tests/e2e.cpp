// Types into the real pieces: the composition controller and both workers of
// the input method's frontend, and a companion process with the real model.
// Only the document and the input method's service are stand-ins; the latter
// converts with the same model. Everything goes over private pipes.

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/composition_controller.hpp"
#include "engine/engine_worker.hpp"
#include "engine/impl/engine.h"
#include "engine/typo_worker.hpp"
#include "system/ui_dispatcher.hpp"
#include "tsf/hint_client.hpp"

#include <typo_engine.hpp>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

namespace fs = std::filesystem;
namespace typo = llavon::typo;

namespace {

constexpr tsf::DocumentId document = 1;

std::string utf8(std::u16string_view text) {
    std::string out;
    utf8::utf16to8(text.begin(), text.end(), std::back_inserter(out));
    return out;
}

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void require_text(std::u16string_view actual, std::u16string_view expected, const std::string& when) {
    require(actual == expected, when + ": \"" + utf8(actual) + "\" instead of \"" + utf8(expected) + "\"");
}

double milliseconds(Clock::duration time) { return Milliseconds(time).count(); }

void pump() {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

bool pump_until(const std::function<bool()>& done, Clock::duration limit) {
    const auto deadline = Clock::now() + limit;
    for (;;) {
        pump();
        if (done()) return true;
        if (Clock::now() >= deadline) return false;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_ALLINPUT);
    }
}

void pump_for(Clock::duration time) {
    pump_until([] { return false; }, time);
}

struct Paths {
    fs::path companion, model, tables, libraries, data;
    std::vector<fs::path> text_service_tests;
    fs::path sentences;
    std::size_t sentence_count = 40;
};

// ---- the companion's process -------------------------------------------------

class Process {
public:
    Process(const fs::path& program, const std::vector<std::wstring>& arguments) {
        std::wstring command = L"\"" + program.wstring() + L"\"";
        for (const auto& argument : arguments) command += L" \"" + argument + L"\"";
        // Nothing this test started is left behind, however it ends.
        static const HANDLE job = [] {
            const HANDLE created = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            return created;
        }();
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        require(CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                               &startup, &process),
                "a program cannot be started: " + std::to_string(GetLastError()));
        AssignProcessToJobObject(job, process.hProcess);
        CloseHandle(process.hThread);
        handle_ = process.hProcess;
        id_ = process.dwProcessId;
    }
    ~Process() {
        kill();
        CloseHandle(handle_);
    }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    DWORD id() const { return id_; }
    void kill() const {
        TerminateProcess(handle_, 99);
        WaitForSingleObject(handle_, 5000);
    }
    DWORD wait(DWORD limit) const {
        require(WaitForSingleObject(handle_, limit) == WAIT_OBJECT_0, "a program does not end");
        DWORD code = 0;
        GetExitCodeProcess(handle_, &code);
        return code;
    }

private:
    HANDLE handle_ = nullptr;
    DWORD id_ = 0;
};

class Companion {
public:
    explicit Companion(const Paths& paths)
        : paths_(paths), name_(L"llavon-typo-e2e-" + std::to_wstring(GetCurrentProcessId())) {}

    std::wstring check_pipe() const { return llavon::ipc::session_pipe_name(name_); }
    std::wstring hint_pipe() const { return llavon::ipc::session_pipe_name(name_ + L"-hint"); }

    void start() {
        process_.emplace(paths_.companion,
                         std::vector<std::wstring>{L"--no-tray", L"--pipe", name_, L"--data", paths_.data.wstring(),
                                                   L"--model", paths_.model.wstring(), L"--tables",
                                                   paths_.tables.wstring(), L"--libraries",
                                                   paths_.libraries.wstring()});
    }
    // Until it answers with anything but "not now".
    Clock::duration wait_until_ready() const {
        const auto start = Clock::now();
        while (!ready()) {
            require(Clock::now() - start < 60s, "the companion does not get ready");
            pump_for(10ms);
        }
        return Clock::now() - start;
    }
    void kill() { process_.reset(); }
    void quit() {
        const Process asking(paths_.companion, {L"--quit", L"--pipe", name_});
        const DWORD answer = asking.wait(15'000);
        const DWORD code = process_->wait(1000);
        process_.reset();
        require(answer == 0 && code == 0,
                "the companion ended with " + std::to_string(code) + ", --quit with " + std::to_string(answer));
    }

    // Its hint window when that is visible.
    HWND window() const {
        struct Search {
            DWORD process = 0;
            HWND found = nullptr;
        } search{process_ ? process_->id() : 0};
        EnumWindows(
            [](HWND window, LPARAM parameter) -> BOOL {
                auto& search = *reinterpret_cast<Search*>(parameter);
                DWORD process = 0;
                wchar_t name[64] = {};
                GetWindowThreadProcessId(window, &process);
                GetClassNameW(window, name, 64);
                if (process != search.process || !IsWindowVisible(window) ||
                    std::wstring_view(name) != L"LlavonTypoHintWindow") {
                    return TRUE;
                }
                search.found = window;
                return FALSE;
            },
            reinterpret_cast<LPARAM>(&search));
        return search.found;
    }

private:
    bool ready() const {
        const HANDLE raw = CreateFileW(check_pipe().c_str(), llavon::ipc::pipe_client_read_write_access, 0, nullptr,
                                       OPEN_EXISTING, llavon::ipc::pipe_client_security_flags, nullptr);
        if (raw == INVALID_HANDLE_VALUE) return false;
        const llavon::ipc::detail::UniqueHandle pipe(raw);
        const auto message = typo::encode(typo::Request{
            .id = 1, .context = {}, .entries = {{false, U'你', u"ㄋㄧˇ"}, {false, U'好', u"ㄏㄠˇ"}}});
        DWORD count = 0;
        std::uint32_t size = 0;
        std::vector<std::byte> payload(typo::maximum_payload);
        if (!WriteFile(raw, message->data(), static_cast<DWORD>(message->size()), &count, nullptr) ||
            !ReadFile(raw, &size, sizeof(size), &count, nullptr) || size > payload.size() ||
            !ReadFile(raw, payload.data(), size, &count, nullptr)) {
            return false;
        }
        const auto response = typo::decode_response(std::span(payload).first(size));
        return response && response->status != typo::Status::Unavailable;
    }

    const Paths& paths_;
    std::wstring name_;
    std::optional<Process> process_;
};

// ---- the input method ------------------------------------------------------------

// Stands in for the service; on the worker's thread, one request at a time.
class ModelEngine final : public tsf::IEngine {
public:
    explicit ModelEngine(typo::Engine& model) : model_(model) {}
    IAsyncAction ready() override { co_return; }
    IAsyncAction prefill(std::u16string) override { co_return; }
    IAsyncOperation<bool> predict(std::u16string context, std::vector<tsf::BopomofoPos>& padding) override {
        std::vector<typo::Entry> entries;
        for (const auto& item : padding) {
            entries.push_back({.fixed = item.chosen, .shown = item.chosen ? item.current32() : U'\0', .reading = {}});
            if (!item.chosen) entries.back().reading = item.to_bopomofo_string();
        }
        model_.convert(context, entries);
        for (std::size_t index = 0; index < padding.size(); ++index) {
            auto& item = padding[index];
            item.predicted = true;
            if (item.chosen) continue;
            std::erase(item.candidates, entries[index].shown);
            item.candidates.insert(item.candidates.begin(), entries[index].shown);
            if (item.candidates.size() == 1) item.choose_candidate(item.candidates.front());
        }
        co_return true;
    }
    IAsyncOperation<std::uint64_t> record_commit(tsf::CommitSample) override { co_return 1; }
    IAsyncAction discard_commit(std::uint64_t) override { co_return; }
    IAsyncOperation<std::uint8_t> toggle_input_mode() override { co_return std::uint8_t{0}; }
    IAsyncOperation<std::uint8_t> current_input_mode() override { co_return std::uint8_t{0}; }
    tsf::BackendState backend_state() const noexcept override { return tsf::BackendState::Connected; }
    void abort() noexcept override {}

private:
    typo::Engine& model_;
};

// A document that grants every edit at once, and shows hints like TextService.
class Host final : public tsf::CompositionHost {
public:
    explicit Host(std::wstring hint_pipe) : hints_(std::move(hint_pipe)) {}

    std::u16string preceding;
    std::optional<std::u16string> composition;
    std::u16string text;
    std::vector<tsf::CommitSample> samples;
    std::u16string hint;
    int shows = 0;
    Clock::time_point shown_at;

    bool run_edit(tsf::DocumentId, std::function<void()> edit) override {
        queue_.push_back(std::move(edit));
        if (editing_) return true;
        editing_ = true;
        while (!queue_.empty()) {
            const auto next = std::move(queue_.front());
            queue_.pop_front();
            next();
        }
        editing_ = false;
        return true;
    }
    void erase_before_caret(tsf::DocumentId) override {}
    std::u16string preceding_text(tsf::DocumentId, std::uint64_t) override { return preceding + text; }
    void render(tsf::DocumentId, std::uint64_t, const tsf::Rendering& rendering, const tsf::E2eTrace*) override {
        composition = rendering.text;
    }
    void commit(tsf::DocumentId, std::uint64_t) override {
        text += composition.value_or(u"");
        composition.reset();
    }
    void discard(tsf::DocumentId, std::uint64_t) override { composition.reset(); }
    void seal(tsf::DocumentId, std::uint64_t) override {
        sealed_ = composition.value_or(u"");
        composition.reset();
    }
    std::optional<std::u16string> sealed_text(tsf::DocumentId, std::uint64_t) override { return sealed_; }
    void write_sealed(tsf::DocumentId, std::uint64_t, const std::u16string& written) override { sealed_ = written; }
    void erase_before_sealed(tsf::DocumentId, std::uint64_t, std::size_t) override {}
    void release_sealed(tsf::DocumentId, std::uint64_t) override { text += std::exchange(sealed_, {}); }
    bool caret_after_sealed(tsf::DocumentId, std::uint64_t) override { return false; }
    void record_commit(tsf::DocumentId, std::uint64_t, tsf::CommitSample sample) override {
        samples.push_back(std::move(sample));
    }
    bool suggestions_allowed(tsf::DocumentId, std::uint64_t) override { return true; }
    bool show_hint(tsf::DocumentId, std::uint64_t, std::pair<std::size_t, std::size_t>,
                   const std::u16string& shown) override {
        if (!hints_.show({.left = 200, .top = 200, .bottom = 224, .text = shown})) return false;
        hint = shown;
        shown_at = Clock::now();
        ++shows;
        return true;
    }
    bool hint_visible() noexcept override { return hints_.visible(); }
    void hide_hint() noexcept override {
        hints_.hide();
        hint.clear();
    }

private:
    tsf::HintClient hints_;
    std::u16string sealed_;
    std::deque<std::function<void()>> queue_;
    bool editing_ = false;
};

// The user's side: the thread that gets the keys.
class Desk {
public:
    Desk(typo::Engine& model, const Companion& companion)
        : host(companion.hint_pipe()),
          dispatcher_(GetModuleHandleW(nullptr)),
          conversions_([&model] { return std::make_unique<ModelEngine>(model); },
                       [this](tsf::EngineWorker::UiTask task) { dispatcher_.post(std::move(task)); },
                       {.prediction = [this](tsf::ConversionResult result) { ime.on_conversion(std::move(result)); },
                        .input_mode_changed = {},
                        .backend_state_changed = {}}),
          suggestions_([this](tsf::TypoWorker::UiTask task) { dispatcher_.post(std::move(task)); },
                       [this](tsf::SuggestionResult result) { ime.on_suggestion(std::move(result)); },
                       {.pipe_name = companion.check_pipe()}),
          ime(host) {
        ime.set_backend(&conversions_);
        ime.set_suggestions(&suggestions_);
    }
    ~Desk() {
        ime.set_suggestions(nullptr);
        ime.set_backend(nullptr);
        dispatcher_.close();
    }

    Host host;
    // The slowest key since the last look, without the waiting in between.
    Clock::duration slowest_key{};
    Clock::time_point last_key;

private:
    tsf::UiDispatcher dispatcher_;
    tsf::EngineWorker conversions_;
    tsf::TypoWorker suggestions_;

public:
    tsf::CompositionController ime;

    void key(const std::function<void()>& action) {
        last_key = Clock::now();
        action();
        slowest_key = std::max(slowest_key, Clock::now() - last_key);
    }
    void type(std::u16string_view symbols, Clock::duration pause = 40ms) {
        for (std::size_t index = 0; index < symbols.size(); ++index) {
            if (index != 0) pump_for(pause);
            key([&] { ime.type_reading(document, symbols[index]); });
        }
    }
    void settle() {
        require(pump_until([&] { return ime.outstanding_conversions() == 0 && ime.buffer().ready_to_commit(); }, 10s),
                "the conversion does not finish");
    }
    std::u16string shown() const { return host.composition.value_or(u""); }
    bool wait_for_hint(Clock::duration limit) {
        return pump_until([&] { return ime.tab_available(document); }, limit);
    }
    void tab() {
        key([&] { ime.take_tab(document); });
        settle();
    }
    void enter() {
        key([&] { ime.enter(document); });
        require(pump_until([&] { return ime.sealed_count() == 0; }, 5s), "Enter does not finish");
    }
    void escape() {
        key([&] { ime.escape(document); });
    }
};

constexpr std::u16string_view mistyped = u"ㄨㄛˇㄇㄟˋㄧㄡˇㄑㄧㄢˊ";
constexpr std::u16string_view hint_text = u"妹有 → 沒有　Tab";

void type_mistyped(Desk& desk) {
    const int shows = desk.host.shows;
    desk.type(mistyped);
    require(desk.host.shows == shows, "a hint appeared while typing");
    desk.settle();
    require_text(desk.shown(), u"我妹有錢", "the mistyped sentence");
}

void require_hint(Desk& desk, const Companion& companion, const std::string& when) {
    require(desk.wait_for_hint(3s), when + ": no hint");
    require_text(desk.host.hint, hint_text, when + ": the hint");
    require(companion.window() != nullptr, when + ": confirmed, but there is no window");
}

void require_window_gone(const Companion& companion, const std::string& when) {
    require(pump_until([&] { return companion.window() == nullptr; }, 1s), when + ": the hint window stays");
}

// ---- the steps ---------------------------------------------------------------------

void takes_and_takes_back(Desk& desk, const Companion& companion) {
    type_mistyped(desk);
    require_hint(desk, companion, "the mistyped sentence");
    desk.tab();
    require_text(desk.shown(), u"我沒有錢", "after Tab");
    require_window_gone(companion, "after Tab");
    desk.tab();
    require_text(desk.shown(), u"我妹有錢", "after the second Tab");
    const int shows = desk.host.shows;
    pump_for(1500ms);
    require(desk.host.shows == shows && !desk.ime.tab_available(document) && !companion.window(),
            "a declined suggestion came back");
    desk.enter();
    require_text(desk.host.text, u"我妹有錢", "the declined sentence");

    // With that before it the same sentence would hardly look wrong again.
    desk.host.text.clear();
    type_mistyped(desk);
    require_hint(desk, companion, "the second sentence");
    desk.tab();
    desk.enter();
    require_text(desk.host.text, u"我沒有錢", "the corrected sentence");
    require(desk.host.samples.size() == 2 && desk.host.samples[0].input[1].reading == u"ㄇㄟˋ" &&
                desk.host.samples[1].input[1].reading == u"ㄇㄟˊ" && desk.host.samples[1].input[1].output == u"沒",
            "the training samples do not match what was typed and corrected");
    require_window_gone(companion, "after Enter");
    desk.host.text.clear();
    std::printf("e2e: Tab takes the suggestion and takes it back\n");
}

void measures_the_hint(Desk& desk, const Companion& companion) {
    std::vector<double> shown;
    std::vector<double> confirmed;
    std::vector<double> hidden;
    desk.slowest_key = {};
    for (int round = 0; round < 30; ++round) {
        type_mistyped(desk);
        require_hint(desk, companion, "round " + std::to_string(round));
        const auto now = Clock::now();
        shown.push_back(milliseconds(desk.host.shown_at - desk.last_key));
        confirmed.push_back(milliseconds(now - desk.last_key));
        desk.escape();
        const auto escaped = Clock::now();
        require_window_gone(companion, "after Escape");
        hidden.push_back(milliseconds(Clock::now() - escaped));
        pump_for(20ms);
    }
    const auto line = [](const char* what, std::vector<double> values) {
        std::ranges::sort(values);
        std::printf("e2e: %s: median %.1f ms, largest %.1f ms (%zu times)\n", what, values[values.size() / 2],
                    values.back(), values.size());
    };
    line("last key until the hint is requested", shown);
    line("last key until it is confirmed and Tab works", confirmed);
    line("Escape until the window is gone", hidden);
    std::printf("e2e: slowest key meanwhile: %.2f ms\n", milliseconds(desk.slowest_key));
}

void survives_the_companion(Desk& desk, Companion& companion) {
    // It is killed with its hint on the screen.
    type_mistyped(desk);
    require_hint(desk, companion, "before the companion is killed");
    desk.slowest_key = {};
    companion.kill();
    require(!desk.ime.tab_available(document), "Tab takes a hint that nobody can see");
    const auto before = desk.ime.buffer().revision();
    desk.tab();
    require(desk.ime.buffer().revision() == before, "Tab changed the text without a visible hint");
    desk.type(u"ㄇㄚ˙");
    desk.settle();
    const auto sentence = desk.shown();
    require(sentence.size() == 5, "typing stopped with the companion");
    const int shows = desk.host.shows;
    pump_for(1200ms);
    require(desk.host.shows == shows, "a hint without a companion");
    desk.enter();
    require_text(desk.host.text, sentence, "a sentence without a companion");
    desk.host.text.clear();
    for (int round = 0; round < 3; ++round) {
        type_mistyped(desk);
        pump_for(600ms);
        require(desk.host.shows == shows && !desk.ime.tab_available(document), "a hint without a companion");
        desk.escape();
    }
    std::printf("e2e: typing goes on without the companion; slowest key %.2f ms\n", milliseconds(desk.slowest_key));

    // Restarted, it is found again without anything being done about it.
    companion.start();
    const auto ready = companion.wait_until_ready();
    const auto start = Clock::now();
    int attempts = 0;
    do {
        ++attempts;
        require(Clock::now() - start < 15s, "no hint after the companion was restarted");
        if (attempts > 1) desk.escape();
        type_mistyped(desk);
    } while (!desk.wait_for_hint(900ms));
    require_text(desk.host.hint, hint_text, "the hint after the restart");
    std::printf("e2e: after a restart ready in %.0f ms, the hint is back %.0f ms later (sentence %d)\n",
                milliseconds(ready), milliseconds(Clock::now() - start), attempts);
    desk.tab();
    require_text(desk.shown(), u"我沒有錢", "Tab after the restart");
    desk.escape();

    // Killed while it works on a check, a little later each time.
    for (const auto delay : {345ms, 355ms, 365ms}) {
        pump_for(5s);  // the workers' pause between two connections
        type_mistyped(desk);
        pump_until([&] { return Clock::now() - desk.last_key >= delay; }, 1s);
        companion.kill();
        desk.type(u"ㄇㄚ˙");
        desk.settle();
        require(desk.shown().size() == 5, "typing stopped with a running check");
        pump_for(600ms);
        require(!desk.ime.tab_available(document), "Tab does something after the companion was killed");
        desk.escape();
        companion.start();
        companion.wait_until_ready();
    }
    pump_for(5s);
    type_mistyped(desk);
    require_hint(desk, companion, "after it was killed several times");
    desk.escape();
    std::printf("e2e: killed while checking three times\n");
}

// What was typed is never written anywhere.
void leaves_no_trace(const fs::path& data) {
    const std::u16string_view secret = u"有錢";
    const std::string narrow = utf8(secret);
    const std::string wide(reinterpret_cast<const char*>(secret.data()), secret.size() * sizeof(char16_t));
    int files = 0;
    for (const auto& entry : fs::recursive_directory_iterator(data)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream file(entry.path(), std::ios::binary);
        const std::string content(std::istreambuf_iterator<char>(file), {});
        require(!content.contains(narrow) && !content.contains(wide),
                "typed text was written to " + entry.path().filename().string());
        ++files;
    }
    require(files > 0, "the companion wrote nothing at all");
}

// ---- whole sentences (on request) ----------------------------------------------------

struct Sentence {
    std::u16string context;
    std::u16string text;
    std::vector<std::u16string> readings;  // "=" stays as it is in text
};

std::vector<Sentence> read_sentences(const fs::path& file) {
    const auto wide = [](const std::string& text) {
        std::u16string out;
        utf8::utf8to16(text.begin(), text.end(), std::back_inserter(out));
        return out;
    };
    std::vector<Sentence> sentences;
    std::ifstream input(file, std::ios::binary);
    for (std::string line; std::getline(input, line);) {
        if (line.ends_with('\r')) line.pop_back();
        std::vector<std::string> fields;
        std::istringstream columns(line);
        for (std::string field; std::getline(columns, field, '\t');) fields.push_back(field);
        if (fields.size() != 4) continue;
        Sentence sentence{.context = wide(fields[1]), .text = wide(fields[2])};
        std::istringstream readings(fields[3]);
        for (std::string reading; readings >> reading;) {
            auto symbols = wide(reading);
            // The first tone is a space on the keyboard and in the frontend.
            if (reading != "=" && !std::u16string_view(u"ˊˇˋ˙").contains(symbols.back())) symbols += u' ';
            sentence.readings.push_back(std::move(symbols));
        }
        if (sentence.readings.size() == sentence.text.size()) sentences.push_back(std::move(sentence));
    }
    return sentences;
}

// Types each sentence as it is and with one wrong tone, and takes every hint.
void types_sentences(typo::Engine& model, Desk& desk, const Paths& paths) {
    const auto type = [&](const Sentence& sentence) {
        desk.host.preceding = sentence.context;
        desk.host.text.clear();
        for (std::size_t index = 0; index < sentence.readings.size(); ++index) {
            if (sentence.readings[index] == u"=") {
                desk.key([&] { desk.ime.type_text(document, std::u16string_view(sentence.text).substr(index, 1)); });
            } else {
                desk.type(sentence.readings[index], 0ms);
            }
        }
        desk.settle();
    };
    int right = 0, right_quiet = 0, wrong = 0, fixed = 0, missed = 0, other = 0;
    std::vector<double> waits;
    auto sentences = read_sentences(paths.sentences);
    if (sentences.size() > paths.sentence_count) sentences.resize(paths.sentence_count);
    for (std::size_t number = 0; number < sentences.size(); ++number) {
        auto& sentence = sentences[number];
        type(sentence);
        // Where the model itself is wrong, nothing can be said about hints.
        if (desk.shown() != sentence.text) {
            desk.escape();
            continue;
        }
        ++right;
        if (!desk.wait_for_hint(900ms)) ++right_quiet;
        else std::printf("e2e: unwanted: %s\n", utf8(desk.host.hint).c_str());
        desk.escape();

        // A syllable from the middle, and its first other tone.
        std::optional<std::u16string> other_tone;
        std::size_t index = (number * 7) % sentence.readings.size();
        for (std::size_t tried = 0; tried < sentence.readings.size() && !other_tone; ++tried) {
            if (tried != 0) index = (index + 1) % sentence.readings.size();
            if (sentence.readings[index] == u"=") continue;
            for (const auto& similar : model.similar(sentence.readings[index])) {
                if (similar.kind != typo::Similarity::Tone) continue;
                other_tone = similar.reading;
                break;
            }
        }
        if (!other_tone) continue;
        auto mistake = sentence;
        mistake.readings[index] = *other_tone;
        type(mistake);
        ++wrong;
        if (!desk.wait_for_hint(900ms)) {
            ++missed;
        } else {
            waits.push_back(milliseconds(Clock::now() - desk.last_key));
            const auto hint = desk.host.hint;
            desk.tab();
            if (desk.shown() == sentence.text) ++fixed;
            else {
                ++other;
                std::printf("e2e: %s: \"%s\" instead of \"%s\"\n", utf8(hint).c_str(), utf8(desk.shown()).c_str(),
                            utf8(sentence.text).c_str());
            }
        }
        desk.escape();
    }
    desk.host.preceding.clear();
    desk.host.text.clear();
    std::ranges::sort(waits);
    std::printf("e2e: %zu sentences: %d converted right, %d of them without a hint; with one wrong tone: %d typed, "
                "%d fixed by Tab, %d not noticed, %d became something else; hint after %.0f ms (median)\n",
                sentences.size(), right, right_quiet, wrong, fixed, missed, other,
                waits.empty() ? 0.0 : waits[waits.size() / 2]);
}

int run(const Paths& paths) {
    std::error_code ignored;
    fs::remove_all(paths.data, ignored);
    fs::create_directories(paths.data);
    typo::Engine model({.model = paths.model, .tables = paths.tables, .libraries = paths.libraries,
                        .pipeline_cache = paths.data / L"vulkan-cache"});
    model.warm_up();

    Companion companion(paths);
    companion.start();
    std::printf("e2e: the companion is ready after %.0f ms\n", milliseconds(companion.wait_until_ready()));
    {
        Desk desk(model, companion);
        takes_and_takes_back(desk, companion);
        measures_the_hint(desk, companion);
        if (!paths.sentences.empty()) types_sentences(model, desk, paths);
        survives_the_companion(desk, companion);
        // Leaves with a hint on the screen.
        type_mistyped(desk);
        require_hint(desk, companion, "the last sentence");
    }
    require_window_gone(companion, "after the input method is gone");
    std::fflush(stdout);
    for (const auto& program : paths.text_service_tests) {
        const Process tests(program, {L"--companion", companion.check_pipe(), companion.hint_pipe()});
        require(tests.wait(60'000) == 0, program.string() + " failed");
        std::printf("e2e: passed with the companion: %s\n", program.string().c_str());
    }
    companion.quit();
    leaves_no_trace(paths.data);
    std::printf("e2e: ok\n");
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Paths paths;
    for (int index = 1; index + 1 < argc; index += 2) {
        const std::wstring_view name = argv[index];
        const wchar_t* value = argv[index + 1];
        if (name == L"--companion") paths.companion = value;
        else if (name == L"--model") paths.model = value;
        else if (name == L"--tables") paths.tables = value;
        else if (name == L"--libraries") paths.libraries = value;
        else if (name == L"--data") paths.data = value;
        else if (name == L"--text-service-tests") paths.text_service_tests.emplace_back(value);
        else if (name == L"--sentences") paths.sentences = value;
        else if (name == L"--count") paths.sentence_count = std::wcstoul(value, nullptr, 10);
        else return 2;
    }
    if (argc % 2 == 0 || paths.companion.empty() || paths.model.empty() || paths.tables.empty() ||
        paths.libraries.empty() || paths.data.empty()) {
        return 2;
    }
    SetConsoleOutputCP(CP_UTF8);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    try {
        return run(paths);
    } catch (const std::exception& error) {
        std::fflush(stdout);
        std::fprintf(stderr, "e2e: %s\n", error.what());
        return 1;
    }
}
