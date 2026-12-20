#include "test.hpp"

namespace test {
namespace {

std::span<const std::byte> payload_of(const std::vector<std::byte>& message) { return std::span(message).subspan(4); }

char32_t random_scalar(std::mt19937& random) {
    for (;;) {
        const auto value = static_cast<char32_t>(random() % 2 ? 0x4E00 + random() % 0x5000 : random() % 0x110000);
        if (valid_scalar(value)) return value;
    }
}

std::u16string random_reading(std::mt19937& random) {
    constexpr std::u16string_view tones = u" ˊˇˋ˙";
    std::u16string reading;
    const bool tone = random() % 4 != 0;
    const auto symbols = 1 + random() % (tone ? 3 : 4);
    for (unsigned index = 0; index < symbols; ++index) reading += static_cast<char16_t>(0x3105 + random() % 37);
    if (tone) reading += tones[random() % tones.size()];
    return reading;
}

Request random_request(std::mt19937& random) {
    Request request;
    request.id = static_cast<std::uint64_t>(random()) << 32 | random();
    const auto length = random() % 8 == 0 ? maximum_context : random() % 40;
    for (unsigned index = 0; index < length; ++index) request.context += static_cast<char16_t>(random());
    const auto count = random() % 8 == 0 ? maximum_entries : 1 + random() % 12;
    for (unsigned index = 0; index < count; ++index) {
        Entry entry{random() % 3 == 0, random_scalar(random), {}};
        if (!entry.fixed) entry.reading = random_reading(random);
        request.entries.push_back(std::move(entry));
    }
    return request;
}

Response random_response(std::mt19937& random) {
    Response response{random(), static_cast<Status>(random() % 3), std::nullopt};
    if (response.status != Status::Suggested) return response;
    Suggestion suggestion;
    const auto count = random() % 8 == 0 ? maximum_entries : 1 + random() % 12;
    for (unsigned index = 0; index < count; ++index) suggestion.text.push_back(random_scalar(random));
    suggestion.index = random() % count;
    suggestion.character = suggestion.text[suggestion.index];
    suggestion.reading = random_reading(random);
    suggestion.margin = static_cast<float>(random() % 1000) / 16.0f;
    response.suggestion = std::move(suggestion);
    return response;
}

// Whatever is accepted is valid, and the only spelling of its value.
template <typename Message, typename Decode>
bool harmless(std::span<const std::byte> payload, Decode decode) {
    const std::optional<Message> message = decode(payload);
    if (!message) return true;
    const auto again = encode(*message);
    return again && std::ranges::equal(payload_of(*again), payload);
}

template <typename Message, typename Make, typename Decode>
void fuzz(Make make, Decode decode, unsigned seed) {
    std::mt19937 random(seed);
    int wrong = 0;
    int accepted = 0;
    for (int round = 0; round < 20'000; ++round) {
        const Message original = make(random);
        const auto message = encode(original);
        if (!message || message->size() - 4 > maximum_payload || decode(payload_of(*message)) != original) {
            ++wrong;
            continue;
        }
        const std::vector<std::byte> payload(message->begin() + 4, message->end());
        // Copies of exactly the right size, so that a debug heap would notice an overread.
        for (int change = 0; change < 20; ++change) {
            auto bytes = payload;
            for (auto flips = random() % 4; flips != 0; --flips) {
                bytes[random() % bytes.size()] ^= static_cast<std::byte>(1u << random() % 8);
            }
            if (random() % 3 == 0) bytes.resize(random() % (bytes.size() + 8));
            bytes.shrink_to_fit();
            if (!harmless<Message>(bytes, decode)) ++wrong;
            if (bytes != payload && decode(bytes)) ++accepted;
        }
    }
    CHECK(wrong == 0);
    CHECK(accepted > 0);  // flips inside the text are fine
}

}  // namespace

void protocol_tests() {
    section("round trip");
    const auto request = sample_request(42);
    const auto message = encode(request);
    CHECK(message.has_value());
    CHECK(decode_request(payload_of(*message)) == request);
    for (std::size_t size = 0; size < message->size() - 4; ++size) CHECK(!decode_request(payload_of(*message).first(size)));
    const Response response{42, Status::Suggested, sample_suggestion()};
    const auto answer = encode(response);
    CHECK(answer.has_value());
    CHECK(decode_response(payload_of(*answer)) == response);
    for (std::size_t size = 0; size < answer->size() - 4; ++size) CHECK(!decode_response(payload_of(*answer).first(size)));
    CHECK(!decode_response(payload_of(*message)));
    CHECK(!decode_request(payload_of(*answer)));

    section("the largest message fits");
    Request largest{1, std::u16string(maximum_context, u'字'), std::vector<Entry>(maximum_entries, Entry{false, U'字', u"ㄓㄨㄤˋ"})};
    CHECK(encode(largest).has_value() && encode(largest)->size() - 4 <= maximum_payload);

    section("fuzz requests");
    fuzz<Request>(random_request, decode_request, 1);
    section("fuzz responses");
    fuzz<Response>(random_response, decode_response, 2);

    section("pure noise");
    std::mt19937 random(3);
    int wrong = 0;
    for (int round = 0; round < 200'000; ++round) {
        std::vector<std::byte> bytes(random() % 200);
        for (auto& byte : bytes) byte = static_cast<std::byte>(random());
        if (!harmless<Request>(bytes, decode_request) || !harmless<Response>(bytes, decode_response)) ++wrong;
    }
    CHECK(wrong == 0);
}

}  // namespace test
