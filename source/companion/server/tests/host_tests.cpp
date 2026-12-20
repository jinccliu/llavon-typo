#include "test.hpp"

#include <condition_variable>

namespace test {
namespace {

// A host with a fake model and a clock that only moves when told to.
struct Fixture {
    explicit Fixture(ModelHost::Config config = {}, const std::function<void(FakeControl&)>& prepare = {})
        : log(directory.path) {
        if (prepare) prepare(control);
        host.emplace(control.factory(), config, log, [this] { ++changes; },
                     ModelHost::Timing{.idle = 15min, .retry = 1min, .now = clock.function()});
    }
    bool reaches(HostState state) {
        return eventually([&] { return host->status().state == state; });
    }
    Status ask(std::uint64_t id = 1) {
        std::mutex mutex;
        std::condition_variable condition;
        std::optional<Response> response;
        host->submit(sample_request(id), [&](Response answer) {
            std::lock_guard lock(mutex);
            CHECK(!response);
            CHECK(answer.id == id);
            CHECK(answer.suggestion.has_value() == (answer.status == Status::Suggested));
            response = std::move(answer);
            condition.notify_all();
        });
        std::unique_lock lock(mutex);
        CHECK(condition.wait_for(lock, 10s, [&] { return response.has_value(); }));
        return response->status;
    }
    void advance(Clock::duration by) {
        clock.advance(by);
        host->wake();
    }
    // Long enough for a wrong reaction to show.
    static void settle() { Sleep(30); }

    Directory directory;
    Log log;
    FakeControl control;
    FakeClock clock;
    std::atomic<int> changes = 0;
    std::optional<ModelHost> host;
};

}  // namespace

void host_tests() {
    section("unavailable while loading, then ready");
    {
        Fixture test({}, [](FakeControl& control) { control.hold_load = true; });
        CHECK(test.host->status().state == HostState::Loading);
        const auto start = Clock::now();
        CHECK(test.ask() == Status::Unavailable);
        CHECK(elapsed_ms(start) < 1000);
        CHECK(eventually([&] { return test.control.created == 1; }));
        test.control.hold_load = false;
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.host->status().device.name == "Fake GPU");
        CHECK(test.ask(77) == Status::Suggested);
        CHECK(test.control.created == 1 && test.changes > 0);
    }

