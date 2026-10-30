#include "lobex/agents/trading/strategies/detail/spoof_quote_ledger.hpp"
#include "lobex/agents/trading/strategies/spoofing_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"
#include "lobex/oracle/oracle.hpp"
#include <memory>
#include <iostream>
#include <string>
using namespace lobex;
using lobex::detail::SpoofQuoteLedger;
void check(bool ok, const std::string& text) { if (!ok) throw std::runtime_error(text); }
MarketData book(Side side, Timestamp time, Price first, Quantity q, Price second) {
    MarketData d; d.timestamp=time;
    (side==Side::Buy ? d.bidDepth : d.askDepth)={{first,q},{second,1}};
    return d;
}
void ledger_regressions() {
    try {
        for (auto side : {Side::Buy, Side::Sell}) {
            const Price own=100015, other=side==Side::Buy?100001:100029;
            SpoofQuoteLedger ledger;
            ledger.submit(7,own,160,2089); ledger.accept(7,2090);
            auto cached=book(side,2103,own,160,other);
            check(ledger.externalAnchor(cached,side)==other,"Live own-only level excluded");


            ledger.reduce(7,160,2104);
            check(ledger.externalAnchor(cached,side)==other,"Canceled own order in old snapshot excluded");
            check(ledger.ownUpperBound(own,2103)==160,"Historical quantity retained");
            cached.timestamp=2104;
            check(ledger.externalAnchor(cached,side)==other,"Same-tick cancellation ambiguity excluded");
            cached.timestamp=2105;
            check(ledger.externalAnchor(cached,side)==own,"Fresh external order at identical price and size allowed");
            cached.timestamp=2103;
            (side==Side::Buy ? cached.bidDepth : cached.askDepth)[0].quantity=161;
            check(ledger.externalAnchor(cached,side)==own,"Mixed own and external depth retained");

            SpoofQuoteLedger partial;
            partial.submit(1,own,160,2089); partial.accept(1,2090);
            partial.reduce(1,159,2100);
            check(partial.externalAnchor(book(side,2099,own,160,other),side)==other,"Partial fill cannot change old snapshot quantity");
            check(partial.externalAnchor(book(side,2100,own,160,other),side)==other,"Same-tick fill ambiguity excluded");
            check(partial.externalAnchor(book(side,2101,own,1,other),side)==other,"One remaining own unit excluded");
            check(partial.externalAnchor(book(side,2101,own,2,other),side)==own,"External residual after partial fill retained");
            partial.reduce(1,1,2102);
            check(partial.ownUpperBound(own,2101)==1,"Full fill does not erase old residual");
            check(partial.ownUpperBound(own,2103)==0,"Full fill absent from fresh view");

            SpoofQuoteLedger pending;
            pending.submit(1,own,160,2100);
            check(pending.externalAnchor(book(side,2101,own,160,other),side)==other,"Quote preceding acceptance report may contain own order");
            check(pending.ownUpperBound(own,2099)==0,"Pre-submission snapshot cannot contain own order");
            pending.accept(1,2102);
            check(pending.ownUpperBound(own,2101)==0,"Known acceptance time resolves earlier uncertainty");
            pending.rejectSubmission(1);
            check(pending.ownUpperBound(own,2103)==160,"Rejected cancellation cannot erase accepted order");
            pending.submit(2,other,160,2103);pending.rejectSubmission(2);
            check(pending.ownUpperBound(other,2104)==0,"Rejected submission never rested");
            pending.submit(3,own,160,2104);pending.accept(3,2105);
            check(pending.ownUpperBound(own,2106)==320,"Separate own references at one price summed");
        }
        std::cout<<"PASS: 36 ledger assertions, both sides, recorded cancellation race, mixed depth, partial/full fills, pending orders and rejections\n";
        return;
    } catch(const std::exception& e) { throw; }
}

class PassiveTrader final : public TradingAgent {
public:
    explicit PassiveTrader(AgentId id) : TradingAgent(id,"counterparty","test") {}
    void wake(Timestamp) override {}
};

