#!/usr/bin/env python3
"""Discord notices for the live BLACK Online 0.6 release, read from logs.

Runs on the VPS host (the release's native and bridge containers sit on an
internal network with no way out). It follows `docker logs` of
<project>-native-1 and <project>-bridge-1 (or local log files via
--native-log/--bridge-log for local testing) and posts tactical BLACK 0.6
Discord embeds to a webhook:

- TDM joins: batched over BLACK_NOTIFY_BATCH_SECONDS (default 60 s) when the
  dedicated server logs `NetworkManager: Client N (<name>) joined from <ip>`
  (rejoins skipped, IP addresses never posted, sanitized names).
- Campaign Co-op rooms: posted when the relay logs `coop: room <code> created`,
  throttled to at most one per BLACK_NOTIFY_COOP_SECONDS.
- TDM match results: posted once per completed match when the host logs
  `pvp: match side=host id=<id> phase=3 reason=<r> winner=<w> score=<a>,<b>`
  (abandoned and 0-0 matches are skipped).
- Active map tracking: follows `console: map=<id> (<name>)` and
  `coop: map change to <id> (<name>)`.

At most BLACK_NOTIFY_HOURLY messages per hour; Discord's 429 retry_after is
honoured; all mentions are disabled (`allowed_mentions: {"parse": []}`).
The webhook URL comes only from the environment, never from the repository.

Only the Python standard library.
"""
import argparse
import datetime
import json
import logging
import os
import queue
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

JOIN = re.compile(r'NetworkManager: Client \d+ \((?P<name>.*)\) joined from \S+(?P<rejoin> \(rejoin\))?\s*$')
COOP = re.compile(r'coop: room (?P<code>[A-Z0-9]{4,12}) created\b')
MAP_LINE = re.compile(r'(?:console: map=\d+|coop: map change to \d+)\s+\((?P<map>[^()]{1,64})\)')
MATCH_END = re.compile(
    r'pvp: match side=host id=(?P<id>\d+) phase=3 reason=(?P<reason>\d+) '
    r'winner=(?P<winner>\d+) score=(?P<a>\d+),(?P<b>\d+)\b'
)
WEBHOOK_URL = re.compile(
    r'^https://(discord\.com|discordapp\.com|canary\.discord\.com|ptb\.discord\.com)'
    r'/api/webhooks/\d{10,25}/[A-Za-z0-9._-]{20,128}$'
)
NAME_MAX = 24
DEFAULT_MAP = 'Veblensk City Street'

# BLACK 0.6 tactical palette (mirrors src/common/ui_theme.h)
COLOR_GOLD = 0xD4AF5F    # Signature brass/gold — TDM deployment & Draw
COLOR_ALLY = 0x5C9BE6    # Tactical blue — Campaign Co-op & Black Ops Victory
COLOR_DANGER = 0xD9594C  # Tactical red — Seventh Wave Victory


def valid_webhook_url(url):
    """Strict Discord webhook URL check (prevents SSRF to non-Discord or internal hosts)."""
    return bool(isinstance(url, str) and WEBHOOK_URL.fullmatch(url))


def clean_name(name):
    """A player's nickname as plain text: no control characters, mentions or markdown."""
    name = ''.join(c for c in name if c.isprintable()).strip()[:NAME_MAX] or 'Someone'
    name = re.sub(r'([\\*_~`|>#\[\]()<:-])', r'\\\1', name)
    return name.replace('@', '@\u200b')


def join_names(names):
    bold = [f'**{n}**' for n in names[:4]]
    rest = len(names) - len(bold)
    if rest:
        return f'{", ".join(bold)} and {rest} more'
    return bold[0] if len(bold) == 1 else f'{", ".join(bold[:-1])} and {bold[-1]}'


def is_public_https(url):
    try:
        parsed = urllib.parse.urlparse(url)
    except ValueError:
        return False
    host = (parsed.hostname or '').lower()
    return (
        parsed.scheme == 'https'
        and bool(host)
        and '.' in host
        and host not in {'localhost', '127.0.0.1'}
    )


def utc_iso():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def play_cta(site, label):
    if is_public_https(site):
        return f'▶ **[{label}]({site})**'
    return f'▶ **{label}:** `{site}`'


