#include "test.hpp"

#include "settings.hpp"

#include <fstream>

namespace test {

void settings_tests() {
    section("settings: every value survives");
    const Directory directory;
    const auto file = directory.path / L"settings.ini";
    CHECK(load_settings(file) == Settings{});
    for (const bool enabled : {false, true}) {
        for (const auto sensitivity : {Sensitivity::Careful, Sensitivity::Normal, Sensitivity::Eager}) {
            for (const bool cpu : {false, true}) {
                const Settings settings{enabled, sensitivity, cpu};
                CHECK(parse_settings(format_settings(settings)) == settings);
                CHECK(save_settings(file, settings));
                CHECK(load_settings(file) == settings);
            }
        }
    }
    CHECK(std::distance(std::filesystem::directory_iterator(directory.path), {}) == 1);
    CHECK(!save_settings(directory.path / L"missing" / L"settings.ini", {}));

    section("settings: broken files");
    CHECK(parse_settings("") == Settings{});
    CHECK(parse_settings("[typo]\nenabled=maybe\nsensitivity=\ndevice=gpu7\nnonsense\n=\n") == Settings{});
    CHECK(parse_settings("enabled=0\n[other]\nenabled=0\n") == Settings{});
    CHECK(parse_settings("\xEF\xBB\xBF; comment\r\n [Typo] \r\n Enabled = 0 \r\nSENSITIVITY=Eager\r\ndevice = CPU") ==
          Settings{false, Sensitivity::Eager, true});
    CHECK(parse_settings("[typo]\nsensitivity=careful\nenabled=2") == Settings{true, Sensitivity::Careful, false});
    CHECK(parse_settings(std::string(100'000, '[')) == Settings{});
    std::mt19937 random(1);
    const auto valid_text = format_settings({false, Sensitivity::Eager, true});
    for (int round = 0; round < 20'000; ++round) {
        auto text = valid_text;
        text[random() % text.size()] = static_cast<char>(random());
        text.resize(random() % (text.size() + 1));
        const auto settings = parse_settings(text);
        CHECK(settings.sensitivity <= Sensitivity::Eager);
    }

    section("thresholds");
    CHECK(thresholds(Sensitivity::Careful).margin > thresholds(Sensitivity::Normal).margin);
    CHECK(thresholds(Sensitivity::Normal).margin > thresholds(Sensitivity::Eager).margin);
    CHECK(thresholds(Sensitivity::Normal).margin == Thresholds{}.margin);
    CHECK(thresholds(Sensitivity::Careful).same > thresholds(Sensitivity::Normal).same);
    CHECK(thresholds(Sensitivity::Normal).same > thresholds(Sensitivity::Eager).same);
    CHECK(thresholds(Sensitivity::Normal).same == Thresholds{}.same);

    section("log: bounded and line by line");
    Log log(directory.path);
    log.write("first\nsecond");
    CHECK(read_file(directory.path / L"log.txt").find("first second\r\n") != std::string::npos);
    const std::string filler(5000, 'x');
    std::vector<std::jthread> threads;
    for (int thread = 0; thread < 4; ++thread) {
        threads.emplace_back([&] { for (int line = 0; line < 200; ++line) log.write(filler); });
    }
    threads.clear();
    const auto current = std::filesystem::file_size(directory.path / L"log.txt");
    const auto older = std::filesystem::file_size(directory.path / L"log.old.txt");
    CHECK(current <= Log::maximum_file && older <= Log::maximum_file);
    CHECK(older > Log::maximum_file / 2);
    CHECK(current + older <= 256 * 1024);
    Log(directory.path / L"missing").write("nowhere to go");
}

}  // namespace test