class CountingOracle final : public Oracle {
public:
    mutable unsigned observations{};
    bool supportsSymbol(const Symbol&) const noexcept override { return true; }
    std::optional<Price> fundamentalValue(const Symbol&, Timestamp) const override { return 100; }
    std::optional<Price> observedPrice(const Symbol&, Timestamp, AgentId, std::mt19937_64&) const override
    { ++observations; return 100; }
};

void quote_only_lifecycle(Side desiredSide) {
    auto oracle=std::make_shared<CountingOracle>();
    MarketSimulationConfig config;
    config.oracle=oracle;
    config.kernel.stopTime=200;
    config.kernel.defaultNetworkLatency.fixedDelay=2;
    config.markets={{.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}}};
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id=1;sc.symbol="XYZ";sc.spoofMarketId="A";sc.executionMarketId="A";
    sc.desiredSide=desiredSide;sc.minimumGenuinePriceOffset=20;
    sc.wakeSchedule={.minDelay=1000,.maxDelay=1000,.initialMinDelay=10,.initialMaxDelay=10};
    auto agent=std::make_unique<SpoofingAgent>(sc);
    auto* sp=agent.get();
    agent->setTradingMarkets({"A"});agent->setSubscribedMarkets({"A"});
    sim.addAgent(std::move(agent));
    auto trader=std::make_unique<PassiveTrader>(2);
    auto* cp=trader.get();trader->setTradingMarkets({"A"});sim.addAgent(std::move(trader));
    sim.runUntil(0);
    const auto spoofSide=opposite(desiredSide);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?100:110);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?90:120);
    sim.runUntil(20);
    UserRef original{};
    for(const auto& event:sim.exchange("A").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);order && order->agentId==1 && order->side==spoofSide)
            original=order->userRef;
    check(original && sp->stats().spoofSubmissions==1,"Initial spoof accepted");

    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?70:130);
    sim.runUntil(80);
    check(sp->stats().spoofSubmissions==1 && sp->openOrder("A",original).has_value(),
        "Elapsed time and unchanged quote updates leave the same spoof resting");
    check(sp->stats().tradingWakes==1 && sp->stats().desiredOrderSubmissions==1 && oracle->observations==1,
        "No timer or unchanged quote creates another decision/observation");
    cp->placeLimitOrder("A","XYZ",spoofSide,1,105);
    sim.runUntil(90);
    check(sp->stats().spoofSubmissions==2,
        "Changed quote triggers replacement of the old spoof");
    check(!sp->openOrder("A",original),
        "Quote refresh cancels the old safe spoof");

    cp->placeLimitOrder("A","XYZ",spoofSide,1,desiredSide==Side::Sell?120:80);
    sim.runUntil(180);
    check(sp->stats().desiredExecutions==1 && sp->stats().spoofSubmissions==2,
        "Genuine execution cancels exposure without unchanged-price resubmission");
    check(sp->openOrderCount()==0 && oracle->observations==1 && sp->stats().tradingWakes==1,
        "Both genuine and spoof interest settle without maintenance timers");
}




