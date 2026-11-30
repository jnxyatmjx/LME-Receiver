#pragma once

#include "lme/common.h"

#include <cstdint>

namespace lme::md {

// Phase-1 null implementation of TCP Retransmission Service client (DESIGN 1.2 & 2.3.4).
// Always reports unavailable so unhealed gaps escalate cleanly to RFS snapshot recovery.
class NullRetransmissionClient final : public IRetransmissionClient {
public:
    NullRetransmissionClient() = default;
    ~NullRetransmissionClient() override = default;

    bool isAvailable() const noexcept override;
    bool requestRetransmit(uint16_t ch_id, uint32_t begin_seq, uint32_t end_seq) noexcept override;
    void onSiteFailoverCompleted() noexcept override;

    uint64_t siteFailoverCount() const noexcept { return site_failover_count_; }

private:
    uint64_t site_failover_count_ = 0;
};

} // namespace lme::md
