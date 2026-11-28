#pragma once

#include <cstddef>
#include <span>

#include "itch/messages.hpp"

namespace itch {

// What a handler must provide for dispatch(). Each line is an expression that must
// compile for H: a requires-expression lists requirements, it doesn't run anything.
template <typename H>
concept ItchHandler = requires(H& h,
                               const SystemEvent& s,
                               const StockDirectory& r,
                               const AddOrder& a,
                               const OrderDelete& d,
                               const OrderExecuted& e,
                               const OrderExecutedWithPrice& c,
                               const OrderCancel& x,
                               const OrderReplace& u,
                               std::span<const std::byte> raw) {
    h.on_system_event(s);        // S
    h.on_stock_directory(r);     // R
    h.on_add(a);                 // A, and F (an A with MPID attribution)
    h.on_delete(d);              // D
    h.on_execute(e);             // E
    h.on_execute_with_price(c);  // C
    h.on_cancel(x);              // X
    h.on_replace(u);             // U
    h.on_unknown(raw);           // a type we don't parse (H, P, I, ...): skip it
    h.on_malformed(raw);         // a type we do parse, but the bytes are wrong
};

// Routes one ITCH message (the bytes after the MoldUDP64 length field) to the right
// parser, then to the right handler method.
//
// The switch on a char compiles to a jump table, and H is known at compile time, so
// every handler.on_xxx(...) is a direct call the compiler can inline: no vtable.
template <ItchHandler H>
void dispatch(std::span<const std::byte> msg, H& handler) {
    if (msg.empty()) {
        handler.on_malformed(msg);
        return;
    }

    // Each case: parse, then hand over. A parse failure (too short) is reported, never
    // dropped silently: a lost A or E would leave the book wrong from then on.
    switch (std::to_integer<char>(msg[0])) {
    case 'S':
        if (auto m = parse_system_event(msg)) handler.on_system_event(*m);
        else handler.on_malformed(msg);
        break;
    case 'R':
        if (auto m = parse_stock_directory(msg)) handler.on_stock_directory(*m);
        else handler.on_malformed(msg);
        break;
    case 'A':
        if (auto m = parse_add_order(msg)) handler.on_add(*m);
        else handler.on_malformed(msg);
        break;
    case 'F':   // an A with attribution: same add, header.type says 'F'
        if (auto m = parse_add_order_mpid(msg)) handler.on_add(*m);
        else handler.on_malformed(msg);
        break;
    case 'D':
        if (auto m = parse_order_delete(msg)) handler.on_delete(*m);
        else handler.on_malformed(msg);
        break;
    case 'E':
        if (auto m = parse_order_executed(msg)) handler.on_execute(*m);
        else handler.on_malformed(msg);
        break;
    case 'C':
        if (auto m = parse_order_executed_with_price(msg)) handler.on_execute_with_price(*m);
        else handler.on_malformed(msg);
        break;
    case 'X':
        if (auto m = parse_order_cancel(msg)) handler.on_cancel(*m);
        else handler.on_malformed(msg);
        break;
    case 'U':
        if (auto m = parse_order_replace(msg)) handler.on_replace(*m);
        else handler.on_malformed(msg);
        break;
    default:
        handler.on_unknown(msg);
        break;
    }
}

} // namespace itch
