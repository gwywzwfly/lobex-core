#include "lobex/agents/exchange/limit_order_book.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

Order makeOrder(OrderId id, Side side, Price price, Quantity quantity, Sequence sequence)
{
    return Order{
        .id = id,
        .agentId = static_cast<AgentId>(100 + id),
        .symbol = "XYZ",
        .side = side,
        .price = price,
        .quantity = quantity,
        .sequence = sequence,
    };
}

void book_orders_prices_and_fifo_correctly()
{
    LimitOrderBook book;
    book.addOrder(makeOrder(1, Side::Buy, 100, 5, 1));
    book.addOrder(makeOrder(2, Side::Buy, 101, 3, 2));
    book.addOrder(makeOrder(3, Side::Buy, 101, 7, 3));
    book.addOrder(makeOrder(4, Side::Sell, 104, 4, 4));
    book.addOrder(makeOrder(5, Side::Sell, 103, 6, 5));

    const auto bestBidOrder = book.bestOrder(Side::Buy);
    const auto bestAskOrder = book.bestOrder(Side::Sell);
    const auto bestBidLevel = book.bestLevel(Side::Buy);
    const auto bestAskLevel = book.bestLevel(Side::Sell);
    require(bestBidOrder && *bestBidOrder->price == 101, "highest bid price should be best");
    require(bestBidLevel && bestBidLevel->quantity == 10, "best bid level should aggregate same-price quantity");
    require(bestBidOrder->id == 2 && bestBidLevel->firstOrderId == 2,
        "same-price bid queue should expose the earliest order first");
    require(bestAskOrder && *bestAskOrder->price == 103, "lowest ask price should be best");
    require(bestAskLevel && bestAskLevel->firstOrderId == 5,
        "best ask should expose the lowest-price order");

    const auto bids = book.depth(Side::Buy, 2);
    require(bids.size() == 2, "bid depth should return the requested levels when available");
    require(bids[0].price == 101 && bids[0].quantity == 10, "bid depth should be price-descending and aggregated");
    require(bids[1].price == 100 && bids[1].quantity == 5, "bid depth should include the next lower level");

    const auto asks = book.depth(Side::Sell, 2);
    require(asks.size() == 2, "ask depth should return the requested levels when available");
    require(asks[0].price == 103 && asks[0].quantity == 6, "ask depth should be price-ascending");
    require(asks[1].price == 104 && asks[1].quantity == 4, "ask depth should include the next higher level");

}

void book_fill_and_cancel_update_index_and_depth()
{
    LimitOrderBook book;
    book.addOrder(makeOrder(10, Side::Buy, 100, 10, 1));
    book.addOrder(makeOrder(11, Side::Buy, 100, 6, 2));
    book.addOrder(makeOrder(12, Side::Sell, 102, 8, 3));

    const auto partialFill = book.fillOrder(10, 4);
    require(partialFill && partialFill->filled == 4, "partial fill should report filled quantity");
    require(partialFill->remaining == 6 && !partialFill->fullyFilled, "partial fill should leave the remainder indexed");
    require(book.getOrder(10)->quantity == 6, "partial fill should mutate the resting order quantity");
    require(book.bestLevel(Side::Buy)->quantity == 12, "partial fill should reduce aggregated level quantity");
    require(!book.fillOrder(10, 7), "overfill should be rejected without mutating the book");

    const auto fullFill = book.fillOrder(10, 6);
    require(fullFill && fullFill->fullyFilled, "full fill should remove the order");
    require(!book.getOrder(10), "fully filled order should leave the index");
    require(book.bestOrder(Side::Buy)->id == 11, "FIFO queue should advance after the first order leaves");

    const auto partialCancel = book.cancelOrder(11, 2);
    require(partialCancel && partialCancel->canceled == 4, "partial cancel should report canceled quantity");
    require(book.getOrder(11)->quantity == 2, "partial cancel should keep the remaining order indexed");
    require(book.bestLevel(Side::Buy)->quantity == 2, "partial cancel should reduce level quantity");
    require(!book.cancelOrder(11, 2), "cancel-to-current quantity should be rejected");

    const auto fullCancel = book.cancelOrder(11);
    require(fullCancel && fullCancel->fullyCanceled, "full cancel should remove the order");
    require(!book.bestOrder(Side::Buy) && !book.bestLevel(Side::Buy),
        "empty bid side should have no best order or level");
    require(!book.cancelOrder(999), "unknown cancel should be ignored");
    require(!book.fillOrder(999, 1), "unknown fill should be ignored");
    require(!book.fillOrder(12, 0), "zero-quantity fill should be ignored");
}

void book_exposes_ids_and_tracks_emptiness()
{
    LimitOrderBook book;
    book.addOrder(makeOrder(20, Side::Buy, 99, 3, 1));
    book.addOrder(makeOrder(21, Side::Buy, 100, 3, 2));
    book.addOrder(makeOrder(22, Side::Sell, 100, 3, 3));
    book.addOrder(makeOrder(23, Side::Sell, 101, 3, 4));

    const auto ids = book.orderIds();
    require(ids.size() == 4, "orderIds should include every resting order");
    require(!book.orderIds().empty(), "book with resting orders should not be empty");

    require(book.cancelOrder(20).has_value(), "first cleanup cancel should succeed");
    require(book.cancelOrder(21).has_value(), "second cleanup cancel should succeed");
    require(book.cancelOrder(22).has_value(), "third cleanup cancel should succeed");
    require(book.cancelOrder(23).has_value(), "fourth cleanup cancel should succeed");
    require(book.orderIds().empty(), "book should be empty after all orders are canceled");
}

void book_rejects_nonpositive_prices()
{
    LimitOrderBook book;
    for (const auto price : {Price{0}, Price{-1}}) {
        try {
            book.addOrder(makeOrder(30, Side::Buy, price, 1, 1));
            require(false, "book accepted a nonpositive price");
        } catch (const std::invalid_argument&) {
        }
    }
    require(book.orderIds().empty(), "rejected orders should not alter the book");
}

}

int main()
{
    book_orders_prices_and_fifo_correctly();
    book_fill_and_cancel_update_index_and_depth();
    book_exposes_ids_and_tracks_emptiness();
    book_rejects_nonpositive_prices();

    std::cout << "lobex limit order book tests passed\n";
    return 0;
}
