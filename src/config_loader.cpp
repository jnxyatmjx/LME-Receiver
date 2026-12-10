#include "lme/config.h"

#include <arpa/inet.h>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace lme::md {

namespace {

std::string stripComment(const std::string& line) {
    bool in_single = false;
    bool in_double = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\'' && !in_double) {
            in_single = !in_single;
        } else if (c == '"' && !in_single) {
            if (i == 0 || line[i - 1] != '\\') {
                in_double = !in_double;
            }
        } else if (c == '#' && !in_single && !in_double) {
            return line.substr(0, i);
        }
    }
    return line;
}

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string unquote(const std::string& s) {
    const std::string t = trim(s);
    if (t.size() >= 2) {
        if ((t.front() == '"' && t.back() == '"') ||
            (t.front() == '\'' && t.back() == '\'')) {
            return t.substr(1, t.size() - 2);
        }
    }
    return t;
}

bool parseBool(const std::string& raw, size_t line_no) {
    const std::string v = unquote(raw);
    if (v == "true" || v == "True" || v == "TRUE" || v == "yes" || v == "1") return true;
    if (v == "false" || v == "False" || v == "FALSE" || v == "no" || v == "0") return false;
    throw std::runtime_error("Invalid boolean value '" + raw + "' at line " + std::to_string(line_no));
}

uint64_t parseUint64(const std::string& raw, size_t line_no) {
    const std::string v = unquote(raw);
    if (v.empty()) {
        throw std::runtime_error("Empty integer value at line " + std::to_string(line_no));
    }
    char* endp = nullptr;
    errno = 0;
    const unsigned long long val = std::strtoull(v.c_str(), &endp, 10);
    if (errno != 0 || endp == v.c_str() || *endp != '\0') {
        throw std::runtime_error("Invalid unsigned integer '" + raw + "' at line " + std::to_string(line_no));
    }
    return static_cast<uint64_t>(val);
}

int parseInt(const std::string& raw, size_t line_no) {
    const std::string v = unquote(raw);
    if (v.empty()) {
        throw std::runtime_error("Empty integer value at line " + std::to_string(line_no));
    }
    char* endp = nullptr;
    errno = 0;
    const long val = std::strtol(v.c_str(), &endp, 10);
    if (errno != 0 || endp == v.c_str() || *endp != '\0') {
        throw std::runtime_error("Invalid integer '" + raw + "' at line " + std::to_string(line_no));
    }
    return static_cast<int>(val);
}

bool splitKeyValue(const std::string& text, std::string& key_out, std::string& val_out) {
    bool in_single = false;
    bool in_double = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\'' && !in_double) in_single = !in_single;
        else if (c == '"' && !in_single) in_double = !in_double;
        else if (c == ':' && !in_single && !in_double) {
            key_out = trim(text.substr(0, i));
            val_out = trim(text.substr(i + 1));
            return !key_out.empty();
        }
    }
    return false;
}

std::map<std::string, std::string> parseFlowMapping(const std::string& flow_text, size_t line_no) {
    std::string t = trim(flow_text);
    if (t.size() < 2 || t.front() != '{' || t.back() != '}') {
        throw std::runtime_error("Malformed flow mapping at line " + std::to_string(line_no));
    }
    std::string inner = t.substr(1, t.size() - 2);
    std::map<std::string, std::string> kv;

    bool in_single = false;
    bool in_double = false;
    size_t seg_start = 0;
    for (size_t i = 0; i <= inner.size(); ++i) {
        const bool at_end = (i == inner.size());
        const char c = at_end ? ',' : inner[i];
        if (!at_end) {
            if (c == '\'' && !in_double) in_single = !in_single;
            else if (c == '"' && !in_single) in_double = !in_double;
        }
        if (at_end || (c == ',' && !in_single && !in_double)) {
            const std::string seg = trim(inner.substr(seg_start, i - seg_start));
            if (!seg.empty()) {
                std::string k, v;
                if (!splitKeyValue(seg, k, v)) {
                    throw std::runtime_error("Invalid key:value in flow mapping at line " + std::to_string(line_no));
                }
                kv[unquote(k)] = unquote(v);
            }
            seg_start = i + 1;
        }
    }
    return kv;
}