def build_embed(site, author_label, title, description, color, fields, footer, timestamp=None):
    author = {'name': author_label}
    if is_public_https(site):
        author['url'] = site
    return {
        'author': author,
        'title': title,
        'description': description,
        'color': color,
        'fields': fields,
        'footer': {'text': footer},
        'timestamp': timestamp or utc_iso(),
    }


def make_payload(embed, username='BLACK Online'):
    return {
        'username': username,
        'allowed_mentions': {'parse': []},
        'embeds': [embed],
    }


class Notifier:
    """Turns log lines into Discord payloads; time and sending are injected for tests."""

    def __init__(self, send, site, clock=time.monotonic, now_iso=utc_iso, player_seconds=600,
                 batch_seconds=60, coop_seconds=60, hourly=20, username='BLACK Online'):
        self.send, self.site, self.clock, self.now_iso = send, site, clock, now_iso
        self.player_seconds, self.batch_seconds = player_seconds, batch_seconds
        self.coop_seconds, self.hourly = coop_seconds, hourly
        self.username = username
        self.current_map = DEFAULT_MAP
        self.last_player = {}      # name key -> time of its last notice
        self.pending = []          # names waiting for the batch to close
        self.batch_started = None
        self.last_coop = None
        self.reported_matches = set()
        self.sent = []             # times of messages in the last hour

    def line(self, source, text):
        now = self.clock()
        if source == 'native':
            map_match = MAP_LINE.search(text)
            if map_match:
                self.current_map = map_match.group('map').strip() or DEFAULT_MAP
            join_match = JOIN.search(text)
            if join_match and not join_match.group('rejoin'):
                self.join(join_match.group('name'), now)
            end_match = MATCH_END.search(text)
            if end_match:
                self.match_result(
                    int(end_match.group('id')),
                    int(end_match.group('reason')),
                    int(end_match.group('winner')),
                    int(end_match.group('a')),
                    int(end_match.group('b')),
                )
        elif source == 'bridge':
            match = COOP.search(text)
            if match:
                self.coop(match.group('code'), now)
        self.tick()

    def join(self, raw, now):
        name = clean_name(raw)
        key = name.casefold()
        last = self.last_player.get(key)
        if last is not None and now - last < self.player_seconds:
            return
        if any(n.casefold() == key for n in self.pending):
            return
        self.last_player[key] = now
        self.pending.append(name)
        if self.batch_started is None:
            self.batch_started = now

    def coop(self, code, now):
        if self.last_coop is not None and now - self.last_coop < self.coop_seconds:
            return
        self.last_coop = now
        embed = build_embed(
            site=self.site,
            author_label='BLACK Online 0.6 · Campaign Co-op',
            title='🤝 Campaign Co-op Room Open',
            description=(
                'A co-op squad is forming! Enter the room code below to drop straight into '
                'the host\'s campaign mission.\n\n'
                + play_cta(self.site, 'Open BLACK in Browser')
            ),
            color=COLOR_ALLY,
            fields=[
                {'name': 'Room Code', 'value': f'**`{code}`**', 'inline': True},
                {'name': 'How to Join', 'value': '`F10 → Campaign Co-op → Join a Room`', 'inline': True},
            ],
            footer='BLACK Online 0.6 · Seamless Campaign Co-op',
            timestamp=self.now_iso(),
        )
        self.post(make_payload(embed, self.username))

    def match_result(self, match_id, reason, winner, score_a, score_b):
        # Skip abandoned/interrupted matches (reason=3), empty 0-0 rounds, and duplicates.
        if reason == 3 or (score_a == 0 and score_b == 0) or match_id in self.reported_matches:
            return
        self.reported_matches.add(match_id)
        if len(self.reported_matches) > 256:
            self.reported_matches.clear()
            self.reported_matches.add(match_id)

        if winner == 1:
            color, title = COLOR_ALLY, '🏆 Black Ops Victory'
        elif winner == 2:
            color, title = COLOR_DANGER, '🏆 Seventh Wave Victory'
        else:
            color, title = COLOR_GOLD, '⚖️ Match Ended in a Draw'

        outcome = {1: 'Frag Limit Reached', 2: 'Time Expired'}.get(reason, 'Match Completed')
        embed = build_embed(
            site=self.site,
            author_label='BLACK Online 0.6 · Match Result',
            title=title,
            description=(
                f'**Black Ops**  `{score_a}`  —  `{score_b}`  **Seventh Wave**\n\n'
                + play_cta(self.site, 'Jump into the next match')
            ),
            color=color,
            fields=[
                {'name': 'Map', 'value': f'`{self.current_map}`', 'inline': True},
                {'name': 'Outcome', 'value': f'`{outcome}`', 'inline': True},
            ],
            footer=f'BLACK Online 0.6 · Match #{match_id}',
            timestamp=self.now_iso(),
        )
        self.post(make_payload(embed, self.username))

    def tick(self):
        """Closes the TDM batch once its window has passed; call it regularly."""
        now = self.clock()
        if self.batch_started is not None and now - self.batch_started >= self.batch_seconds:
            names, self.pending, self.batch_started = self.pending, [], None
            title = '🎯 Operator Deployed' if len(names) == 1 else '🎯 Operators Deployed'
            embed = build_embed(
                site=self.site,
                author_label='BLACK Online 0.6 · Team Deathmatch',
                title=title,
                description=(
                    f'{join_names(names)} entered **Team Deathmatch**.\n\n'
                    + play_cta(self.site, 'Play in Browser')
                ),
                color=COLOR_GOLD,
                fields=[
                    {'name': 'Map', 'value': f'`{self.current_map}`', 'inline': True},
                    {'name': 'How to Join', 'value': '`F10 → Multiplayer → Join Match`', 'inline': True},
                ],
                footer='BLACK Online 0.6 · Team Deathmatch',
                timestamp=self.now_iso(),
            )
            self.post(make_payload(embed, self.username))
        cutoff = now - self.player_seconds * 2
        for key in [k for k, t in self.last_player.items() if t < cutoff]:
            del self.last_player[key]

    def post(self, payload):
        now = self.clock()
        self.sent = [t for t in self.sent if now - t < 3600]
        if len(self.sent) >= self.hourly:
            title = payload.get('embeds', [{}])[0].get('title', 'notice')
            logging.warning('hourly cap reached, dropped: %s', title)
            return
        self.sent.append(now)
        self.send(payload)


