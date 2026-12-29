#include "pixelzero/assets/assets.hpp"
#include "pixelzero/crypto/crypto.hpp"
#include "pixelzero/localization/localization.hpp"
#include "pixelzero/networking/networking.hpp"
#include "pixelzero/serialization/serialization.hpp"
#include "pixelzero/storage/storage.hpp"

#include <atomic>
#include <cassert>
#include <future>
#include <iostream>
#include <span>

using namespace pixelzero;

static void test_connection_lifetime() {
    Runtime rt(1);
    // Hold the only worker so close/reopen happens before any queued operation.
    std::promise<void> gate;
    rt.workers().enqueue([ready = gate.get_future().share()] { ready.wait(); });
    storage::Database db;
    auto opened = db.open(":memory:");
    assert(opened.ok());
    auto migration = db.migrate_async(rt, {{7, "CREATE TABLE retired (id INTEGER);"}});
    auto write = db.exec_async(rt, "PRAGMA user_version = 8");
    auto read = db.query_async(rt, "PRAGMA user_version");
    db.close();
    auto closed = db.exec_async(rt, "PRAGMA user_version = 9");
    opened = db.open(":memory:");
    assert(opened.ok());

    Promise<bool> orphaned;
    {
        storage::Database temporary;
        opened = temporary.open(":memory:");
        assert(opened.ok());
        orphaned = temporary.exec_async(rt, "PRAGMA user_version = 10");
    }
    gate.set_value();
    for (auto& op : {migration, write, closed, orphaned}) {
        auto result = op.wait();
        assert(!result && result.error().domain == ErrorDomain::Storage);
    }
    auto stale_read = read.wait();
    assert(!stale_read && stale_read.error().domain == ErrorDomain::Storage);
    auto version = db.query_async(rt, "PRAGMA user_version").wait();
    assert(version && version->at(0).values.at(0) == "0");
}

