#pragma once

#include "net/tdm/admin_policy.h"
#include "net/tdm/combat_authority.h"
#include <array>
#include <deque>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace net::tdm::social {
enum class Channel { Global, Team };
struct MessageId {
    ServerRunId run;
    uint64_t epoch = 0, sequence = 0;
    bool operator==(const MessageId&) const = default;
};
struct ChatRequest {
    uint64_t epoch = 0, sequence = 0;
    Channel channel = Channel::Global;
    std::string text;
    bool operator==(const ChatRequest&) const = default;
};
enum class ChatStatus {
    Accepted, InvalidSender, InvalidEpoch, InvalidSequence, StaleSequence,
    ConflictingDuplicate, InvalidText, InvalidName, MissingTeam, RateLimited,
    Backpressure, ClockRegressed, Exhausted
};
struct ChatAck {
    ChatStatus status = ChatStatus::InvalidSender;
    std::optional<MessageId> message;
    bool duplicate = false;
};
struct Message {
    MessageId id;
    ParticipantRef sender;
    std::string sender_name, text;
    Channel channel = Channel::Global;
    std::optional<combat::Team> team;
    std::array<std::optional<ParticipantRef>, kClientCapacity> recipients{};
};
enum class Receipt { Acknowledged, Duplicate, InvalidSender, NotPending };
struct Rules {
    uint32_t duration_seconds = 0, team_kill_limit = 0;
    bool operator==(const Rules&) const = default;
};
enum class AdminKind { StageRules, Reset };
struct AdminRequest {
    uint64_t epoch = 0, request_id = 0;
    AdminKind kind = AdminKind::StageRules;
    Rules rules;
    uint64_t expected_match = 0, expected_revision = 0;
    bool operator==(const AdminRequest&) const = default;
};
enum class AdminStatus {
    Applied, InvalidSender, Denied, InvalidEpoch, InvalidRequest, StaleSequence,
    ConflictingDuplicate, RateLimited, Backpressure, ClockRegressed,
    StaleMatch, StaleRevision, InvalidState, Failed
};
struct AdminOutcome {
    AdminStatus status = AdminStatus::Failed;
    uint64_t match = 0, revision = 0;
};
struct AdminAck {
    AdminStatus status = AdminStatus::InvalidSender;
    uint64_t match = 0, revision = 0;
    bool duplicate = false;
};
struct LogRecord {
    enum class Kind { Chat, Admin } kind = Kind::Chat;
    uint64_t accepted_ms = 0;
    ParticipantRef actor;
    std::string actor_name;
    std::optional<Message> chat;
    std::optional<AdminRequest> command;
    std::optional<AdminOutcome> result;
};

// Scalar-valid UTF-8, no C0/C1 controls, line separators or invisible/bidi
// formatting controls. Never echoes rejected text to an error/log sink.
inline bool ValidText(std::string_view text, size_t maximum = 256) {
    if (text.empty() || text.size() > maximum) return false;
    size_t at = 0;
    while (at < text.size()) {
        const auto first = uint8_t(text[at++]);
        uint32_t scalar = first;
        unsigned continuation = 0;
        uint32_t minimum = 0;
        if (first < 0x80) {}
        else if (first >= 0xC2 && first <= 0xDF) { scalar = first & 0x1F; continuation = 1; minimum = 0x80; }
        else if (first >= 0xE0 && first <= 0xEF) { scalar = first & 0x0F; continuation = 2; minimum = 0x800; }
        else if (first >= 0xF0 && first <= 0xF4) { scalar = first & 7; continuation = 3; minimum = 0x10000; }
        else return false;
        if (text.size() - at < continuation) return false;
        for (unsigned i = 0; i < continuation; ++i) {
            const auto next = uint8_t(text[at++]);
            if ((next & 0xC0) != 0x80) return false;
            scalar = (scalar << 6) | (next & 0x3F);
        }
        if (scalar < minimum || scalar > 0x10FFFF || (scalar >= 0xD800 && scalar <= 0xDFFF) ||
            scalar < 0x20 || (scalar >= 0x7F && scalar <= 0x9F) || scalar == 0xAD ||
            (scalar >= 0x600 && scalar <= 0x605) || scalar == 0x61C || scalar == 0x6DD || scalar == 0x70F ||
            (scalar >= 0x890 && scalar <= 0x891) || scalar == 0x8E2 || scalar == 0x180E ||
            (scalar >= 0x200B && scalar <= 0x200F) ||
            (scalar >= 0x2028 && scalar <= 0x202E) || (scalar >= 0x2060 && scalar <= 0x206F) ||
            scalar == 0xFEFF || (scalar >= 0xFFF9 && scalar <= 0xFFFB) || scalar == 0x110BD || scalar == 0x110CD ||
            (scalar >= 0x13430 && scalar <= 0x1343F) || (scalar >= 0x1BCA0 && scalar <= 0x1BCA3) ||
            (scalar >= 0x1D173 && scalar <= 0x1D17A) || scalar == 0xE0001 ||
            (scalar >= 0xE0020 && scalar <= 0xE007F)) return false;
    }
    return true;
}

