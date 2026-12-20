#include "test.hpp"

#include "pipe_server.hpp"

#include <cstring>
#include <cstdio>

namespace test {
namespace {

// The server with a model host and a fake model behind it.
struct Fixture {
    explicit Fixture(PipeServer::Options options = {}, const std::function<void(FakeControl&)>& prepare = {}) : log(directory.path) {
        if (prepare) prepare(control);
        host.emplace(control.factory(), ModelHost::Config{}, log, nullptr, ModelHost::Timing{});
        options.pipe_name = pipe;
        server.emplace(std::move(options),
                       [this](Request request, Reply reply) { host->submit(std::move(request), std::move(reply)); }, log);
    }
    bool ready() {
        return eventually([&] { return host->status().state == HostState::Ready; });
    }
    bool serves() {
        TestClient client(pipe);
        const auto response = client.ask(sample_request(9));
        return response && response->id == 9 && response->suggestion == sample_suggestion();
    }

    Directory directory;
    const std::wstring pipe = L"\\\\.\\pipe\\" + unique_name();
    Log log;
    FakeControl control;
    std::optional<ModelHost> host;
    std::optional<PipeServer> server;
};

std::vector<std::byte> message_with_size(std::uint32_t size, std::size_t content) {
    std::vector<std::byte> bytes(sizeof(size) + content, std::byte{0x41});
    std::memcpy(bytes.data(), &size, sizeof(size));
    return bytes;
}

DWORD handle_count() {
    DWORD count = 0;
    GetProcessHandleCount(GetCurrentProcess(), &count);
    return count;
}

void lower_integrity() {
    HANDLE raw = nullptr;
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &raw));
    const llavon::ipc::detail::UniqueHandle original(raw);
    CHECK(DuplicateTokenEx(original.get(), TOKEN_QUERY | TOKEN_ADJUST_DEFAULT | TOKEN_IMPERSONATE, nullptr, SecurityImpersonation,
                           TokenImpersonation, &raw));
    const llavon::ipc::detail::UniqueHandle token(raw);
    PSID sid = nullptr;
    CHECK(ConvertStringSidToSidW(L"S-1-16-4096", &sid));
    TOKEN_MANDATORY_LABEL label{{sid, SE_GROUP_INTEGRITY}};
    CHECK(SetTokenInformation(token.get(), TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(sid)));
    LocalFree(sid);
    CHECK(SetThreadToken(nullptr, token.get()));
}

}  // namespace