ChannelCategory parseCategory(const std::string& v, size_t line_no) {
    if (v == "RefData") return ChannelCategory::RefData;
    if (v == "MarketData") return ChannelCategory::MarketData;
    if (v == "TradeReplay") return ChannelCategory::TradeReplay;
    if (v == "DrControl") return ChannelCategory::DrControl;
    throw std::runtime_error("Unknown channel category '" + v + "' at line " + std::to_string(line_no));
}

BookLevel parseBookLevel(const std::string& v, size_t line_no) {
    if (v.empty() || v == "None") return BookLevel::None;
    if (v == "L1") return BookLevel::L1;
    if (v == "L2") return BookLevel::L2;
    if (v == "L3") return BookLevel::L3;
    throw std::runtime_error("Unknown book_level '" + v + "' at line " + std::to_string(line_no));
}

StreamRole parseStreamRole(const std::string& v, size_t line_no) {
    if (v == "Realtime") return StreamRole::Realtime;
    if (v == "Refresh") return StreamRole::Refresh;
    if (v == "DrSignal") return StreamRole::DrSignal;
    throw std::runtime_error("Unknown stream_role '" + v + "' at line " + std::to_string(line_no));
}

FeedLine parseFeedLine(const std::string& v, size_t line_no) {
    if (v == "A" || v == "LineA") return FeedLine::LineA;
    if (v == "B" || v == "LineB") return FeedLine::LineB;
    throw std::runtime_error("Unknown feed line '" + v + "' at line " + std::to_string(line_no));
}

LogicalChannelConfig buildLogicalChannel(const std::map<std::string, std::string>& m, size_t line_no) {
    LogicalChannelConfig ch;
    auto it_name = m.find("name");
    if (it_name == m.end() || it_name->second.empty()) {
        throw std::runtime_error("logical_channels item missing 'name' near line " + std::to_string(line_no));
    }
    ch.name = it_name->second;
    if (auto it = m.find("category"); it != m.end()) {
        ch.category = parseCategory(it->second, line_no);
    }
    if (auto it = m.find("book_level"); it != m.end()) {
        ch.book_level = parseBookLevel(it->second, line_no);
    }
    if (auto it = m.find("product_group"); it != m.end()) {
        ch.product_group = it->second;
    }
    if (auto it = m.find("depends_on_ref"); it != m.end()) {
        ch.depends_on_ref = it->second;
    }
    return ch;
}

EndpointConfig buildEndpoint(const std::map<std::string, std::string>& m, size_t line_no) {
    EndpointConfig ep;
    auto req = [&](const char* key) -> const std::string& {
        auto it = m.find(key);
        if (it == m.end()) {
            throw std::runtime_error(std::string("endpoints item missing '") + key +
                                     "' near line " + std::to_string(line_no));
        }
        return it->second;
    };

    ep.channel_name = req("channel_name");
    const uint64_t ch_id = parseUint64(req("ch_id"), line_no);
    if (ch_id == 0 || ch_id > 65535) {
        throw std::runtime_error("Invalid ch_id at line " + std::to_string(line_no));
    }
    ep.ch_id = static_cast<uint16_t>(ch_id);
    ep.multicast_ip = req("multicast_ip");

    const uint64_t port = parseUint64(req("port"), line_no);
    if (port == 0 || port > 65535) {
        throw std::runtime_error("Invalid UDP port at line " + std::to_string(line_no));
    }
    ep.port = static_cast<uint16_t>(port);
    ep.stream_role = parseStreamRole(req("stream_role"), line_no);
    if (auto it = m.find("product_group"); it != m.end()) {
        ep.product_group = it->second;
    }
    ep.line = parseFeedLine(req("line"), line_no);
    if (auto it = m.find("enabled"); it != m.end()) {
        ep.enabled = parseBool(it->second, line_no);
    }
    return ep;
}

} // namespace