// Single authority-thread owner. All callbacks are server-owned, synchronous
// and non-reentrant. The team resolver reads the CURRENT assigned team, never a
// pending transfer or a client-declared recipient list. It may return no team.
// No disk I/O: PopLog transfers a copied record to an external bounded worker;
// that worker owns serialization, file permissions and rotation. Do not call
// this object from the log worker. Backpressure refuses new mutations/chat.
class Social {
public:
    static constexpr size_t kPending = 64, kLogs = 128, kDedup = 16;
    static constexpr unsigned kChatPerSecond = 4, kAdminPerSecond = 8;
    using TeamResolver = std::function<std::optional<combat::Team>(const ParticipantRef&)>;
    using NameResolver = std::function<std::string(const ParticipantRef&)>;
    using AdminExecutor = std::function<AdminOutcome(const ParticipantRef&, const AdminRequest&)>;
    Social(const Participants& participants, const AdminPolicy& policy, ServerRunId run, uint64_t epoch,
           TeamResolver teams, NameResolver names, AdminExecutor admin)
        : participants_(participants), policy_(policy), run_(run), epoch_(epoch),
          teams_(std::move(teams)), names_(std::move(names)), admin_(std::move(admin)) {}
    Social(const Social&) = delete;
    Social& operator=(const Social&) = delete;