    section("released when idle, loaded again on demand");
    {
        Fixture test;
        CHECK(test.reaches(HostState::Ready));
        test.advance(14min);
        CHECK(test.ask() == Status::Suggested);
        test.advance(14min);
        Fixture::settle();
        CHECK(test.host->status().state == HostState::Ready && test.control.alive == 1);
        test.advance(1min);
        CHECK(test.reaches(HostState::Idle));
        CHECK(eventually([&] { return test.control.alive == 0; }));
        // Nothing happens by itself.
        test.advance(60min);
        Fixture::settle();
        CHECK(test.control.created == 1 && test.host->status().state == HostState::Idle);
        CHECK(test.ask() == Status::Unavailable);
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.ask() == Status::Suggested);
        CHECK(test.control.created == 2 && test.control.alive == 1);
        // Time spent loading does not count as idle.
        test.advance(15min);
        CHECK(test.reaches(HostState::Idle));
    }

    section("a failed load is retried once a minute at most");
    {
        Fixture test({}, [](FakeControl& control) { control.fail_load_gpu = control.fail_load_cpu = true; });
        CHECK(test.reaches(HostState::Failed));
        CHECK(test.control.created == 2 && test.control.created_for_cpu == 1);
        for (int round = 0; round < 50; ++round) CHECK(test.ask() == Status::Unavailable);
        test.advance(59s);
        Fixture::settle();
        CHECK(test.control.created == 2);
        test.advance(1s);
        CHECK(eventually([&] { return test.control.created == 4; }));
        CHECK(test.reaches(HostState::Failed));
        // Without a request there is no reason to try again.
        test.advance(10min);
        Fixture::settle();
        CHECK(test.control.created == 4);
        test.control.fail_load_gpu = false;
        CHECK(test.ask() == Status::Unavailable);
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.ask() == Status::Suggested);
    }

    section("the GPU fails while loading");
    {
        Fixture test({}, [](FakeControl& control) { control.fail_load_gpu = true; });
        CHECK(test.reaches(HostState::Ready));
        CHECK(!test.host->status().device.gpu);
        CHECK(test.control.created == 2 && test.control.created_for_cpu == 1);
        CHECK(test.ask() == Status::Suggested);
    }

    section("the GPU fails during a check");
    {
        Fixture test;
        CHECK(test.reaches(HostState::Ready));
        test.control.fail_check_gpu = true;
        CHECK(test.ask() == Status::Unavailable);
        CHECK(eventually([&] { return test.host->status().state == HostState::Ready && !test.host->status().device.gpu; }));
        CHECK(test.ask() == Status::Suggested);
        CHECK(test.control.created == 2 && test.control.created_for_cpu == 1 && test.control.alive == 1);
        // After a rest the preferred device is tried again.
        test.control.fail_check_gpu = false;
        test.advance(15min);
        CHECK(test.reaches(HostState::Idle));
        CHECK(test.ask() == Status::Unavailable);
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.host->status().device.gpu);
    }

    section("a check fails on the CPU");
    {
        Fixture test({.cpu_only = true});
        CHECK(test.reaches(HostState::Ready));
        CHECK(!test.host->status().device.gpu);
        test.control.fail_check_cpu = true;
        CHECK(test.ask() == Status::Unavailable);
        CHECK(test.reaches(HostState::Failed));
        test.control.fail_check_cpu = false;
        CHECK(test.ask() == Status::Unavailable);
        Fixture::settle();
        CHECK(test.control.created == 1 && test.control.alive == 0);
        test.advance(1min);
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.ask() == Status::Suggested);
        // What was typed must not be in the log, whatever the backend says.
        const auto log = read_file(test.directory.path / L"log.txt");
        CHECK(log.find("check failed on CPU") != std::string::npos);
        CHECK(log.find("SECRET") == std::string::npos && log.find("6628") == std::string::npos);
    }

    section("settings");
    {
        Fixture test({.enabled = false});
        Fixture::settle();
        CHECK(test.host->status().state == HostState::Off);
        CHECK(test.ask() == Status::Unavailable);
        Fixture::settle();
        CHECK(test.control.created == 0);
        test.host->configure({.enabled = true, .thresholds = {.margin = 3.0f}});
        CHECK(test.reaches(HostState::Ready));
        CHECK(test.ask() == Status::Suggested);
        CHECK(test.control.margin == 3.0f);
        test.host->configure({.enabled = true, .thresholds = {.margin = 9.0f}});
        CHECK(test.ask() == Status::Suggested);
        CHECK(test.control.margin == 9.0f && test.control.created == 1);
        test.host->configure({.enabled = true, .cpu_only = true});
        CHECK(test.host->status().state == HostState::Loading);
        CHECK(eventually([&] { return test.host->status().state == HostState::Ready && !test.host->status().device.gpu; }));
        CHECK(test.control.alive == 1);
        test.host->configure({.enabled = false});
        CHECK(test.host->status().state == HostState::Off);
        CHECK(test.ask() == Status::Unavailable);
        CHECK(eventually([&] { return test.control.alive == 0; }));
        // A failure must not keep the user from trying something else.
        test.control.fail_load_gpu = test.control.fail_load_cpu = true;
        test.host->configure({.enabled = true});
        CHECK(test.reaches(HostState::Failed));
        test.control.fail_load_gpu = false;
        test.host->configure({.enabled = false});
        test.host->configure({.enabled = true});
        CHECK(test.reaches(HostState::Ready));
    }

    section("switched off while loading");
    {
        Fixture test({}, [](FakeControl& control) { control.hold_load = true; });
        CHECK(eventually([&] { return test.control.created == 1; }));
        test.host->configure({.enabled = false});
        test.control.hold_load = false;
        CHECK(eventually([&] { return test.control.alive == 0; }));
        Fixture::settle();
        CHECK(test.host->status().state == HostState::Off && test.control.alive == 0);
    }

    section("nonsense from the checker");
    {
        Fixture test;
        CHECK(test.reaches(HostState::Ready));
        test.control.inconsistent = true;
        CHECK(test.ask() == Status::Unavailable);
        test.control.inconsistent = false;
        CHECK(test.ask() == Status::Suggested);
        CHECK(test.control.created == 1);
    }

    section("stopping during a check");
    {
        Fixture test;
        CHECK(test.reaches(HostState::Ready));
        test.control.hold_check = true;
        std::atomic<int> answers = 0;
        for (int index = 0; index < 5; ++index) test.host->submit(sample_request(1), [&](Response) { ++answers; });
        CHECK(eventually([&] { return test.control.running == 1; }));
        CHECK(!test.host->stop(20ms));
        CHECK(test.ask() == Status::Unavailable);
        test.control.hold_check = false;
        CHECK(test.host->stop(2000ms));
        CHECK(answers == 5 && test.control.checks == 1 && test.control.alive == 0);
        CHECK(test.host->stop(0ms));
    }

    section("everything at once");
    {
        Fixture test;
        std::atomic<int> answers = 0;
        std::atomic<bool> done = false;
        std::vector<std::jthread> threads;
        for (int thread = 0; thread < 4; ++thread) {
            threads.emplace_back([&] {
                for (int index = 0; index < 2000; ++index) test.host->submit(sample_request(1), [&](Response) { ++answers; });
            });
        }
        std::jthread settings([&] {
            for (int round = 0; !done; ++round) {
                test.host->configure({.enabled = round % 3 != 0, .cpu_only = round % 2 != 0});
                test.advance(round % 5 == 0 ? Clock::duration(16min) : Clock::duration(1s));
                test.control.fail_check_gpu = round % 7 == 0;
                test.control.fail_load_cpu = round % 11 == 0;
                (void)test.host->status();
                std::this_thread::yield();
            }
        });
        threads.clear();
        CHECK(eventually([&] { return answers == 8000; }));
        done = true;
        settings.join();
        test.control.fail_check_gpu = test.control.fail_load_cpu = false;
        test.host->configure({.enabled = false});
        test.host->configure({.enabled = true});
        CHECK(eventually([&] { return test.ask() == Status::Suggested; }));
        CHECK(!test.control.overlapped);
        test.host.reset();
        CHECK(answers == 8000 && test.control.alive == 0);
    }
}

}  // namespace test