void resolveAndValidateConfig(ReceiverConfig& cfg) {
    if (cfg.logical_channels.empty()) {
        throw std::runtime_error("Configuration must define at least one logical_channel");
    }
    if (cfg.logical_channels.size() > kMaxLogicalChannels) {
        throw std::runtime_error("Too many logical_channels (exceeds kMaxLogicalChannels)");
    }
    if (cfg.endpoints.size() > kMaxEndpoints) {
        throw std::runtime_error("Too many endpoints (exceeds kMaxEndpoints)");
    }
    if (cfg.persistence.queue_capacity == 0) {
        throw std::runtime_error("persistence.queue_capacity must be non-zero");
    }
    if (cfg.persistence.enabled && cfg.persistence.base_dir.empty()) {
        throw std::runtime_error("persistence.base_dir must not be empty when persistence is enabled");
    }

    std::unordered_map<std::string, LogicalChannelIndex> name_to_idx;
    for (size_t i = 0; i < cfg.logical_channels.size(); ++i) {
        const auto& name = cfg.logical_channels[i].name;
        if (name.empty()) {
            throw std::runtime_error("Logical channel has empty name");
        }
        if (name_to_idx.count(name) > 0) {
            throw std::runtime_error("Duplicate logical channel name: " + name);
        }
        name_to_idx[name] = static_cast<LogicalChannelIndex>(i);
    }

    for (auto& ch : cfg.logical_channels) {
        if (!ch.depends_on_ref.empty()) {
            auto it = name_to_idx.find(ch.depends_on_ref);
            if (it == name_to_idx.end()) {
                throw std::runtime_error("Channel '" + ch.name + "' depends_on_ref '" +
                                         ch.depends_on_ref + "' which does not exist");
            }
            if (cfg.logical_channels[it->second].category != ChannelCategory::RefData) {
                throw std::runtime_error("Channel '" + ch.name + "' depends_on_ref '" +
                                         ch.depends_on_ref + "' which is not category RefData");
            }
            ch.depends_on_ref_idx = it->second;
        } else {
            ch.depends_on_ref_idx = kInvalidChannelIndex;
        }
    }

    std::set<uint64_t> active_routes;
    for (auto& ep : cfg.endpoints) {
        auto it = name_to_idx.find(ep.channel_name);
        if (it == name_to_idx.end()) {
            throw std::runtime_error("Endpoint references unknown channel_name: " + ep.channel_name);
        }
        ep.logical_channel_idx = it->second;

        in_addr addr{};
        if (inet_pton(AF_INET, ep.multicast_ip.c_str(), &addr) != 1) {
            throw std::runtime_error("Invalid endpoint IPv4 address: " + ep.multicast_ip);
        }
        ep.multicast_ip_be = addr.s_addr;

        if (ep.port == 0) {
            throw std::runtime_error("Endpoint port must be non-zero for channel: " + ep.channel_name);
        }

        if (ep.enabled) {
            const uint64_t route_key = (static_cast<uint64_t>(ep.multicast_ip_be) << 16) |
                                       static_cast<uint64_t>(htons(ep.port));
            if (!active_routes.insert(route_key).second) {
                throw std::runtime_error("Duplicate enabled endpoint (ip, port): " +
                                         ep.multicast_ip + ":" + std::to_string(ep.port));
            }
        }
    }
}