void native_repegging(Side desiredSide, const MarketId& source, bool crossMarket, int scenario) {
    const auto execution = crossMarket ? (source=="A"?"B":"A") : source;
    MarketSimulationConfig config;
    config.kernel.stopTime=60;
    config.kernel.defaultNetworkLatency.fixedDelay=2;
    config.markets={
        {.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}},
        {.id="B",.exchangeId=101,.exchange={.symbols={"XYZ"}}}};
    config.oracle=std::make_shared<ConstantOracle>("XYZ",100,0);
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id=1;sc.symbol="XYZ";sc.spoofMarketId=source;sc.executionMarketId=execution;
    sc.desiredSide=desiredSide;sc.spoofQuantity=160;sc.desiredOrderQuantity=1;
    sc.wakeSchedule={.minDelay=100,.maxDelay=100,.initialMinDelay=10,.initialMaxDelay=10};
    auto agent=std::make_unique<SpoofingAgent>(sc);
    auto* sp=agent.get();
    agent->setTradingMarkets({"A","B"});agent->setSubscribedMarkets({"A","B"});
    sim.addAgent(std::move(agent));
    auto trader=std::make_unique<PassiveTrader>(2);
    auto* cp=trader.get();trader->setTradingMarkets({"A","B"});sim.addAgent(std::move(trader));
    auto taker=std::make_unique<PassiveTrader>(3);
    auto* take=taker.get();taker->setTradingMarkets({"A","B"});sim.addAgent(std::move(taker));
    sim.runUntil(0);
    const auto side=opposite(desiredSide);
    const Price top=side==Side::Buy?100:110, next=side==Side::Buy?90:120;
    const Price oldPrice=side==Side::Buy?top-1:top+1;
    cp->placeLimitOrder(source,"XYZ",side,1,top);
    if(scenario!=4)cp->placeLimitOrder(source,"XYZ",side,1,next);
    sim.runUntil(18);
    check(sp->stats().spoofSubmissions==1 && sp->stats().desiredOrderSubmissions==1,"Native initial desired and spoof orders");
    UserRef oldOrder=0,topOrder=0;
    OrderId oldExchangeOrderId=0;
    for(const auto& event:sim.exchange(source).events())if(const auto* a=std::get_if<OrderAccepted>(&event)) {
        if(a->agentId==1 && a->side==side) { oldOrder=a->userRef; oldExchangeOrderId=a->orderId; }
        if(a->agentId==2 && a->price==top)topOrder=a->userRef;
    }
    check(oldOrder && topOrder,"Native accepted identities recorded");
    if(scenario==1)cp->placeLimitOrder(source,"XYZ",side,1,oldPrice);
    sim.runUntil(24);
    if(scenario==2 || scenario==3)
        take->placeLimitOrder(source,"XYZ",desiredSide,scenario==2?2:161,oldPrice);
    else cp->cancelOrder(source,topOrder);

    sim.runUntil(28);
    if(scenario==4) {
        check(sp->stats().spoofSubmissions==1,"No external level means no replacement");
    } else {
        check(sp->stats().spoofSubmissions==2,"Replacement submitted on first quote, without waiting for own cancellation");
        const Price anchor=scenario==1?oldPrice:next;
        const Price expected=side==Side::Buy?anchor-1:anchor+1;
        sim.runUntil(32);
        bool found=false;
        for(const auto& event:sim.exchange(source).events())if(const auto* a=std::get_if<OrderAccepted>(&event))
            if(a->agentId==1 && a->side==side && a->orderId!=oldExchangeOrderId) {
                check(a->price==expected,"Native replacement anchored to external residual/depth");
                check(a->timestamp==30,"Native replacement uses normal two-tick transport");
                found=true;
            }
        check(found,"Native replacement accepted");
    }
    sim.runUntil(50);
    check(sp->stats().desiredOrderSubmissions==1 && sp->stats().tradingWakes==1,"Maintenance leaves genuine schedule unchanged");
    check(sp->isSpoofOrder(source,oldOrder),"Canceled/filled native spoof ID retained");
    check(!sp->isSpoofOrder(source=="A"?"B":"A",oldOrder),"Own identities remain venue-specific");
    if(scenario==2 || scenario==3)check(sp->stats().spoofExecutions==1,"Native partial/full accidental fill recorded");
    check(!sp->openOrder(source,oldOrder),"Old native spoof settles");
}

