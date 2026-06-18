// pybind11 bindings exposing the C++ matching engine to Python as the module
// `lob`. This binding exists for ERGONOMICS AND EXPERIMENTATION — driving the
// book from a REPL, a notebook, or a quick parity test — and deliberately
// bridges the C++ and Python halves of the portfolio in one repo.
//
// IMPORTANT: this is NOT the latency-critical path. The hot path is pure C++ and
// is measured by the C++ benchmarks under bench/ (lob_latency, lob_throughput).
// Nothing here is on that path: the Python EventSink shim below is constructed
// only when a caller opts in from Python and is never touched by the benchmarks.

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>  // std::vector / std::optional <-> Python list / Optional

#include <cstddef>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "lob/engine.hpp"
#include "lob/events.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

namespace py = pybind11;
using namespace lob;

namespace {

// An EventSink that forwards each printed trade to a user-supplied Python
// callable. It lives ONLY in the binding layer: the C++ benchmark path never
// constructs one, so attaching a Python observer here can never perturb the
// measured hot path. The engine calls on_trade() synchronously from within
// submit_*/modify, which Python invokes while holding the GIL, so calling back
// into Python here is safe without any extra GIL management.
class PyTradeSink final : public EventSink {
public:
    explicit PyTradeSink(py::function cb) : cb_(std::move(cb)) {}

    void on_trade(const Trade& t) override { cb_(t); }

    // The remaining observer hooks are intentionally inert: the Python callable
    // contract is "you receive trades". (Extending this to forward accepts /
    // cancels / rejects would be a mechanical addition.)
    void on_order_accepted(OrderId, Side, Price, Quantity) override {}
    void on_order_cancelled(OrderId) override {}
    void on_order_modified(OrderId, Price, Quantity) override {}
    void on_order_rejected(OrderId, std::string_view) override {}

private:
    py::function cb_;
};

// A thin owning wrapper over MatchingEngine so the Python object can also own
// the lifetime of an attached trade-callback sink (the engine only BORROWS its
// sink, so something must keep it alive — here, the engine wrapper itself).
class PyEngine {
public:
    OrderResult submit_limit(OrderId id, Side side, Price price, Quantity qty,
                             TimeInForce tif) {
        return engine_.submit_limit(id, side, price, qty, tif);
    }

    OrderResult submit_market(OrderId id, Side side, Quantity qty) {
        return engine_.submit_market(id, side, qty);
    }

    bool cancel(OrderId id) { return engine_.cancel(id); }

    OrderResult modify(OrderId id, Price new_price, Quantity new_qty) {
        return engine_.modify(id, new_price, new_qty);
    }

    std::optional<Price> best_bid() const { return engine_.book().best_bid(); }
    std::optional<Price> best_ask() const { return engine_.book().best_ask(); }

    Quantity volume_at(Side side, Price price) const {
        return engine_.book().volume_at(side, price);
    }
    std::size_t depth(Side side) const { return engine_.book().depth(side); }
    bool contains(OrderId id) const { return engine_.book().contains(id); }

    // Attach a Python callable as a trade observer. It is invoked once per
    // printed execution, in execution order, with the Trade as its argument.
    void set_trade_callback(py::function cb) {
        sink_ = std::make_unique<PyTradeSink>(std::move(cb));
        engine_.set_event_sink(sink_.get());
    }

    // Detach any attached callback (restores the zero-overhead null-sink path).
    void clear_trade_callback() {
        engine_.set_event_sink(nullptr);
        sink_.reset();
    }

private:
    MatchingEngine engine_;
    std::unique_ptr<PyTradeSink> sink_;
};

std::string trade_repr(const Trade& t) {
    std::ostringstream os;
    os << "Trade(aggressor_id=" << t.aggressor_id
       << ", resting_id=" << t.resting_id << ", price=" << t.price
       << ", quantity=" << t.quantity << ", sequence=" << t.sequence << ")";
    return os.str();
}

const char* status_name(OrderStatus s) {
    switch (s) {
        case OrderStatus::Filled: return "Filled";
        case OrderStatus::PartiallyFilled: return "PartiallyFilled";
        case OrderStatus::Resting: return "Resting";
        case OrderStatus::Rejected: return "Rejected";
        case OrderStatus::Cancelled: return "Cancelled";
    }
    return "?";
}

std::string result_repr(const OrderResult& r) {
    std::ostringstream os;
    os << "OrderResult(id=" << r.id << ", status=" << status_name(r.status)
       << ", remaining_quantity=" << r.remaining_quantity << ", fills=["
       << r.fills.size() << "])";
    return os.str();
}

}  // namespace