ReceiverConfig parseReceiverConfigFromString(const std::string& yaml_text) {
    ReceiverConfig cfg;

    enum class Section {
        Root,
        Exanic,
        RecoveryPolicy,
        Persistence,
        LogicalChannels,
        Endpoints
    };

    Section section = Section::Root;
    std::map<std::string, std::string> pending_item;
    size_t pending_item_line = 0;
    bool has_pending_item = false;

    auto flushPendingItem = [&]() {
        if (!has_pending_item) return;
        if (section == Section::LogicalChannels) {
            cfg.logical_channels.push_back(buildLogicalChannel(pending_item, pending_item_line));
        } else if (section == Section::Endpoints) {
            cfg.endpoints.push_back(buildEndpoint(pending_item, pending_item_line));
        }
        pending_item.clear();
        has_pending_item = false;
    };

    std::istringstream iss(yaml_text);
    std::string raw_line;
    size_t line_no = 0;

    while (std::getline(iss, raw_line)) {
        ++line_no;
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.pop_back();
        }
        const std::string stripped = stripComment(raw_line);
        const std::string trimmed = trim(stripped);
        if (trimmed.empty() || trimmed == "---") {
            continue;
        }

        size_t indent = 0;
        while (indent < stripped.size() && stripped[indent] == ' ') {
            ++indent;
        }

        if (indent == 0 && trimmed[0] != '-') {
            flushPendingItem();
            std::string key, val;
            if (!splitKeyValue(trimmed, key, val)) {
                throw std::runtime_error("Expected top-level key: value at line " + std::to_string(line_no));
            }
            if (val.empty()) {
                if (key == "exanic") section = Section::Exanic;
                else if (key == "recovery_policy") section = Section::RecoveryPolicy;
                else if (key == "persistence") section = Section::Persistence;
                else if (key == "logical_channels") section = Section::LogicalChannels;
                else if (key == "endpoints") section = Section::Endpoints;
                else throw std::runtime_error("Unknown section '" + key + "' at line " + std::to_string(line_no));
            } else {
                section = Section::Root;
                const std::string uval = unquote(val);
                if (key == "receiver_mode") {
                    if (uval == "socket") cfg.receiver_mode = ReceiverMode::Socket;
                    else if (uval == "exanic") cfg.receiver_mode = ReceiverMode::Exanic;
                    else throw std::runtime_error("Invalid receiver_mode '" + uval + "' at line " + std::to_string(line_no));
                } else {
                    throw std::runtime_error("Unknown top-level key '" + key + "' at line " + std::to_string(line_no));
                }
            }
            continue;
        }

        if (section == Section::Exanic) {
            std::string key, val;
            if (!splitKeyValue(trimmed, key, val)) {
                throw std::runtime_error("Invalid exanic mapping entry at line " + std::to_string(line_no));
            }
            const std::string uval = unquote(val);
            if (key == "device") cfg.exanic.device = uval;
            else if (key == "rx_port") cfg.exanic.rx_port = parseInt(val, line_no);
            else if (key == "igmp_interface_ip") cfg.exanic.igmp_interface_ip = uval;
            else if (key == "rfs_subscription_mode") {
                if (uval == "always_joined_soft_gate") {
                    cfg.exanic.rfs_subscription_mode = RfsSubscriptionMode::AlwaysJoinedSoftGate;
                } else if (uval == "on_demand") {
                    cfg.exanic.rfs_subscription_mode = RfsSubscriptionMode::OnDemand;
                } else {
                    throw std::runtime_error("Unknown rfs_subscription_mode '" + uval + "' at line " + std::to_string(line_no));
                }
            } else {
                throw std::runtime_error("Unknown exanic key '" + key + "' at line " + std::to_string(line_no));
            }
        } else if (section == Section::RecoveryPolicy) {
            std::string key, val;
            if (!splitKeyValue(trimmed, key, val)) {
                throw std::runtime_error("Invalid recovery_policy entry at line " + std::to_string(line_no));
            }
            if (key == "startup_mode") cfg.recovery_policy.startup_mode = unquote(val);
            else if (key == "gap_arbitration_wait_ms") cfg.recovery_policy.gap_arbitration_wait_ms = parseUint64(val, line_no);
            else if (key == "rfs_reorder_wait_ms") cfg.recovery_policy.rfs_reorder_wait_ms = parseUint64(val, line_no);
            else if (key == "max_small_gap_msgs") cfg.recovery_policy.max_small_gap_msgs = static_cast<uint32_t>(parseUint64(val, line_no));
            else if (key == "heartbeat_interval_ms") cfg.recovery_policy.heartbeat_interval_ms = parseUint64(val, line_no);
            else if (key == "line_silence_warn_ms") cfg.recovery_policy.line_silence_warn_ms = parseUint64(val, line_no);
            else if (key == "channel_blackout_ms") cfg.recovery_policy.channel_blackout_ms = parseUint64(val, line_no);
            else if (key == "intraday_restart_blackout_ms") cfg.recovery_policy.intraday_restart_blackout_ms = parseUint64(val, line_no);
            else if (key == "rfs_snapshot_interval_expected_ms") cfg.recovery_policy.rfs_snapshot_interval_expected_ms = parseUint64(val, line_no);
            else if (key == "rfs_cycle_timeout_ms") cfg.recovery_policy.rfs_cycle_timeout_ms = parseUint64(val, line_no);
            else if (key == "seq_reset_dedup_window_ms") cfg.recovery_policy.seq_reset_dedup_window_ms = parseUint64(val, line_no);
            else if (key == "realtime_spool_capacity_msgs") cfg.recovery_policy.realtime_spool_capacity_msgs = static_cast<uint32_t>(parseUint64(val, line_no));
            else throw std::runtime_error("Unknown recovery_policy key '" + key + "' at line " + std::to_string(line_no));
        } else if (section == Section::Persistence) {
            std::string key, val;
            if (!splitKeyValue(trimmed, key, val)) {
                throw std::runtime_error("Invalid persistence entry at line " + std::to_string(line_no));
            }
            if (key == "enabled") cfg.persistence.enabled = parseBool(val, line_no);
            else if (key == "base_dir") cfg.persistence.base_dir = unquote(val);
            else if (key == "flush_interval_ms") cfg.persistence.flush_interval_ms = parseUint64(val, line_no);
            else if (key == "queue_capacity") cfg.persistence.queue_capacity = static_cast<size_t>(parseUint64(val, line_no));
            else if (key == "l1") cfg.persistence.l1 = parseBool(val, line_no);
            else if (key == "l2") cfg.persistence.l2 = parseBool(val, line_no);
            else if (key == "trade") cfg.persistence.trade = parseBool(val, line_no);
            else if (key == "instrument_state") cfg.persistence.instrument_state = parseBool(val, line_no);
            else if (key == "indicative_open") cfg.persistence.indicative_open = parseBool(val, line_no);
            else if (key == "eod_stats") cfg.persistence.eod_stats = parseBool(val, line_no);
            else if (key == "contract_def") cfg.persistence.contract_def = parseBool(val, line_no);
            else if (key == "outright_def") cfg.persistence.outright_def = parseBool(val, line_no);
            else if (key == "strategy_def") cfg.persistence.strategy_def = parseBool(val, line_no);
            else if (key == "price_limits") cfg.persistence.price_limits = parseBool(val, line_no);
            else if (key == "instrument_def") cfg.persistence.instrument_def = parseBool(val, line_no);
            else if (key == "tradable_instrument_def") cfg.persistence.tradable_instrument_def = parseBool(val, line_no);
            else if (key == "futures_l3_order_by_order") cfg.persistence.futures_l3_order_by_order = parseBool(val, line_no);
            else if (key == "futures_intraday_stats") cfg.persistence.futures_intraday_stats = parseBool(val, line_no);
            else if (key == "ior_status_orders_trade") cfg.persistence.ior_status_orders_trade = parseBool(val, line_no);
            else if (key == "prm_ref_prices") cfg.persistence.prm_ref_prices = parseBool(val, line_no);
            else if (key == "prm_daily_summary_positions") cfg.persistence.prm_daily_summary_positions = parseBool(val, line_no);
            else if (key == "prm_daily_summary_warrants") cfg.persistence.prm_daily_summary_warrants = parseBool(val, line_no);
            else throw std::runtime_error("Unknown persistence key '" + key + "' at line " + std::to_string(line_no));
        } else if (section == Section::LogicalChannels || section == Section::Endpoints) {
            if (trimmed[0] == '-') {
                flushPendingItem();
                const std::string after_dash = trim(trimmed.substr(1));
                if (!after_dash.empty() && after_dash.front() == '{') {
                    auto flow_map = parseFlowMapping(after_dash, line_no);
                    if (section == Section::LogicalChannels) {
                        cfg.logical_channels.push_back(buildLogicalChannel(flow_map, line_no));
                    } else {
                        cfg.endpoints.push_back(buildEndpoint(flow_map, line_no));
                    }
                } else {
                    has_pending_item = true;
                    pending_item_line = line_no;
                    if (!after_dash.empty()) {
                        std::string k, v;
                        if (!splitKeyValue(after_dash, k, v)) {
                            throw std::runtime_error("Invalid sequence item at line " + std::to_string(line_no));
                        }
                        pending_item[unquote(k)] = unquote(v);
                    }
                }
            } else {
                if (!has_pending_item) {
                    throw std::runtime_error("Unexpected mapping property outside sequence item at line " + std::to_string(line_no));
                }
                std::string k, v;
                if (!splitKeyValue(trimmed, k, v)) {
                    throw std::runtime_error("Invalid sequence item property at line " + std::to_string(line_no));
                }
                pending_item[unquote(k)] = unquote(v);
            }
        } else {
            throw std::runtime_error("Unexpected indented content at line " + std::to_string(line_no));
        }
    }

    flushPendingItem();
    resolveAndValidateConfig(cfg);
    return cfg;
}

ReceiverConfig loadReceiverConfig(const std::string& yaml_path) {
    std::ifstream ifs(yaml_path);
    if (!ifs) {
        throw std::runtime_error("Failed to open YAML config file: " + yaml_path);
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parseReceiverConfigFromString(oss.str());
}

} // namespace lme::md