int main() {
    test_connection_lifetime();
    Runtime rt(2);

    // 1) Assets: decode CHIM raw RGBA image on worker thread + bilinear resize
    assets::AssetBundle bundle;
    std::vector<uint8_t> raw_img = {'C','H','I','M', 2, 0, 2, 0,
        255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    bundle.register_memory_asset("icons/logo.chim", raw_img);
    auto img = bundle.load_image_async(rt, "icons/logo.chim").wait();
    assert(img.has_value() && img->width == 2 && img->height == 2);
    auto resized = assets::AssetBundle::resize_image(*img, 4, 4);
    assert(resized.has_value() && resized->width == 4 && resized->height == 4 && resized->pixels.size() == 64);

    // 2) Crypto: SHA-256 NIST test vector ("abc"), HMAC, HKDF, PBKDF2, AEAD
    const char* abc = "abc";
    auto digest = crypto::sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(abc), 3));
    assert(crypto::to_hex(digest) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    crypto::Key256 key{};
    for (size_t i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i + 1);
    crypto::Nonce96 nonce{1,2,3,4,5,6,7,8,9,10,11,12};
    std::string secret = "PixelZero Zero-VM Mobile";
    auto enc = crypto::aead_encrypt(key, nonce, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
    auto dec = crypto::aead_decrypt(key, nonce, enc.ciphertext, enc.tag);
    assert(dec.has_value() && std::string(reinterpret_cast<const char*>(dec->data()), dec->size()) == secret);
    // Tamper tag -> must fail!
    enc.tag[0] ^= 0xFF;
    assert(!crypto::aead_decrypt(key, nonce, enc.ciphertext, enc.tag).has_value());

    // 3) Localization: string tables, plurals, RTL direction
    localization::Localizer loc(localization::Locale{"ar", "SA"});
    assert(loc.layout_direction() == TextDirection::Rtl);
    loc.add_string("en", "greeting", "Hello");
    loc.add_plural("en", "items", {.zero = "No items", .one = "1 item", .other = "{count} items"});
    loc.add_plural("en", "progress", {.one = "{count} of {count}", .other = "{count}/{count} files"});
    assert(loc.tr_plural("progress", 1) == "1 of 1");
    assert(loc.tr_plural("progress", 12345678) == "12345678/12345678 files");
    loc.add_plural("ar", "adjacent", {.other = "{count}{count}"});
    assert(loc.tr_plural("adjacent", 0) == "00");
    assert(loc.tr("greeting") == "Hello");
    assert(loc.tr_plural("items", 0) == "No items");
    assert(loc.tr_plural("items", 1) == "1 item");
    assert(loc.tr_plural("items", 5) == "5 items");

    // 4) Serialization: JSON roundtrip + Compact Binary Codec roundtrip
    auto parsed = serialization::parse_json(R"({"name":"PixelZero","version":1,"tags":["ios","android"],"ok":true,"nil":null})");
    assert(parsed.has_value() && parsed->is_object());
    auto bin = serialization::encode_binary(*parsed);
    auto decoded = serialization::decode_binary(bin);
    assert(decoded.has_value());
    assert(serialization::to_json(*decoded) == serialization::to_json(*parsed));

    // Interoperability with JSON encoders that emit escaped Unicode.
    using namespace serialization;
    auto unicode = parse_json(R"("\u0915\ud83d\ude42\b\f")");
    assert(unicode && unicode->as_string().value() == "क🙂\b\f");
    for (auto invalid : {"-", "01", "1.", "1e+", "1e999", "9223372036854775808",
                         R"("\q")", R"("\uDC00")", R"("\uD800\u0041")", "\"raw\nline\""}) {
        assert(!parse_json(invalid));
    }
    std::string controls;
    for (int i = 0; i < 32; ++i) controls.push_back(static_cast<char>(i));
    auto escaped = to_json(Value(controls));
    auto control_result = parse_json(escaped);
    assert(control_result && control_result->as_string().value() == controls);
    for (double d : {1.0, -0.25, 1.23456789012345, 1e100}) {
        auto number = parse_json(to_json(Value(d)));
        assert(number && number->is_double() && number->as_double().value() == d);
    }
    assert(!Value(1e100).as_int());
    bin.push_back(0);
    assert(!decode_binary(bin));

    // 5) Storage: Async SQLite migrations + query + EncryptedKvStore
    storage::Database db;
    assert(db.open(":memory:").ok());
    auto mig = db.migrate_async(rt, {
        {.version = 1, .sql = "CREATE TABLE users (id INTEGER, name TEXT); INSERT INTO users VALUES (1, 'Ada');"}
    }).wait();
    assert(mig.has_value() && mig.value() == true);
    auto rows = db.query_async(rt, "SELECT id, name FROM users WHERE id = 1").wait();
    assert(rows.has_value() && rows->size() == 1 && rows->at(0).values[1] == "Ada");

    storage::EncryptedKvStore kv(key);
    assert(kv.put("auth_token", "tok_live_12345").ok());
    assert(kv.get("auth_token").value() == "tok_live_12345");

    // 6) Networking: Async HttpClient with interceptors + retry backoff + SSE parser
    std::atomic<int> calls{0};
    networking::HttpClient http([&](const networking::HttpRequest& req) -> Result<networking::HttpResponse> {
        int c = ++calls;
        if (c == 1) return Err<networking::HttpResponse>(Status::Error(ErrorDomain::Network, 503, "Transient"));
        assert(req.headers.at("X-App") == "PixelZero");
        return networking::HttpResponse{.status_code = 200, .body = "OK"};
    });
    http.add_request_interceptor([](networking::HttpRequest& r) { r.headers["X-App"] = "PixelZero"; });

    auto resp = http.send(rt, {.url = "https://api.pixelzero.dev/health", .retry = {.max_retries = 2, .initial_backoff_ms = 5}}).wait();
    assert(resp.has_value() && resp->status_code == 200 && resp->attempts == 2);

    auto sse = networking::parse_sse_chunk("event: update\nid: 7\ndata: hello\n\n");
    assert(sse.size() == 1 && sse[0].event == "update" && sse[0].id == "7" && sse[0].data == "hello");

    assert(networking::parse_sse_chunk("data: final").front().data == "final");
    networking::SseParser stream;
    assert(stream.feed("data: he").empty());
    assert(stream.feed("llo\n").empty());
    auto hello = stream.feed("\n");
    assert(hello.size() == 1 && hello.front().data == "hello");

    // Split anywhere, including inside the BOM, a UTF-8 character or a CRLF.
    const std::string wire = "\xEF\xBB\xBF: ping\r\nid: 7\r\nevent: update\r\n"
                             "data: क🙂\r\ndata:  hello\r\n\r\nevent: ignored\r\r"
                             "data\n\nid:\ndata: last\n\ndata: incomplete";
    for (size_t split = 0; split <= wire.size(); ++split) {
        networking::SseParser parser;
        auto events = parser.feed(std::string_view(wire).substr(0, split));
        auto rest = parser.feed(std::string_view(wire).substr(split));
        events.insert(events.end(), rest.begin(), rest.end());
        assert(events.size() == 3);
        assert(events[0].event == "update" && events[0].data == "क🙂\n hello" && events[0].id == "7");
        assert(events[1].event == "message" && events[1].data.empty() && events[1].id == "7");
        assert(events[2].data == "last" && events[2].id.empty());
    }

    std::cout << "[PASS] M5 Opt-In Modular Packages tests passed!\n";
    return 0;
}
