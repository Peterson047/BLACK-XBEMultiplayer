# Discord notices

Included in the 0.6 worktree from `33d6b20` (the existing `seamless-coop`
integration). This import does not install or restart the production service.
The current adapter reads logs; the planned authenticated event/API integration
is documented in [APIs and security](../../docs/API-IDENTIDADE-SEGURANCA-0.6.md).
The configuration panel must never receive the webhook secret or access to
Docker, the host console, or the log-reader's privileges.

`black_discord_notify.py` runs on the VPS host as `black-discord-notify.service`.
It follows `docker logs` of the live release's `native` and `bridge` containers
(they sit on an internal network and cannot reach Discord themselves) and posts:

- **TDM joins:** `NetworkManager: Client N (<name>) joined from …` → tactical gold embed (**Operators Deployed**) with the active map, clickable browser link, and `F10 → Multiplayer → Join Match`. Rejoins skipped, IPs never posted, one notice per name per 10 min, joins within 60 s batched in one embed.
- **Campaign Co-op rooms:** `coop: room <code> created` → tactical blue embed (**Campaign Co-op Room Open**) with highlighted room code and `F10 → Campaign Co-op → Join a Room`, throttled to at most one per 60 s.
- **TDM match results:** `pvp: match side=host id=<id> phase=3 …` → colored embed (**Black Ops Victory** / **Seventh Wave Victory** / **Draw**) with score, map and outcome (abandoned and `0-0` matches skipped, deduplicated by match ID).
- **Safety:** at most 20 messages/hour; Discord 429 `retry_after` honoured; mentions disabled (`allowed_mentions: []`); strict `valid_webhook_url()` SSRF validation.
- **Local testing:** pass `--native-log <file> --bridge-log <file> --batch-seconds 5` (with `--dry-run` or a test `BLACK_DISCORD_WEBHOOK`) to tail local processes outside Docker.

The webhook URL lives only in `/etc/black/discord-notify.env` (mode 600) on the VPS.

## Install

```sh
install -D -m 755 black_discord_notify.py /usr/local/lib/black/black_discord_notify.py
install -D -m 600 discord-notify.env.example /etc/black/discord-notify.env   # then edit it
install -m 644 black-discord-notify.service /etc/systemd/system/
systemctl daemon-reload && systemctl enable --now black-discord-notify
journalctl -u black-discord-notify -f
```

**At every promotion** set `BLACK_NOTIFY_PROJECT` to the new root project and
`systemctl restart black-discord-notify`.

## Test

```sh
python3 tests/test_discord_notify.py
printf 'native|NetworkManager: Client 1 (A) joined from 1.2.3.4:5\nbridge|coop: room ABC234 created (x)\n' |
  python3 deploy/discord-notify/black_discord_notify.py --stdin --dry-run
```
