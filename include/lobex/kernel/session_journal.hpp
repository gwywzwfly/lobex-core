#pragma once

#include "lobex/kernel/simulation_data_sink.hpp"

#include <filesystem>
#include <fstream>

namespace lobex {

struct SessionJournalConfig {
    bool enabled{};
    std::filesystem::path path{"lobex_output/session.journal"};
    std::size_t flushEveryRecords{65'536};
};



class SessionJournal final : public SimulationDataSink {
public:
    explicit SessionJournal(SessionJournalConfig config);

    void record(const SimulationRecord& record) override;
    void flush() override;

    [[nodiscard]] const std::filesystem::path& path() const;
    [[nodiscard]] std::uint64_t recordsWritten() const;

private:
    SessionJournalConfig config_;
    std::ofstream output_;
    std::uint64_t recordsWritten_{};
    std::size_t recordsSinceFlush_{};
};

}