    ChatAck SubmitChat(const ParticipantRef& caller, const ChatRequest& request, uint64_t now_ms) {
        if (!Current(caller)) return {ChatStatus::InvalidSender, {}, false};
        if (!Epoch(request.epoch)) return {ChatStatus::InvalidEpoch, {}, false};
        if (!Time(now_ms)) return {ChatStatus::ClockRegressed, {}, false};
        if (!request.sequence) return {ChatStatus::InvalidSequence, {}, false};
        if ((request.channel != Channel::Global && request.channel != Channel::Team) || !ValidText(request.text))
            return {ChatStatus::InvalidText, {}, false};
        auto& owner = State(caller);
        for (const auto& saved : owner.chat) if (saved.request.sequence == request.sequence) {
            if (saved.request != request) return {ChatStatus::ConflictingDuplicate, {}, false};
            return {ChatStatus::Accepted, saved.id, true};
        }
        if (request.sequence <= owner.last_chat) return {ChatStatus::StaleSequence, {}, false};
        if (!Available(owner.chat_rate, now_ms, kChatPerSecond)) return {ChatStatus::RateLimited, {}, false};
        std::optional<combat::Team> team;
        if (request.channel == Channel::Team && !(team = Team(caller))) return {ChatStatus::MissingTeam, {}, false};
        const auto name = Name(caller);
        if (!name) return {ChatStatus::InvalidName, {}, false};
        Sweep();
        if (pending_.size() >= kPending || logs_.size() >= kLogs) return {ChatStatus::Backpressure, {}, false};
        if (last_message_ == std::numeric_limits<uint64_t>::max()) return {ChatStatus::Exhausted, {}, false};
        Message message{{run_, epoch_, last_message_ + 1}, caller, *name, request.text, request.channel, team, {}};
        for (const auto& participant : participants_.Snapshot()) if (participant) {
            if (request.channel == Channel::Global || Team(participant->ref) == team)
                message.recipients[participant->ref.slot] = participant->ref;
        }
        pending_.push_back({message, message.recipients});
        LogRecord log; log.kind = LogRecord::Kind::Chat; log.accepted_ms = now_ms;
        log.actor = caller; log.actor_name = *name; log.chat = message;
        logs_.push_back(std::move(log));
        ++last_message_; owner.last_chat = request.sequence; ++owner.chat_rate.count;
        owner.chat.push_back({request, message.id});
        if (owner.chat.size() > kDedup) owner.chat.pop_front();
        return {ChatStatus::Accepted, message.id, false};
    }
    // Retransmission returns the same copied message until recipient ACK.
    // Every poll/ACK revalidates connection and current team; a reused slot or
    // a player who has switched teams cannot receive an old team message.
    std::optional<Message> PollDelivery(const ParticipantRef& recipient) {
        Sweep();
        if (!Current(recipient)) return {};
        for (const auto& pending : pending_)
            if (pending.remaining[recipient.slot] == recipient) return pending.message;
        return {};
    }
    Receipt Acknowledge(const ParticipantRef& recipient, MessageId id) {
        if (!Current(recipient)) return Receipt::InvalidSender;
        Sweep();
        auto& owner = State(recipient);
        for (const auto& receipt : owner.receipts) if (receipt == id) return Receipt::Duplicate;
        for (auto& pending : pending_) if (pending.message.id == id && pending.remaining[recipient.slot] == recipient) {
            pending.remaining[recipient.slot].reset();
            owner.receipts.push_back(id);
            if (owner.receipts.size() > kDedup) owner.receipts.pop_front();
            Sweep(); return Receipt::Acknowledged;
        }
        return Receipt::NotPending;
    }
    AdminAck ExecuteAdmin(const ParticipantRef& caller, const AdminRequest& request, uint64_t now_ms) {
        if (!Current(caller)) return {AdminStatus::InvalidSender};
        // Must precede dedup lookup as well: revocation applies even to a retry
        // of a command that was accepted while this principal was an Admin.
        if (!policy_.Allows(participants_, caller)) return {AdminStatus::Denied};
        if (!Epoch(request.epoch)) return {AdminStatus::InvalidEpoch};
        if (!Time(now_ms)) return {AdminStatus::ClockRegressed};
        if (!request.request_id || !request.expected_match || !request.expected_revision ||
            (request.kind != AdminKind::StageRules && request.kind != AdminKind::Reset) ||
            (request.kind == AdminKind::StageRules && (!request.rules.duration_seconds || !request.rules.team_kill_limit)) ||
            (request.kind == AdminKind::Reset && request.rules != Rules{})) return {AdminStatus::InvalidRequest};
        auto& owner = State(caller);
        for (const auto& saved : owner.admin) if (saved.request.request_id == request.request_id) {
            if (saved.request != request) return {AdminStatus::ConflictingDuplicate};
            return {saved.result.status, saved.result.match, saved.result.revision, true};
        }
        if (request.request_id <= owner.last_admin) return {AdminStatus::StaleSequence};
        if (!Available(owner.admin_rate, now_ms, kAdminPerSecond)) return {AdminStatus::RateLimited};
        if (logs_.size() >= kLogs) return {AdminStatus::Backpressure};
        const auto name = Name(caller);
        if (!name || !admin_) return {AdminStatus::Failed};
        // Reserve the result/log entries before invoking a mutating callback.
        // A throwing callback is recorded as Failed and will not execute again.
        // Failed does NOT promise rollback: query authority state if a callback
        // may have thrown after changing it. Callback atomicity is its contract.
        owner.admin.push_back({request, {}});
        if (owner.admin.size() > kDedup) owner.admin.pop_front();
        LogRecord log; log.kind = LogRecord::Kind::Admin; log.accepted_ms = now_ms;
        log.actor = caller; log.actor_name = *name; log.command = request;
        logs_.push_back(std::move(log));
        owner.last_admin = request.request_id; ++owner.admin_rate.count;
        AdminOutcome outcome;
        try { outcome = admin_(caller, request); } catch (...) { outcome = {}; }
        // The callback can report only execution outcomes, not fabricate auth.
        if (outcome.status != AdminStatus::Applied && outcome.status != AdminStatus::StaleMatch &&
            outcome.status != AdminStatus::StaleRevision && outcome.status != AdminStatus::InvalidState &&
            outcome.status != AdminStatus::Failed) outcome = {};
        owner.admin.back().result = outcome; logs_.back().result = outcome;
        return {outcome.status, outcome.match, outcome.revision, false};
    }
    std::optional<LogRecord> PopLog() {
        if (logs_.empty()) return {};
        auto log = std::move(logs_.front()); logs_.pop_front(); return log;
    }
    size_t LogCount() const { return logs_.size(); }
    size_t PendingCount() { Sweep(); return pending_.size(); }
    uint64_t Epoch() const { return epoch_; }
    bool AdvanceEpoch(uint64_t next) {
        if (!run_.Valid() || !epoch_ || next <= epoch_) return false;
        epoch_ = next; pending_.clear();
        // Keep message/request counters and logs. Old epoch requests cannot
        // mutate a new match; accepted retries expire after 16 newer commits.
        return true;
    }
private:
    struct Rate { uint64_t window = 0; unsigned count = 0; bool initialized = false; };
    struct SavedChat { ChatRequest request; MessageId id; };
    struct SavedAdmin { AdminRequest request; AdminOutcome result; };
    struct Owner {
        std::optional<ParticipantRef> ref;
        uint64_t last_chat = 0, last_admin = 0;
        Rate chat_rate, admin_rate;
        std::deque<SavedChat> chat;
        std::deque<SavedAdmin> admin;
        std::deque<MessageId> receipts;
    };
    struct Pending {
        Message message;
        std::array<std::optional<ParticipantRef>, kClientCapacity> remaining;
    };
    const Participants& participants_;
    const AdminPolicy& policy_;
    ServerRunId run_;
    uint64_t epoch_ = 0, last_message_ = 0, last_time_ = 0;
    bool have_time_ = false;
    TeamResolver teams_;
    NameResolver names_;
    AdminExecutor admin_;
    std::array<Owner, kClientCapacity> owners_{};
    std::deque<Pending> pending_;
    std::deque<LogRecord> logs_;
    bool Current(const ParticipantRef& ref) const { return ref.run == run_ && participants_.Resolve(ref).has_value(); }
    bool Epoch(uint64_t epoch) const { return run_.Valid() && epoch_ && epoch == epoch_; }
    bool Time(uint64_t now) {
        if (have_time_ && now < last_time_) return false;
        have_time_ = true; last_time_ = now; return true;
    }
    Owner& State(const ParticipantRef& ref) {
        auto& owner = owners_[ref.slot];
        if (owner.ref != ref) { owner = {}; owner.ref = ref; }
        return owner;
    }
    static bool Available(Rate& rate, uint64_t now, unsigned maximum) {
        if (!rate.initialized || now - rate.window >= 1000) { rate = {now, 0, true}; }
        return rate.count < maximum;
    }
    std::optional<combat::Team> Team(const ParticipantRef& owner) const {
        if (!Current(owner) || !teams_) return {};
        std::optional<combat::Team> team;
        try { team = teams_(owner); } catch (...) { return {}; }
        if (team != combat::Team::BlackOps && team != combat::Team::SeventhWave) return {};
        return team;
    }
    std::optional<std::string> Name(const ParticipantRef& owner) const {
        if (!names_) return {};
        std::string name;
        try { name = names_(owner); } catch (...) { return {}; }
        return ValidText(name, 64) ? std::optional{std::move(name)} : std::nullopt;
    }
    void Sweep() {
        for (auto it = pending_.begin(); it != pending_.end();) {
            bool any = false;
            for (auto& recipient : it->remaining) if (recipient) {
                if (!Current(*recipient) || (it->message.channel == Channel::Team && Team(*recipient) != it->message.team))
                    recipient.reset();
                else any = true;
            }
            if (!any) it = pending_.erase(it); else ++it;
        }
    }
};
} // namespace net::tdm::social
