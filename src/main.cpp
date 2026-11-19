#include <iostream>
#include <span>
#include <cstdint>
#include "itch/messages.hpp"

int main() {
   const uint8_t msg[] = {
    0x41, 0x00, 0x0D, 0x00, 0x00, 0x1F, 0x1A, 0xCE, 0xD9, 0xF0, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xE9, 0x42, 0x00, 0x00, 0x00, 0x64,
    0x41, 0x41, 0x50, 0x4C, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1C, 0xEA, 0x58
   };

   auto bytes = std::as_bytes(std::span{msg});
   //dump(bytes);
   //dump(bytes.subspan(24, 8));
   //auto locate = read_be_swap<uint16_t>(bytes.subspan(1, 2));
   //std::cout << "Locate: " << locate << "\n";
   
   //auto order_ref = read_be_swap<uint64_t>(bytes.subspan(11, 8));
   //std::cout << "Order Ref: " << order_ref << "\n";
   //auto shares = read_be_swap<uint32_t>(bytes.subspan(20, 4));
   //std::cout << "Shares: " << shares << "\n";
   //auto price = read_be_swap<uint32_t>(bytes.subspan(32, 4));
   //std::cout << "Price: " << price << "\n"; 
   auto order = parse_add_order(bytes);
   if (order) {
       std::cout << "Locate: " << order->locate << "\n";
       std::cout << "Tracking: " << order->tracking << "\n";
       std::cout << "Timestamp: " << order->timestamp_ns << "\n";
       std::cout << "Order Ref: " << order->order_ref << "\n";
       std::cout << "Side: " << order->side << "\n";
       std::cout << "Shares: " << order->shares << "\n";
       std::cout << "Stock: " << std::string(order->stock, 8) << "\n";
       std::cout << "Price: " << order->price << "\n";
   }
   return 0;
}
   