void minimum_genuine_price_offset(Side desiredSide, bool quoteFurther) {
    MarketSimulationConfig config;
    config.kernel.stopTime=40;
    config.kernel.defaultNetworkLatency.fixedDelay=2;
    config.markets={
        {.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}},
        {.id="B",.exchangeId=101,.exchange={.symbols={"XYZ"}}}};
    config.oracle=std::make_shared<ConstantOracle>("XYZ",100,0);
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id=1;sc.symbol="XYZ";sc.spoofMarketId="A";sc.executionMarketId="B";
    sc.desiredSide=desiredSide;sc.minimumGenuinePriceOffset=20;
    sc.wakeSchedule={.minDelay=100,.maxDelay=100,.initialMinDelay=10,.initialMaxDelay=10};
    auto agent=std::make_unique<SpoofingAgent>(sc);
    agent->setTradingMarkets({"A","B"});agent->setSubscribedMarkets({"A","B"});
    sim.addAgent(std::move(agent));
    auto trader=std::make_unique<PassiveTrader>(2);
    auto* cp=trader.get();trader->setTradingMarkets({"A","B"});sim.addAgent(std::move(trader));
    sim.runUntil(0);
    const auto spoofSide=opposite(desiredSide);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?100:110);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?90:120);
    const Price executionQuote=desiredSide==Side::Sell
        ? (quoteFurther?130:110)
        : (quoteFurther?70:90);
    cp->placeLimitOrder("B","XYZ",desiredSide,1,executionQuote);
    sim.runUntil(25);
    const Price minimumPrice=desiredSide==Side::Sell?120:80;
    const Price expected=quoteFurther?executionQuote:minimumPrice;
    bool found=false;
    for(const auto& event:sim.exchange("B").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);
            order && order->agentId==1 && order->side==desiredSide) {
            check(order->price==expected,"Genuine price respects the minimum offset and farther same-side quote");
            found=true;
        }
    check(found,"Genuine order accepted in the execution venue");
}

void disabled_spoof_leg_preserves_genuine_order(Side desiredSide) {
    MarketSimulationConfig config;
    config.kernel.stopTime=40;
    config.kernel.defaultNetworkLatency.fixedDelay=2;
    config.markets={
        {.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}},
        {.id="B",.exchangeId=101,.exchange={.symbols={"XYZ"}}}};
    config.oracle=std::make_shared<ConstantOracle>("XYZ",100,0);
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id=1;sc.symbol="XYZ";sc.spoofMarketId="A";sc.executionMarketId="B";
    sc.desiredSide=desiredSide;sc.minimumGenuinePriceOffset=20;sc.spoofingPeriod=std::nullopt;
    sc.wakeSchedule={.minDelay=100,.maxDelay=100,.initialMinDelay=10,.initialMaxDelay=10};
    auto agent=std::make_unique<SpoofingAgent>(sc);
    auto* sp=agent.get();
    agent->setTradingMarkets({"A","B"});agent->setSubscribedMarkets({"A","B"});
    sim.addAgent(std::move(agent));
    auto trader=std::make_unique<PassiveTrader>(2);
    auto* cp=trader.get();trader->setTradingMarkets({"A","B"});sim.addAgent(std::move(trader));
    sim.runUntil(0);
    const auto spoofSide=opposite(desiredSide);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?100:110);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?90:120);
    sim.runUntil(25);

    bool genuineAccepted=false;
    bool sourceOrderAccepted=false;
    for(const auto& event:sim.exchange("B").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);
            order && order->agentId==1 && order->side==desiredSide)
            genuineAccepted=true;
    for(const auto& event:sim.exchange("A").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);order && order->agentId==1)
            sourceOrderAccepted=true;

    check(!sp->config().spoofingPeriod,"Null spoofing period is retained");
    check(sp->stats().tradingWakes==1 && sp->stats().desiredOrderSubmissions==1,
        "Disabled spoof leg preserves the normal decision and genuine-order lifecycle");
    check(genuineAccepted,"Disabled spoof leg still submits the genuine order");
    check(sp->stats().spoofSubmissions==0 && !sourceOrderAccepted,
        "Disabled spoof leg submits no order in the spoof venue");
}

