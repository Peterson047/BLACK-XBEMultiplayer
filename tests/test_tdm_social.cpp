#include "net/tdm/social.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <memory>
#include <stdexcept>

using namespace net::tdm;
namespace s = net::tdm::social;
namespace {
ServerRunId Run() { ServerRunId run; run.bytes[0] = 1; return run; }
PrincipalId Principal(uint8_t value) { PrincipalId id; id.bytes[0] = value; return id; }
struct Fixture {
    ServerRunId run = Run();
    Participants participants{run};
    AdminPolicy policy;
    std::array<std::optional<combat::Team>, 8> teams{};
    std::array<std::string, 8> names{};
    uint64_t match = 42, revision = 3;
    unsigned resets = 0, stages = 0, calls = 0;
    bool throw_after_apply = false;
    s::Rules pending{600, 50}, active{600, 50};
    s::Social social;
    Fixture() : social(participants, policy, run, 1,
        [this](const ParticipantRef& ref) { return teams[ref.slot]; },
        [this](const ParticipantRef& ref) { return names[ref.slot]; },
        [this](const ParticipantRef&, const s::AdminRequest& request) {
            ++calls;
            if (request.expected_match != match) return s::AdminOutcome{s::AdminStatus::StaleMatch, match, revision};
            if (request.expected_revision != revision) return s::AdminOutcome{s::AdminStatus::StaleRevision, match, revision};
            if (request.kind == s::AdminKind::StageRules) { pending = request.rules; ++stages; }
            else { active = pending; ++resets; ++match; }
            ++revision;
            if (throw_after_apply) throw std::runtime_error("callback failed after mutation");
            return s::AdminOutcome{s::AdminStatus::Applied, match, revision};
        }) {}
    ParticipantRef Add(uint8_t id, combat::Team team = combat::Team::BlackOps) {
        const auto admission = participants.AdmitVerified(Principal(id)); assert(admission.ref);
        teams[admission.ref->slot] = team;
        names[admission.ref->slot] = "player-" + std::to_string(id);
        return *admission.ref;
    }
    void Authorize(uint8_t id) { const std::array<PrincipalId, 1> keys{Principal(id)}; assert(policy.Replace(keys)); }
    s::AdminRequest Command(uint64_t id, s::AdminKind kind = s::AdminKind::Reset) {
        return {1, id, kind, kind == s::AdminKind::StageRules ? s::Rules{900, 70} : s::Rules{}, match, revision};
    }
    void AckAll(s::MessageId id) {
        for (const auto& participant : participants.Snapshot()) if (participant)
            (void)social.Acknowledge(participant->ref, id);
    }
};
void TextValidation() {
    assert(s::ValidText("hello"));
    assert(s::ValidText("ol\xC3\xA1 \xF0\x9F\x98\x80"));
    assert(s::ValidText(std::string(256, 'a')));
    for (const auto& invalid : {
        std::string{}, std::string(257, 'a'), std::string("a\0b", 3), std::string("a\nb"), std::string("\t"),
        std::string("\x7F"), std::string("\xC2\x85"), std::string("\x80"), std::string("\xC0\xAF"),
        std::string("\xC1\xBF"), std::string("\xE0\x80\xAF"), std::string("\xED\xA0\x80"),
        std::string("\xF0\x80\x80\xAF"), std::string("\xF4\x90\x80\x80"), std::string("\xF5\x80\x80\x80"),
        std::string("\xE2\x82"), std::string("\xE2\x80\xAE"), std::string("\xE2\x80\xA8"),
        std::string("\xEF\xBB\xBF"), std::string("\xF3\xA0\x80\x81"), std::string("\xE2!\x80")
    }) assert(!s::ValidText(invalid));
}
void RoutingAndIdentity() {
    Fixture f;
    const auto a = f.Add(1), b = f.Add(2), c = f.Add(3, combat::Team::SeventhWave);
    auto request = s::ChatRequest{1, 1, s::Channel::Global, "hello everyone"};
    const auto accepted = f.social.SubmitChat(a, request, 0);
    assert(accepted.status == s::ChatStatus::Accepted && accepted.message && !accepted.duplicate);
    for (auto recipient : {a, b, c}) {
        auto message = f.social.PollDelivery(recipient);
        assert(message && message->id == accepted.message && message->sender == a);
        assert(message->sender_name == "player-1" && message->text == request.text);
    }
    const auto retry = f.social.SubmitChat(a, request, 0);
    assert(retry.duplicate && retry.message == accepted.message && f.social.LogCount() == 1 && f.social.PendingCount() == 1);
    request.text = "replacement";
    assert(f.social.SubmitChat(a, request, 0).status == s::ChatStatus::ConflictingDuplicate);
    assert(f.social.Acknowledge(a, *accepted.message) == s::Receipt::Acknowledged);
    assert(f.social.Acknowledge(a, *accepted.message) == s::Receipt::Duplicate);
    assert(!f.social.PollDelivery(a) && f.social.PollDelivery(b));
    f.AckAll(*accepted.message); assert(f.social.PendingCount() == 0);
    auto log = f.social.PopLog(); assert(log && log->chat && log->chat->id == accepted.message);
    assert(!f.social.PopLog());

    request = {1, 2, s::Channel::Team, "team only"};
    const auto team = f.social.SubmitChat(a, request, 1);
    assert(team.status == s::ChatStatus::Accepted);
    assert(f.social.PollDelivery(a) && f.social.PollDelivery(b) && !f.social.PollDelivery(c));
    // Authorization is checked again when delivering a previously routed copy.
    f.teams[b.slot] = combat::Team::SeventhWave;
    assert(!f.social.PollDelivery(b));
    assert(f.social.Acknowledge(b, *team.message) == s::Receipt::NotPending);
    f.teams[b.slot] = combat::Team::BlackOps;
    assert(!f.social.PollDelivery(b)); // Revoked pending entitlement is not restored.
    f.teams[c.slot] = combat::Team::BlackOps;
    assert(!f.social.PollDelivery(c)); // New team membership does not replay history.
    assert(f.participants.Remove(a));
    const auto replacement = f.Add(4);
    assert(replacement.slot == a.slot && replacement != a);
    assert(!f.social.PollDelivery(a) && !f.social.PollDelivery(replacement));
    assert(f.social.SubmitChat(a, {1, 3, s::Channel::Team, "stale"}, 2).status == s::ChatStatus::InvalidSender);
    assert(f.social.Acknowledge(a, *team.message) == s::Receipt::InvalidSender);
    assert(f.social.SubmitChat(replacement, {1, 1, s::Channel::Global, "fresh connection"}, 2).status == s::ChatStatus::Accepted);
    assert(!f.social.PollDelivery(a));
}
void RateTimeAndEpoch() {
    Fixture f; const auto a = f.Add(1);
    for (uint64_t i = 1; i <= s::Social::kChatPerSecond; ++i)
        assert(f.social.SubmitChat(a, {1, i, s::Channel::Global, "burst"}, 100).status == s::ChatStatus::Accepted);
    const auto request = s::ChatRequest{1, 5, s::Channel::Global, "after rate"};
    assert(f.social.SubmitChat(a, request, 1099).status == s::ChatStatus::RateLimited);
    assert(f.social.SubmitChat(a, {1, 1, s::Channel::Global, "burst"}, 1099).duplicate);
    assert(f.social.SubmitChat(a, request, 99).status == s::ChatStatus::ClockRegressed);
    assert(f.social.SubmitChat(a, request, 1100).status == s::ChatStatus::Accepted);
    auto changed = request; changed.sequence = 0;
    assert(f.social.SubmitChat(a, changed, 1100).status == s::ChatStatus::InvalidSequence);
    assert(f.social.AdvanceEpoch(2) && !f.social.AdvanceEpoch(2));
    assert(!f.social.PollDelivery(a));
    assert(f.social.SubmitChat(a, request, 1100).status == s::ChatStatus::InvalidEpoch);
    assert(f.social.SubmitChat(a, {2, 6, s::Channel::Global, "new epoch"}, 1100).message->sequence == 6);
    assert(f.social.SubmitChat(a, {2, 5, s::Channel::Global, "old sequence"}, 1100).status == s::ChatStatus::ConflictingDuplicate);
    f.teams[a.slot].reset();
    assert(f.social.SubmitChat(a, {2, 7, s::Channel::Team, "no team"}, 1100).status == s::ChatStatus::MissingTeam);
    f.names[a.slot] = "forged\nlog";
    assert(f.social.SubmitChat(a, {2, 7, s::Channel::Global, "name"}, 1100).status == s::ChatStatus::InvalidName);
}
void BackpressureAndCache() {
    Fixture f; const auto a = f.Add(1);
    for (uint64_t sequence = 1; sequence <= s::Social::kPending; ++sequence)
        assert(f.social.SubmitChat(a, {1, sequence, s::Channel::Global, "queued"}, sequence * 1000).status == s::ChatStatus::Accepted);
    assert(f.social.PendingCount() == s::Social::kPending);
    assert(f.social.SubmitChat(a, {1, 65, s::Channel::Global, "bounded"}, 65000).status == s::ChatStatus::Backpressure);
    assert(f.social.SubmitChat(a, {1, 1, s::Channel::Global, "queued"}, 65000).status == s::ChatStatus::StaleSequence);
    assert(f.social.SubmitChat(a, {1, 64, s::Channel::Global, "queued"}, 65000).duplicate);
    // Connection retirement lets a slow recipient's pending queue be reclaimed.
    assert(f.participants.Remove(a)); assert(f.social.PendingCount() == 0);

    Fixture logged; const auto writer = logged.Add(1); logged.Authorize(1);
    for (uint64_t sequence = 1; sequence <= s::Social::kLogs; ++sequence) {
        const auto ack = logged.social.SubmitChat(writer, {1, sequence, s::Channel::Global, "log"}, sequence * 1000);
        assert(ack.status == s::ChatStatus::Accepted); logged.AckAll(*ack.message);
    }
    assert(logged.social.LogCount() == s::Social::kLogs && logged.social.PendingCount() == 0);
    auto request = s::ChatRequest{1, 129, s::Channel::Global, "backpressure"};
    assert(logged.social.SubmitChat(writer, request, 129000).status == s::ChatStatus::Backpressure);
    assert(logged.social.ExecuteAdmin(writer, logged.Command(1), 129000).status == s::AdminStatus::Backpressure);
    assert(logged.calls == 0 && logged.resets == 0);
    assert(logged.social.PopLog());
    assert(logged.social.SubmitChat(writer, request, 129000).status == s::ChatStatus::Accepted);
    assert(logged.social.LogCount() == s::Social::kLogs);
}
void AdminAuthorizationAndDedup() {
    Fixture f; const auto admin = f.Add(1), ordinary = f.Add(2);
    const auto request = f.Command(1, s::AdminKind::StageRules);
    // First player has no implicit permission.
    assert(f.social.ExecuteAdmin(admin, request, 0).status == s::AdminStatus::Denied);
    f.Authorize(1);
    assert(f.social.ExecuteAdmin(ordinary, request, 0).status == s::AdminStatus::Denied);
    assert(f.social.ExecuteAdmin(admin, request, 0).status == s::AdminStatus::Applied);
    assert(f.stages == 1 && f.pending == (s::Rules{900, 70}) && f.active == (s::Rules{600, 50}));
    assert(f.social.ExecuteAdmin(admin, request, 0).duplicate && f.calls == 1);
    assert(f.policy.Replace({}));
    assert(f.social.ExecuteAdmin(admin, request, 0).status == s::AdminStatus::Denied && f.calls == 1);
    f.Authorize(1);
    auto changed = request; changed.rules.duration_seconds++;
    assert(f.social.ExecuteAdmin(admin, changed, 0).status == s::AdminStatus::ConflictingDuplicate);
    auto reset = f.Command(2);
    assert(f.social.ExecuteAdmin(admin, reset, 0).status == s::AdminStatus::Applied);
    assert(f.resets == 1 && f.active == f.pending && f.match == 43);
    assert(f.social.ExecuteAdmin(admin, reset, 0).duplicate && f.resets == 1);
    auto stale = f.Command(3); --stale.expected_match;
    assert(f.social.ExecuteAdmin(admin, stale, 0).status == s::AdminStatus::StaleMatch);
    assert(f.social.ExecuteAdmin(admin, stale, 0).duplicate && f.resets == 1);
    stale = f.Command(4); --stale.expected_revision;
    assert(f.social.ExecuteAdmin(admin, stale, 0).status == s::AdminStatus::StaleRevision);
    auto invalid = f.Command(5, s::AdminKind::StageRules); invalid.rules.duration_seconds = 0;
    assert(f.social.ExecuteAdmin(admin, invalid, 0).status == s::AdminStatus::InvalidRequest);
    invalid = f.Command(5); invalid.rules.team_kill_limit = 10;
    assert(f.social.ExecuteAdmin(admin, invalid, 0).status == s::AdminStatus::InvalidRequest);
    assert(f.participants.Remove(admin)); const auto replacement = f.Add(3);
    assert(replacement.slot == admin.slot);
    assert(f.social.ExecuteAdmin(admin, reset, 0).status == s::AdminStatus::InvalidSender);
    assert(f.social.ExecuteAdmin(replacement, reset, 0).status == s::AdminStatus::Denied);
    assert(f.social.LogCount() == 4);
}
void AdminFailureRateAndSequence() {
    Fixture f; const auto admin = f.Add(1); f.Authorize(1);
    f.throw_after_apply = true;
    auto request = f.Command(1);
    assert(f.social.ExecuteAdmin(admin, request, 0).status == s::AdminStatus::Failed);
    assert(f.resets == 1);
    assert(f.social.ExecuteAdmin(admin, request, 0).duplicate && f.resets == 1);
    f.throw_after_apply = false;
    for (uint64_t id = 2; id <= s::Social::kAdminPerSecond; ++id)
        assert(f.social.ExecuteAdmin(admin, f.Command(id), 0).status == s::AdminStatus::Applied);
    assert(f.social.ExecuteAdmin(admin, f.Command(9), 999).status == s::AdminStatus::RateLimited);
    assert(f.social.ExecuteAdmin(admin, f.Command(9), 998).status == s::AdminStatus::ClockRegressed);
    assert(f.social.ExecuteAdmin(admin, f.Command(9), 1000).status == s::AdminStatus::Applied);
    auto epoch = f.Command(10); assert(f.social.AdvanceEpoch(2));
    assert(f.social.ExecuteAdmin(admin, epoch, 1000).status == s::AdminStatus::InvalidEpoch);
    // A maximum client sequence is accepted once and never wraps to zero.
    Fixture end; const auto writer = end.Add(1);
    const auto maximum = std::numeric_limits<uint64_t>::max();
    assert(end.social.SubmitChat(writer, {1, maximum, s::Channel::Global, "last"}, 0).status == s::ChatStatus::Accepted);
    assert(end.social.SubmitChat(writer, {1, maximum, s::Channel::Global, "last"}, 0).duplicate);
    assert(end.social.SubmitChat(writer, {1, 1, s::Channel::Global, "wrapped"}, 0).status == s::ChatStatus::StaleSequence);
    Fixture evicted; const auto authority = evicted.Add(1); evicted.Authorize(1);
    const auto first = evicted.Command(1);
    for (uint64_t id = 1; id <= 17; ++id)
        assert(evicted.social.ExecuteAdmin(authority, evicted.Command(id), id * 1000).status == s::AdminStatus::Applied);
    assert(evicted.social.ExecuteAdmin(authority, first, 18000).status == s::AdminStatus::StaleSequence);
    assert(evicted.resets == 17);
}
} // namespace
int main() {
    TextValidation(); RoutingAndIdentity(); RateTimeAndEpoch(); BackpressureAndCache();
    AdminAuthorizationAndDedup(); AdminFailureRateAndSequence();
    std::puts("TDM social: current identity/team routing, UTF-8, ACK/dedup, revocation, epochs, rate/time and log backpressure passed");
}