class Webhook:
    """Posts on its own thread, so a slow Discord never holds the log readers."""

    def __init__(self, url, dry_run=False):
        self.url, self.dry_run = url, dry_run
        self.queue = queue.Queue(maxsize=50)
        threading.Thread(target=self.run, daemon=True).start()

    def __call__(self, payload):
        try:
            self.queue.put_nowait(payload)
        except queue.Full:
            logging.warning('send queue full, dropped notice')

    def run(self):
        while True:
            payload = self.queue.get()
            if self.dry_run:
                print(json.dumps(payload, ensure_ascii=False, indent=2), flush=True)
                continue
            for _ in range(5):
                wait = self.post(payload)
                if wait is None:
                    break
                time.sleep(wait)

    def post(self, payload):
        """None when done (sent or given up); seconds to wait before a retry."""
        body = json.dumps(payload, ensure_ascii=False).encode('utf-8')
        request = urllib.request.Request(self.url, data=body, method='POST', headers={
            'Content-Type': 'application/json', 'User-Agent': 'black-discord-notify/2'})
        try:
            with urllib.request.urlopen(request, timeout=15):
                title = payload.get('embeds', [{}])[0].get('title', 'notice')
                logging.info('posted: %s', title)
                return None
        except urllib.error.HTTPError as error:
            if error.code == 429:
                try:
                    return min(60.0, float(json.load(error).get('retry_after', 5)))
                except (ValueError, AttributeError):
                    return 5.0
            try:
                detail = error.read().decode('utf-8', errors='replace')[:200]
            except OSError:
                detail = ''
            logging.error('webhook answered %s (%s); message dropped', error.code, detail)
            return None
        except (urllib.error.URLError, OSError) as error:
            logging.warning('webhook unreachable (%s); retrying', error)
            return 10.0


def follow(container, source, lines):
    """Feeds `docker logs -f` of one container forever, restarting it when it ends."""
    while True:
        try:
            process = subprocess.Popen(['docker', 'logs', '--follow', '--tail', '0', container],
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                       errors='replace')
            for text in process.stdout:
                lines.put((source, text.rstrip('\r\n')))
            process.wait()
            logging.warning('docker logs %s ended (%s); following again in 10 s', container, process.returncode)
        except OSError as error:
            logging.error('cannot run docker logs %s: %s', container, error)
        time.sleep(10)