PYBIND11_MODULE(lob, m) {
    m.doc() =
        "Python bindings for the C++ Limit Order Book matching engine.\n"
        "\n"
        "For ergonomics and experimentation only — the latency-critical path is\n"
        "pure C++ and is measured by the C++ benchmarks (see bench/). Nothing in\n"
        "this module is on that hot path.";

    // ------------------------------------------------------------------ enums
    py::enum_<Side>(m, "Side")
        .value("Buy", Side::Buy)
        .value("Sell", Side::Sell);

    py::enum_<OrderType>(m, "OrderType")
        .value("Limit", OrderType::Limit)
        .value("Market", OrderType::Market);

    py::enum_<TimeInForce>(m, "TimeInForce")
        .value("GTC", TimeInForce::GTC)
        .value("IOC", TimeInForce::IOC)
        .value("FOK", TimeInForce::FOK);

    py::enum_<OrderStatus>(m, "OrderStatus")
        .value("Filled", OrderStatus::Filled)
        .value("PartiallyFilled", OrderStatus::PartiallyFilled)
        .value("Resting", OrderStatus::Resting)
        .value("Rejected", OrderStatus::Rejected)
        .value("Cancelled", OrderStatus::Cancelled);

    // ----------------------------------------------------------------- Trade
    py::class_<Trade>(m, "Trade")
        .def_readonly("aggressor_id", &Trade::aggressor_id)
        .def_readonly("resting_id", &Trade::resting_id)
        .def_readonly("price", &Trade::price)
        .def_readonly("quantity", &Trade::quantity)
        .def_readonly("sequence", &Trade::sequence)
        .def("__eq__",
             [](const Trade& a, const Trade& b) { return a == b; },
             py::is_operator())
        .def("__repr__", &trade_repr);

    // ------------------------------------------------------------ OrderResult
    py::class_<OrderResult>(m, "OrderResult")
        .def_readonly("id", &OrderResult::id)
        .def_readonly("fills", &OrderResult::fills)
        .def_readonly("remaining_quantity", &OrderResult::remaining_quantity)
        .def_readonly("status", &OrderResult::status)
        .def("__repr__", &result_repr);

    // --------------------------------------------------------- MatchingEngine
    py::class_<PyEngine>(m, "MatchingEngine")
        .def(py::init<>())
        .def("submit_limit", &PyEngine::submit_limit, py::arg("id"),
             py::arg("side"), py::arg("price"), py::arg("quantity"),
             py::arg("tif") = TimeInForce::GTC,
             "Submit a limit order; returns an OrderResult with any fills.")
        .def("submit_market", &PyEngine::submit_market, py::arg("id"),
             py::arg("side"), py::arg("quantity"),
             "Submit a market order; returns an OrderResult with any fills.")
        .def("cancel", &PyEngine::cancel, py::arg("id"),
             "Cancel a resting order by id; returns True if one was removed.")
        .def("modify", &PyEngine::modify, py::arg("id"), py::arg("new_price"),
             py::arg("new_quantity"),
             "Modify a resting order's price/quantity; returns an OrderResult.")
        .def("best_bid", &PyEngine::best_bid,
             "Highest resting bid price, or None when the bid side is empty.")
        .def("best_ask", &PyEngine::best_ask,
             "Lowest resting ask price, or None when the ask side is empty.")
        .def("volume_at", &PyEngine::volume_at, py::arg("side"), py::arg("price"),
             "Aggregate resting quantity at a (side, price).")
        .def("depth", &PyEngine::depth, py::arg("side"),
             "Number of distinct resting price levels on a side.")
        .def("contains", &PyEngine::contains, py::arg("id"),
             "True if an order with this id is currently resting.")
        .def("set_trade_callback", &PyEngine::set_trade_callback, py::arg("callback"),
             "Attach a Python callable invoked once per printed Trade.")
        .def("clear_trade_callback", &PyEngine::clear_trade_callback,
             "Detach any attached trade callback.");
}