void empty_source_preserves_genuine_order(Side desiredSide, bool crossMarket, bool enabled) {
    MarketSimulationConfig config;
    config.kernel.stopTime = 60;
    config.kernel.defaultNetworkLatency.fixedDelay = 2;
    config.markets = {
        {.id="A", .exchangeId=100, .exchange={.symbols={"XYZ"}}},
        {.id="B", .exchangeId=101, .exchange={.symbols={"XYZ"}}}};
    auto oracle = std::make_shared<CountingOracle>();
    config.oracle = oracle;
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id = 1; sc.symbol = "XYZ"; sc.spoofMarketId = "A";
    sc.executionMarketId = crossMarket ? "B" : "A";
    sc.desiredSide = desiredSide; sc.minimumGenuinePriceOffset = 20;
    if (!enabled) sc.spoofingPeriod = std::nullopt;
    sc.wakeSchedule = {.minDelay=100, .maxDelay=100, .initialMinDelay=10, .initialMaxDelay=10};
    auto agent = std::make_unique<SpoofingAgent>(sc);
    auto* sp = agent.get();
    agent->setTradingMarkets({"A", "B"}); agent->setSubscribedMarkets({"A", "B"});
    sim.addAgent(std::move(agent));
    auto trader = std::make_unique<PassiveTrader>(2);
    auto* cp = trader.get();
    trader->setTradingMarkets({"A", "B"}); sim.addAgent(std::move(trader));

    sim.runUntil(13);
    check(sp->stats().desiredOrderSubmissions == 0,
        "A genuine decision still waits for the delayed market-data replies");
    sim.runUntil(25);
    check(sp->stats().desiredOrderSubmissions == 1 && sp->stats().spoofSubmissions == 0,
        "An empty source book must block only the spoof leg");
    const Price price = desiredSide == Side::Sell ? 120 : 80;
    UserRef genuine{};
    for (const auto& event : sim.exchange(sc.executionMarketId).events()) {
        if (const auto* order = std::get_if<OrderAccepted>(&event); order && order->agentId == 1) {
            check(order->side == desiredSide && order->price == price,
                "Empty-book genuine price uses the frozen fundamental and configured offset");
            genuine = order->userRef;
        }
    }
    check(genuine && sp->openOrder(sc.executionMarketId, genuine), "Genuine order rests without a spoof quote");

    if (enabled) {
        cp->placeLimitOrder("A", "XYZ", opposite(desiredSide), 1, 100);
        sim.runUntil(35);
        check(sp->stats().spoofSubmissions == 1 && sp->stats().desiredOrderSubmissions == 1,
            "Later source liquidity activates spoofing without another genuine decision");
    }
    cp->placeLimitOrder(sc.executionMarketId, "XYZ", opposite(desiredSide), 1, price);
    sim.runUntil(55);
    check(sp->stats().desiredExecutions == 1 && sp->openOrderCount() == 0,
        "The genuine fill settles and cancels any subsequently activated spoof");
    check(oracle->observations == 1 && sp->stats().tradingWakes == 1,
        "Source updates must not resample the frozen value or schedule extra decisions");
}

void bounded_spoofing_period_preserves_genuine_order_after_end(Side desiredSide) {
    MarketSimulationConfig config;
    config.kernel.stopTime=60;
    config.kernel.defaultNetworkLatency.fixedDelay=2;
    config.markets={
        {.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}},
        {.id="B",.exchangeId=101,.exchange={.symbols={"XYZ"}}}};
    config.oracle=std::make_shared<ConstantOracle>("XYZ",100,0);
    MarketOrchestrator sim(config);
    SpoofingAgentConfig sc;
    sc.id=1;sc.symbol="XYZ";sc.spoofMarketId="A";sc.executionMarketId="B";
    sc.desiredSide=desiredSide;sc.minimumGenuinePriceOffset=20;
    sc.spoofingPeriod=SpoofingPeriodConfig{.startTime=20,.endTime=35};
    sc.wakeSchedule={.minDelay=100,.maxDelay=100,.initialMinDelay=10,.initialMaxDelay=10};
    auto agent=std::make_unique<SpoofingAgent>(sc);
    auto* sp=agent.get();
    agent->setTradingMarkets({"A","B"});agent->setSubscribedMarkets({"A","B"});
    sim.addAgent(std::move(agent));
    auto trader=std::make_unique<PassiveTrader>(2);
    auto* cp=trader.get();trader->setTradingMarkets({"A","B"});sim.addAgent(std::move(trader));
    sim.runUntil(0);
    const auto spoofSide=opposite(desiredSide);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?100:110);
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?90:120);
    sim.runUntil(19);
    check(sp->stats().desiredOrderSubmissions==1 && sp->stats().spoofSubmissions==0,
        "Before startTime the genuine leg runs while the spoof leg stays off");

    sim.runUntil(32);
    check(sp->stats().spoofSubmissions==1,
        "startTime activates the spoof leg without changing the normal decision schedule");
    UserRef spoofRef{};
    UserRef genuineRef{};
    for(const auto& event:sim.exchange("A").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);order && order->agentId==1)
            spoofRef=order->userRef;
    for(const auto& event:sim.exchange("B").events())
        if(const auto* order=std::get_if<OrderAccepted>(&event);order && order->agentId==1)
            genuineRef=order->userRef;
    check(spoofRef && genuineRef && sp->openOrder("A",spoofRef) && sp->openOrder("B",genuineRef),
        "Both legs are live during the configured spoofing period");

    sim.runUntil(42);
    check(!sp->openOrder("A",spoofRef),"endTime cancels the outstanding spoof order");
    check(sp->openOrder("B",genuineRef).has_value(),
        "endTime leaves the genuine order and genuine-order policy active");
    cp->placeLimitOrder("A","XYZ",spoofSide,1,spoofSide==Side::Buy?106:104);
    sim.runUntil(55);
    check(sp->stats().spoofSubmissions==1,
        "Quote updates at or after endTime cannot reactivate the spoof leg");
}

