#include "lme/recovery/null_retransmission_client.h"

namespace lme::md {

bool NullRetransmissionClient::isAvailable() const noexcept {
    return false;
}

bool NullRetransmissionClient::requestRetransmit(uint16_t /*ch_id*/,
                                                 uint32_t /*begin_seq*/,
                                                 uint32_t /*end_seq*/) noexcept {
    return false;
}

void NullRetransmissionClient::onSiteFailoverCompleted() noexcept {
    ++site_failover_count_;
}

} // namespace lme::md
