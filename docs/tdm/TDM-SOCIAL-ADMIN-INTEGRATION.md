# Match state, team selection, chat and administration

Protocol version4/capabilities31 adds bounded messages for match state, team requests, chat/delivery receipts and administrator commands. The outer TDG2 framing remains readable so earlier clients receive explicit refusal. The authenticated TLS channel supplies the caller; clients cannot nominate another sender or a recipient list.

The native server publishes active and pending rules, relative timers, match result, team scores, individual kills/deaths, pending transfers and authenticated administrator rights. Rule revisions are independent from frequently changing combat pose revisions. Admin commands require the observed match epoch and rule revision. A stale command cannot reset a newer match. Rule limits are60–7200 seconds and1–1000 team kills. Changes apply next match; manual reset applies them immediately. The server rechecks configured principal rights for every command, including retries.

M opens team selection. A valid transfer is queued for the next respawn; the server revalidates balance and capacity. Requests have bounded deduplication and rate limits. TAB shows the team scoreboard. F8 opens administration; users without permission see a denial panel and the server independently rejects their commands.

Y opens global chat and U opens team chat. Text is bounded to256 UTF-8 bytes and validated. Accepted messages retain a server message identity. Delivery is retried with receipt/deduplication; team eligibility is rechecked at delivery and acknowledgement. UI history is bounded to32 messages, displaying the latest six. Chat/menu focus suppresses movement, aiming and firing input.

The server's bounded log worker writes accepted chat and Admin actions to `logs/social.jsonl` beside its configuration, rotating at1MiB with three older files. The engine queues copied records; disk work belongs to the worker. Queue/disk failure eventually rejects new chat/Admin mutations through backpressure. This is a local log, not an externally shipped audit service.

Native validation: `out/tdm-validation/native-session-5hc6divy/report.json` passed with two native clients and six protocol clients. The test checks pre-Hello shot refusal, competitive damage/death/respawn, balancing refusal at4×4, non-Admin denial, staging without changing active rules, immediate reset/new epoch, global/team delivery isolation, accepted server log records, reconnect and empty-room cleanup. Sources stayed unchanged during the run. It does not establish complete arsenal, faction models, human chat input acceptance or playable capacity.

English F10 discovery by direct IP, favorites and authenticated connect/reconnect passed in `out/tdm-validation/menu-native-r_azf0tu/report.json`. Global LAN broadcast remains environment-dependent and is not homologated by this result.

Actual keyboard global/team chat, accepted server logs and English connection/reconnection passed in `menu-native-j89_edwd`. Screenshots show both chat channels and a visible native world after the campaign title fade was suppressed for active TDM roles. F8 denial and TAB screens were captured for review. This does not complete playable combat acceptance.