void server_tests() {
    section("many clients at once");
    {
        Fixture test;
        CHECK(test.ready());
        std::atomic<int> good = 0;
        std::vector<std::jthread> threads;
        for (std::uint64_t thread = 1; thread <= 16; ++thread) {
            threads.emplace_back([&, thread] {
                TestClient client(test.pipe);
                for (std::uint64_t index = 0; index < 200; ++index) {
                    auto request = sample_request(thread << 32 | index);
                    if (index % 2) request.entries.pop_back();
                    const auto response = client.ask(request);
                    const auto expected = index % 2 ? std::nullopt : std::optional(sample_suggestion());
                    if (response && response->id == request.id && response->suggestion == expected) ++good;
                }
            });
        }
        threads.clear();
        CHECK(good == 16 * 200);
        CHECK(test.control.checks == 16 * 200 && !test.control.overlapped);
    }

    section("128 clients, not 129");
    {
        Fixture test;
        CHECK(test.ready());
        std::vector<std::unique_ptr<TestClient>> clients;
        for (int index = 0; index < 128; ++index) clients.push_back(std::make_unique<TestClient>(test.pipe));
        int good = 0;
        for (const auto& client : clients) good += client->ask(sample_request(1)).has_value();
        CHECK(good == 128);
        for (int round = 0; round < 5; ++round) {
            TestClient one_too_many(test.pipe);
            CHECK(one_too_many.connected() && one_too_many.closed());
            CHECK(!one_too_many.ask(sample_request(1)));
        }
        clients[17]->leave();
        CHECK(eventually([&] { return test.serves(); }));
        good = 0;
        for (const auto& client : clients) good += client->connected() && client->ask(sample_request(1)).has_value();
        CHECK(good == 127);
    }

    section("a message must be finished, silence is fine");
    {
        Fixture test({.message_timeout = 1500ms});
        CHECK(test.ready());
        const auto message = encode(sample_request(1)).value();
        TestClient silent(test.pipe);
        TestClient in_size(test.pipe);
        TestClient in_payload(test.pipe);
        TestClient slow(test.pipe);
        CHECK(in_size.send(std::span(message).first(2)));
        CHECK(in_payload.send(std::span(message).first(20)));
        const auto start = Clock::now();
        CHECK(test.serves());
        CHECK(elapsed_ms(start) < 1000);
        CHECK(in_size.closed() && in_payload.closed());
        CHECK(elapsed_ms(start) >= 1300 && elapsed_ms(start) < 4000);
        // Byte by byte is slow, but within the time.
        for (const auto& byte : message) CHECK(slow.send(std::span(&byte, 1)));
        CHECK(slow.receive().has_value());
        Sleep(2000);
        CHECK(silent.ask(sample_request(1)) && slow.ask(sample_request(1)));
    }

    section("invalid messages only cost their sender the connection");
    {
        Fixture test;
        CHECK(test.ready());
        TestClient bystander(test.pipe);
        CHECK(bystander.ask(sample_request(1)).has_value());
        const auto rejected = [&](const std::vector<std::byte>& bytes) {
            TestClient client(test.pipe);
            return client.send(bytes) && client.closed(2000ms);
        };
        CHECK(rejected(message_with_size(0, 0)));
        CHECK(rejected(message_with_size(maximum_payload + 1, 0)));
        CHECK(rejected(message_with_size(0xFFFFFFFF, 100)));
        CHECK(rejected(message_with_size(1, 1)));
        CHECK(rejected(message_with_size(maximum_payload, maximum_payload)));
        CHECK(rejected(encode(Response{1, Status::Nothing, std::nullopt}).value()));
        auto future = encode(sample_request(1)).value();
        future[8] = std::byte{2};
        CHECK(rejected(future));
        CHECK(bystander.ask(sample_request(2)).has_value());

        std::mt19937 random(5);
        const auto valid_message = encode(sample_request(1)).value();
        for (int round = 0; round < 1500; ++round) {
            auto bytes = valid_message;
            for (auto flips = 1 + random() % 4; flips != 0; --flips) bytes[random() % bytes.size()] = static_cast<std::byte>(random());
            bytes.resize(random() % 2 ? bytes.size() : random() % (bytes.size() + 1));
            TestClient client(test.pipe);
            if (!bytes.empty()) client.send(bytes);
        }
        CHECK(bystander.ask(sample_request(3)).has_value());
        CHECK(test.serves());
        // Reported, but not once per message.
        const auto log = read_file(test.directory.path / L"log.txt");
        const auto first = log.find("invalid message");
        CHECK(first != std::string::npos && log.find("invalid message", first + 1) == std::string::npos);
    }

    section("clients that leave during and before their check");
    {
        Fixture test;
        CHECK(test.ready());
        test.control.hold_check = true;
        TestClient leaves(test.pipe);
        CHECK(leaves.send(sample_request(1)));
        CHECK(eventually([&] { return test.control.running == 1; }));
        TestClient queued(test.pipe);
        CHECK(queued.send(sample_request(2)));
        TestClient stays(test.pipe);
        CHECK(stays.send(sample_request(3)));
        Sleep(50);
        leaves.leave();
        queued.leave();
        Sleep(50);
        test.control.hold_check = false;
        const auto response = stays.receive();
        CHECK(response && response->id == 3);
        CHECK(test.control.checks == 2);
        CHECK(test.serves());
    }

    section("a checker that throws");
    {
        Fixture test;
        CHECK(test.ready());
        TestClient client(test.pipe);
        test.control.fail_check_gpu = true;
        const auto response = client.ask(sample_request(1));
        CHECK(response && response->status == Status::Unavailable && response->id == 1);
        CHECK(eventually([&] { const auto next = client.ask(sample_request(2)); return next && next->status == Status::Suggested; }));
    }

    section("unavailable while loading");
    {
        Fixture test({}, [](FakeControl& control) { control.hold_load = true; });
        std::vector<std::unique_ptr<TestClient>> clients;
        for (int index = 0; index < 20; ++index) clients.push_back(std::make_unique<TestClient>(test.pipe));
        const auto start = Clock::now();
        for (const auto& client : clients) {
            const auto response = client->ask(sample_request(1));
            CHECK(response && response->status == Status::Unavailable);
        }
        CHECK(elapsed_ms(start) < 2000);
        test.control.hold_load = false;
        CHECK(test.ready());
        CHECK(clients[0]->ask(sample_request(1))->status == Status::Suggested);
    }

    section("a client that never reads");
    {
        Fixture test({.message_timeout = 300ms});
        CHECK(test.ready());
        TestClient greedy(test.pipe);
        const auto message = encode(sample_request(1)).value();
        int sent = 0;
        while (sent < 20'000 && greedy.send(message, 2000ms)) ++sent;
        CHECK(sent < 20'000);
        CHECK(eventually([&] { return !greedy.send(message, 100ms); }));
        CHECK(test.serves());
    }

    section("handlers that fail or answer by themselves");
    {
        const Directory directory;
        Log log(directory.path);
        const auto pipe = L"\\\\.\\pipe\\" + unique_name();
        PipeServer server({.pipe_name = pipe}, [](Request request, const Reply& reply) {
            if (request.id == 1) throw std::runtime_error("handler");
            // Not encodable, and with the wrong id.
            reply(Response{5, Status::Suggested, std::nullopt});
        }, log);
        TestClient client(pipe);
        for (std::uint64_t id = 1; id <= 4; ++id) {
            const auto response = client.ask(sample_request(id));
            CHECK(response && response->id == id && response->status == Status::Unavailable);
        }
    }

    section("a sandboxed client");
    {
        Fixture test;
        CHECK(test.ready());
        std::jthread([&] {
            lower_integrity();
            CHECK(test.serves());
        }).join();
    }

    section("the name is taken at first");
    {
        const Directory directory;
        Log log(directory.path);
        const auto pipe = L"\\\\.\\pipe\\" + unique_name();
        const auto answer = [](Request request, const Reply& reply) { reply(Response{request.id, Status::Nothing, std::nullopt}); };
        std::optional<PipeServer> first(std::in_place, PipeServer::Options{.pipe_name = pipe}, answer, log);
        CHECK(TestClient(pipe).ask(sample_request(1)).has_value());
        PipeServer second({.pipe_name = pipe}, answer, log);
        Sleep(100);
        CHECK(TestClient(pipe).ask(sample_request(1)).has_value());
        first.reset();
        CHECK(TestClient(pipe).ask(sample_request(1)).has_value());
        CHECK(read_file(directory.path / L"log.txt").find("the pipe is not available") != std::string::npos);
    }

    section("thousands of connections leave nothing behind");
    {
        Fixture test;
        CHECK(test.ready());
        const auto visit = [&](int count) {
            const auto message = encode(sample_request(1)).value();
            int good = 0;
            for (int index = 0; index < count; ++index) {
                TestClient client(test.pipe);
                if (index % 3 == 0) good += client.ask(sample_request(1)).has_value();
                if (index % 3 == 1) good += client.send(std::span(message).first(7));
                if (index % 3 == 2) good += client.connected();
            }
            return good;
        };
        CHECK(visit(100) == 100);
        Sleep(100);
        const auto before = handle_count();
        const auto start = Clock::now();
        CHECK(visit(4000) == 4000);
        const auto took = elapsed_ms(start);
        CHECK(eventually([&] { return handle_count() <= before + 2; }));
        std::printf("  4000 connections in %lld ms, handles %lu -> %lu\n", took, before, handle_count());
    }

    section("shutdown in every state");
    for (const bool hold_load : {false, true}) {
        Fixture test({}, [&](FakeControl& control) { control.hold_load = hold_load; });
        if (!hold_load) CHECK(test.ready());
        std::vector<std::unique_ptr<TestClient>> idle;
        for (int index = 0; index < 100; ++index) idle.push_back(std::make_unique<TestClient>(test.pipe));
        TestClient half(test.pipe);
        const auto message = encode(sample_request(1)).value();
        CHECK(half.send(std::span(message).first(message.size() - 1)));
        test.control.hold_check = true;
        TestClient checking(test.pipe);
        TestClient queued(test.pipe);
        if (!hold_load) {
            CHECK(checking.send(sample_request(1)));
            CHECK(eventually([&] { return test.control.running == 1; }));
            CHECK(queued.send(sample_request(2)));
        }
        Sleep(20);
        auto start = Clock::now();
        test.server->stop();
        const auto took = elapsed_ms(start);
        CHECK(took < 1000);
        CHECK(half.closed(100ms) && checking.closed(100ms) && queued.closed(100ms));
        int left = 0;
        for (const auto& client : idle) left += !client->closed(100ms);
        CHECK(left == 0);
        CHECK(!TestClient(test.pipe, 0ms).connected());
        // The answer comes after the server has gone.
        test.server.reset();
        CHECK(!test.host->stop(10ms));
        test.control.hold_check = test.control.hold_load = false;
        start = Clock::now();
        CHECK(test.host->stop(2000ms));
        std::printf("  server stopped in %lld ms, host in %lld ms\n", took, elapsed_ms(start));
    }

    section("starting and stopping under fire");
    {
        const Directory directory;
        Log log(directory.path);
        const auto pipe = L"\\\\.\\pipe\\" + unique_name();
        std::atomic<bool> done = false;
        std::vector<std::jthread> threads;
        for (int thread = 0; thread < 4; ++thread) {
            threads.emplace_back([&] {
                while (!done) {
                    TestClient client(pipe, 100ms);
                    if (client.connected()) client.send(sample_request(1), 1000ms);
                }
            });
        }
        long long slowest = 0;
        for (int round = 0; round < 100; ++round) {
            PipeServer server({.pipe_name = pipe}, [](Request request, const Reply& reply) {
                reply(Response{request.id, Status::Nothing, std::nullopt});
            }, log);
            Sleep(round % 4);
            const auto start = Clock::now();
            server.stop();
            slowest = std::max(slowest, elapsed_ms(start));
        }
        done = true;
        threads.clear();
        CHECK(slowest < 1000);
        std::printf("  slowest of 100 stops: %lld ms\n", slowest);
    }
}

}  // namespace test
