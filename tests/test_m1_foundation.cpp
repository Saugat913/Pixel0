#include "pixelzero/foundation/arena.hpp"
#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/queue.hpp"
#include "pixelzero/foundation/router.hpp"
#include "pixelzero/foundation/runtime.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace pixelzero;

namespace {

static int g_home_constructed = 0;
static int g_orders_constructed = 0;
static int g_detail_constructed = 0;

struct OrderParams {
    int id = 0;
    static Result<OrderParams> parse(const RouteParams& rp) {
        auto id_str = rp.get("id");
        if (!id_str.has_value()) {
            return Err<OrderParams>(Status::InvalidArgument("Missing :id parameter"));
        }
        return OrderParams{std::stoi(std::string(*id_str))};
    }
};

class HomeScreen : public Screen {
public:
    HomeScreen() { ++g_home_constructed; }
    std::string_view screen_name() const noexcept override { return "HomeScreen"; }
};

class OrdersListScreen : public Screen {
public:
    OrdersListScreen() { ++g_orders_constructed; }
    std::string_view screen_name() const noexcept override { return "OrdersListScreen"; }
};

class OrderDetailScreen : public Screen {
public:
    explicit OrderDetailScreen(OrderParams p) : params_(p) { ++g_detail_constructed; }
    std::string_view screen_name() const noexcept override { return "OrderDetailScreen"; }
    int order_id() const noexcept { return params_.id; }
private:
    OrderParams params_;
};

PIXELZERO_SCREEN("/", HomeScreen, EmptyParams);
PIXELZERO_SCREEN("/orders", OrdersListScreen, EmptyParams);
PIXELZERO_SCREEN("/orders/:id", OrderDetailScreen, OrderParams);

void test_generational_handles() {
    SlotMap<std::string, WidgetTag> map;
    WidgetId h1 = map.emplace("Button");
    assert(h1.is_valid());
    auto got = map.get(h1);
    assert(got.has_value() && *got.value() == "Button");

    // Remove and re-allocate same slot index
    const bool removed = map.remove(h1).ok();
    assert(removed);
    (void)removed;
    WidgetId h2 = map.emplace("Text");
    assert(h2.index == h1.index);
    assert(h2.generation != h1.generation);

    // Stale handle MUST fail safely with ErrorDomain::Handle
    auto stale = map.get(h1);
    assert(!stale.has_value());
    assert(stale.error().domain == ErrorDomain::Handle);

    auto fresh = map.get(h2);
    assert(fresh.has_value() && *fresh.value() == "Text");
}

void test_frame_arena() {
    FrameArena arena(4096);
    for (int frame = 0; frame < 5; ++frame) {
        for (int i = 0; i < 64; ++i) {
            auto* s = arena.create<std::string>("widget_" + std::to_string(i));
            assert(*s == "widget_" + std::to_string(i));
        }
        assert(arena.bytes_used() > 0);
        arena.reset();
        assert(arena.bytes_used() == 0);
    }
    assert(arena.slab_count() == 1);

    (void)arena.allocate(4000);
    (void)arena.allocate(4000);
    for (int frame = 0; frame < 30; ++frame) {
        arena.reset();
        (void)arena.allocate(4000);
        auto* aligned = arena.allocate(12000, 256);
        assert(reinterpret_cast<uintptr_t>(aligned) % 256 == 0);
        assert(arena.slab_count() == 3 && arena.bytes_used() == 16000);
    }

    auto owner = std::make_shared<int>(1);
    FrameArena destination;
    (void)destination.create<std::shared_ptr<int>>(owner);
    (void)arena.create<std::shared_ptr<int>>(owner);
    destination = std::move(arena);
    assert(owner.use_count() == 2 && arena.bytes_used() == 0);
    FrameArena moved(std::move(destination));
    auto* reused = destination.create<int>(42);
    assert(*reused == 42);
    moved.reset();
    assert(owner.use_count() == 1);
}

void test_runtime_cross_thread_promise_and_render() {
    std::atomic<uint64_t> last_frame{0};
    Runtime rt(2, [&](const FrameSnapshotPacket& pkt) {
        last_frame.store(pkt.frame_index, std::memory_order_release);
    });

    std::thread::id worker_tid{};
    std::thread::id callback_tid{};
    int callback_val = 0;

    auto promise = rt.run_async<int>([&]() -> Result<int> {
        worker_tid = std::this_thread::get_id();
        return 42;
    });

    promise.then([&](const int& v) {
        callback_tid = std::this_thread::get_id();
        callback_val = v;
    });

    auto res = promise.wait();
    assert(res.has_value() && res.value() == 42);
    assert(worker_tid != rt.ui_thread_id());

    // Pump UI completions so .then() executes on UI thread
    while (callback_val == 0) {
        rt.pump_ui_events();
        std::this_thread::yield();
    }
    assert(callback_val == 42);
    assert(callback_tid == rt.ui_thread_id());

    // Submit immutable snapshot to dedicated Render Instance
    const bool submitted = rt.submit_frame(FrameSnapshotPacket{.frame_index = 7, .viewport_width = 1080, .viewport_height = 2400});
    assert(submitted);
    (void)submitted;
    while (rt.render_instance().frames_consumed() < 1) {
        std::this_thread::yield();
    }
    assert(last_frame.load() == 7);
    assert(rt.render_instance().thread_id() != rt.ui_thread_id());
}

void test_async_shutdown_and_late_callbacks() {
    Promise<int> retained;
    bool called = false;
    {
        Runtime rt(1);
        retained = rt.run_async<int>([] { return 42; });
        const auto result = retained.wait();
        assert(result && *result == 42);
        rt.workers().shutdown();
        assert(rt.pump_ui_events() == 0);

        auto stopped = rt.run_async<int>([] { return 99; });
        assert(stopped.is_ready());
        auto error = stopped.wait();
        assert(!error && error.error().domain == ErrorDomain::Cancelled);
        stopped.on_error([&](const Status&) { called = true; });
        assert(!called);
        rt.pump_ui_events();
        assert(called);
    }

    called = false;
    retained.then([&](int) { called = true; });
    assert(!called && retained.wait().value() == 42);
}

#if defined(__cpp_exceptions)
void test_async_exception_recovery() {
    Runtime rt(1);
    auto failed = rt.run_async<int>([]() -> int { throw std::runtime_error("test"); }).wait();
    assert(!failed && failed.error().domain == ErrorDomain::Internal);
    auto unknown = rt.run_async<int>([]() -> int { throw 1; }).wait();
    assert(!unknown && unknown.error().domain == ErrorDomain::Internal);
    auto next = rt.run_async<int>([] { return 7; }).wait();
    assert(next && *next == 7);
}
#endif

void test_router_deep_link_and_lazy_back_stack() {
    g_home_constructed = 0;
    g_orders_constructed = 0;
    g_detail_constructed = 0;

    Router router;
    auto h = router.open_deep_link("/orders/42").wait();
    assert(h.has_value());
    assert(router.stack_depth() == 1);
    assert(router.current_screen()->screen_name() == "OrderDetailScreen");
    auto* detail = dynamic_cast<OrderDetailScreen*>(router.current_screen());
    assert(detail != nullptr && detail->order_id() == 42);

    // Parent screens MUST NOT be instantiated on direct deep-link entry
    assert(g_detail_constructed == 1);
    assert(g_orders_constructed == 0);
    assert(g_home_constructed == 0);

    // Popping triggers lazy synthesis of "/orders"
    auto pop1 = router.pop();
    assert(pop1.has_value() && pop1.value() == true);
    assert(router.current_screen()->screen_name() == "OrdersListScreen");
    assert(g_orders_constructed == 1);
    assert(g_home_constructed == 0);

    // Popping again triggers lazy synthesis of "/"
    auto pop2 = router.pop();
    assert(pop2.has_value() && pop2.value() == true);
    assert(router.current_screen()->screen_name() == "HomeScreen");
    assert(g_home_constructed == 1);
}

} // namespace

int main() {
    test_generational_handles();
    test_frame_arena();
    test_runtime_cross_thread_promise_and_render();
    test_async_shutdown_and_late_callbacks();
#if defined(__cpp_exceptions)
    test_async_exception_recovery();
#endif
    test_router_deep_link_and_lazy_back_stack();
    std::cout << "[PASS] M1 Foundation Core tests passed!\n";
    return 0;
}