def follow_file(path, source, lines):
    """Tails a local log file (for local testing outside Docker)."""
    pos = None
    while True:
        try:
            with open(path, 'r', encoding='utf-8', errors='replace') as f:
                if pos is None:
                    f.seek(0, os.SEEK_END)
                else:
                    f.seek(0, os.SEEK_END)
                    if f.tell() >= pos:
                        f.seek(pos)
                    else:
                        f.seek(0)
                while True:
                    text = f.readline()
                    if text:
                        pos = f.tell()
                        lines.put((source, text.rstrip('\r\n')))
                    else:
                        try:
                            size = os.path.getsize(path)
                        except OSError:
                            break
                        if pos is not None and size < pos:
                            pos = 0
                            break
                        time.sleep(0.25)
        except OSError as error:
            logging.warning('waiting for log file %s (%s)', path, error)
            time.sleep(1)


def main():
    env = os.environ.get
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--project', default=env('BLACK_NOTIFY_PROJECT'),
                        help='docker compose project of the live release, e.g. black-v06-bf09d85')
    parser.add_argument('--native-log', help='local native server log file to tail (instead of docker logs)')
    parser.add_argument('--bridge-log', help='local web_bridge log file to tail (instead of docker logs)')
    parser.add_argument('--site', default=env('BLACK_NOTIFY_SITE', 'https://example.com/'))
    parser.add_argument('--username', default=env('BLACK_NOTIFY_USERNAME', 'BLACK Online'))
    parser.add_argument('--batch-seconds', type=float, default=float(env('BLACK_NOTIFY_BATCH_SECONDS', '60')),
                        help='TDM join batching window in seconds (default: 60)')
    parser.add_argument('--stdin', action='store_true',
                        help='read "native|<line>" / "bridge|<line>" from stdin instead of docker (tests)')
    parser.add_argument('--dry-run', action='store_true', help='print the payloads instead of posting them')
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format='%(levelname)s %(message)s')

    url = env('BLACK_DISCORD_WEBHOOK', '')
    if not args.dry_run and not valid_webhook_url(url):
        sys.exit('BLACK_DISCORD_WEBHOOK must be a https://discord.com/api/webhooks/<id>/<token> URL')
    using_files = bool(args.native_log or args.bridge_log)
    if not args.stdin and not using_files and not args.project:
        sys.exit('set BLACK_NOTIFY_PROJECT (or --project, --native-log/--bridge-log, or --stdin)')

    webhook = Webhook(url, dry_run=args.dry_run)
    notifier = Notifier(webhook, args.site,
                        player_seconds=float(env('BLACK_NOTIFY_PLAYER_SECONDS', '600')),
                        batch_seconds=args.batch_seconds,
                        coop_seconds=float(env('BLACK_NOTIFY_COOP_SECONDS', '60')),
                        hourly=int(env('BLACK_NOTIFY_HOURLY', '20')),
                        username=args.username)
    lines = queue.Queue()
    if args.stdin:
        def from_stdin():
            for text in sys.stdin:
                source, _, rest = text.rstrip('\r\n').partition('|')
                lines.put((source, rest))
            lines.put(None)
        threading.Thread(target=from_stdin, daemon=True).start()
    elif using_files:
        if args.native_log:
            threading.Thread(target=follow_file, args=(args.native_log, 'native', lines), daemon=True).start()
            logging.info('tailing native log: %s', args.native_log)
        if args.bridge_log:
            threading.Thread(target=follow_file, args=(args.bridge_log, 'bridge', lines), daemon=True).start()
            logging.info('tailing bridge log: %s', args.bridge_log)
    else:
        for source in ('native', 'bridge'):
            threading.Thread(target=follow, args=(f'{args.project}-{source}-1', source, lines), daemon=True).start()
        logging.info('following %s-native-1 and %s-bridge-1', args.project, args.project)

    while True:
        try:
            item = lines.get(timeout=1)
        except queue.Empty:
            notifier.tick()
            continue
        if item is None:  # stdin ended: close the batch now and let the sender drain
            notifier.batch_seconds = 0
            notifier.tick()
            time.sleep(1 if args.dry_run else 5)
            return
        notifier.line(*item)


if __name__ == '__main__':
    main()