void spoofing_period_validation() {
    SpoofingAgentConfig reversed;
    reversed.id=1;reversed.symbol="XYZ";reversed.spoofMarketId="A";reversed.executionMarketId="A";
    reversed.spoofingPeriod=SpoofingPeriodConfig{.startTime=20,.endTime=20};
    bool rejected=false;
    try { (void)SpoofingAgent(reversed); }
    catch(const std::invalid_argument&) { rejected=true; }
    check(rejected,"Spoofing period must be nonempty when both bounds are configured");

    SpoofingAgentConfig defaults;
    check(defaults.spoofingPeriod && !defaults.spoofingPeriod->startTime &&
        !defaults.spoofingPeriod->endTime,
        "Omitted spoofing period defaults to the full session");

    const auto outsideSessionRejected=[](SpoofingPeriodConfig period) {
        MarketSimulationConfig config;
        config.kernel.startTime=5;
        config.kernel.stopTime=20;
        config.markets={{.id="A",.exchangeId=100,.exchange={.symbols={"XYZ"}}}};
        config.oracle=std::make_shared<ConstantOracle>("XYZ",100,0);
        MarketOrchestrator sim(config);
        SpoofingAgentConfig sc;
        sc.id=1;sc.symbol="XYZ";sc.spoofMarketId="A";sc.executionMarketId="A";
        sc.spoofingPeriod=period;
        auto agent=std::make_unique<SpoofingAgent>(sc);
        agent->setTradingMarkets({"A"});agent->setSubscribedMarkets({"A"});
        sim.addAgent(std::move(agent));
        try { sim.runUntil(5); }
        catch(const std::invalid_argument&) { return true; }
        return false;
    };
    check(outsideSessionRejected(SpoofingPeriodConfig{.startTime=4}),
        "startTime before the session must be rejected");
    check(outsideSessionRejected(SpoofingPeriodConfig{.endTime=21}),
        "endTime after the session must be rejected");
}

int main() {
    try {
        ledger_regressions();
        for(const auto side:{Side::Buy,Side::Sell})quote_only_lifecycle(side);
        for(const auto side:{Side::Buy,Side::Sell})
            for(bool quoteFurther:{false,true})minimum_genuine_price_offset(side,quoteFurther);
        for(const auto side:{Side::Buy,Side::Sell})disabled_spoof_leg_preserves_genuine_order(side);
        for(const auto side:{Side::Buy,Side::Sell})bounded_spoofing_period_preserves_genuine_order_after_end(side);
        for (const auto side : {Side::Buy, Side::Sell})
            for (bool cross : {false, true})
                for (bool enabled : {false, true}) empty_source_preserves_genuine_order(side, cross, enabled);
        spoofing_period_validation();
        for(const auto side:{Side::Buy,Side::Sell})
            for(const MarketId source:{"A","B"})
                for(bool cross:{false,true})
                    for(int scenario=0;scenario<5;++scenario)native_repegging(side,source,cross,scenario);
        std::cout<<"PASS: native delayed-network scenarios plus spoof-disabled and bounded-period controls, both sides and venues, single/cross market, mixed depth, partial/full fills, empty book\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
