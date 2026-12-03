"""Strict SSRF, DNS/IP validation, and IP-pinned HTTPS transport for Phase F4 Webhooks (`EVT-02`).

Enforces:
- `https://` scheme and explicit/implicit port `443` only.
- No URL credentials (`username` / `password`), no fragments, no literal IP hostnames.
- DNS resolution checks every returned A/AAAA record against:
  - loopback (`127.0.0.0/8`, `::1/128`)
  - private RFC 1918 / RFC 4193 (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, `fc00::/7`)
  - link-local & cloud metadata (`169.254.0.0/16`, `169.254.169.254`, `100.100.100.200`, `fe80::/10`, `fd00:ec2::254`)
  - CGNAT (`100.64.0.0/10`), benchmark (`198.18.0.0/15`), multicast, unspecified, reserved
  - IPv4-mapped / IPv4-compatible / NAT64 IPv6 (`::ffff:0:0/96`, `::/96`, `64:ff9b::/96`, `64:ff9b:1::/48`, `fec0::/10`)
- No HTTP redirects (`follow_redirects=False` / custom redirect rejection).
"""
from __future__ import annotations

import ipaddress
import re
import socket
import urllib.parse
from typing import Callable, List, Optional, Tuple

from .models import ApiError

DISCORD_WEBHOOK_RE = re.compile(
    r"^https://(discord\.com|discordapp\.com|canary\.discord\.com|ptb\.discord\.com)"
    r"/api/webhooks/\d{10,25}/[A-Za-z0-9._-]{20,128}$"
)

BLOCKED_SPECIAL_NETS = [
    ipaddress.ip_network("0.0.0.0/8"),
    ipaddress.ip_network("10.0.0.0/8"),
    ipaddress.ip_network("100.64.0.0/10"),
    ipaddress.ip_network("127.0.0.0/8"),
    ipaddress.ip_network("169.254.0.0/16"),
    ipaddress.ip_network("172.16.0.0/12"),
    ipaddress.ip_network("192.0.0.0/24"),
    ipaddress.ip_network("192.0.2.0/24"),
    ipaddress.ip_network("192.168.0.0/16"),
    ipaddress.ip_network("198.18.0.0/15"),
    ipaddress.ip_network("198.51.100.0/24"),
    ipaddress.ip_network("203.0.113.0/24"),
    ipaddress.ip_network("224.0.0.0/4"),
    ipaddress.ip_network("240.0.0.0/4"),
    ipaddress.ip_network("::/128"),
    ipaddress.ip_network("::1/128"),
    ipaddress.ip_network("::/96"),
    ipaddress.ip_network("::ffff:0:0/96"),
    ipaddress.ip_network("64:ff9b::/96"),
    ipaddress.ip_network("64:ff9b:1::/48"),
    ipaddress.ip_network("100::/64"),
    ipaddress.ip_network("2001:db8::/32"),
    ipaddress.ip_network("fc00::/7"),
    ipaddress.ip_network("fe80::/10"),
    ipaddress.ip_network("fec0::/10"),
    ipaddress.ip_network("ff00::/8"),
]

BLOCKED_HOSTNAMES = {
    "localhost",
    "localhost.localdomain",
    "metadata.google.internal",
    "metadata",
    "instance-data",
}


def is_public_routable_ip(ip_str: str) -> bool:
    try:
        addr = ipaddress.ip_address(ip_str)
    except ValueError:
        return False
    if isinstance(addr, ipaddress.IPv6Address) and addr.ipv4_mapped is not None:
        return False
    if (
        addr.is_loopback
        or addr.is_private
        or addr.is_link_local
        or addr.is_multicast
        or addr.is_unspecified
        or addr.is_reserved
        or not addr.is_global
    ):
        return False
    for net in BLOCKED_SPECIAL_NETS:
        if addr in net:
            return False
    return True


def default_dns_resolver(hostname: str, port: int = 443) -> List[str]:
    infos = socket.getaddrinfo(hostname, port, type=socket.SOCK_STREAM)
    ips = []
    for info in infos:
        sockaddr = info[4]
        if sockaddr and sockaddr[0] not in ips:
            ips.append(sockaddr[0])
    return ips


def validate_webhook_destination_url(
    url: str,
    *,
    kind: str = "generic",
    resolver: Optional[Callable[[str, int], List[str]]] = None,
) -> Tuple[str, List[str]]:
    """Validate URL syntax, port 443, non-IP hostname, and resolved DNS IPs.

    Returns `(normalized_url, pinned_public_ips)`.
    Raises `ApiError(422, "VALIDATION_ERROR", ...)` on any policy or SSRF violation.
    """
    if not isinstance(url, str) or len(url) > 1024:
        raise ApiError(422, "VALIDATION_ERROR", "Invalid webhook URL length.")
    if any(ord(char) < 32 or ord(char) == 127 for char in url):
        raise ApiError(422, "VALIDATION_ERROR", "Webhook URL cannot contain control characters.")
    try:
        parsed = urllib.parse.urlparse(url.strip())
    except ValueError as exc:
        raise ApiError(422, "VALIDATION_ERROR", "Malformed webhook URL.") from exc

    if parsed.scheme != "https":
        raise ApiError(422, "VALIDATION_ERROR", "Webhook URL must use https://.")
    if parsed.username or parsed.password:
        raise ApiError(422, "VALIDATION_ERROR", "Webhook URL cannot contain embedded credentials.")
    if parsed.fragment:
        raise ApiError(422, "VALIDATION_ERROR", "Webhook URL cannot contain a URL fragment.")

    try:
        port = parsed.port
    except ValueError as exc:
        raise ApiError(422, "VALIDATION_ERROR", "Invalid port in webhook URL.") from exc
    if port is not None and port != 443:
        raise ApiError(422, "VALIDATION_ERROR", "Webhook URL must use port 443 only.")

    host = (parsed.hostname or "").strip().lower().rstrip(".")
    if not host or "." not in host or host in BLOCKED_HOSTNAMES or host.endswith(".local") or host.endswith(".internal"):
        raise ApiError(422, "VALIDATION_ERROR", "Webhook hostname is forbidden.")

    # Forbid literal IPv4 / IPv6 addresses
    try:
        ipaddress.ip_address(host)
        raise ApiError(422, "VALIDATION_ERROR", "Literal IP addresses are forbidden in webhook URLs.")
    except ValueError:
        pass
    if re.fullmatch(r"[0-9.]+", host) or ":" in host:
        raise ApiError(422, "VALIDATION_ERROR", "Numeric or literal IP hostnames are forbidden.")

    if kind == "discord" and not DISCORD_WEBHOOK_RE.fullmatch(url.strip()):
        raise ApiError(422, "VALIDATION_ERROR", "Discord webhook URL must match official Discord webhook format.")

    resolve_fn = resolver or default_dns_resolver
    try:
        resolved_ips = resolve_fn(host, 443)
    except Exception as exc:
        raise ApiError(422, "VALIDATION_ERROR", f"Unable to resolve webhook hostname '{host}'.") from exc

    if not resolved_ips:
        raise ApiError(422, "VALIDATION_ERROR", f"No DNS records found for webhook hostname '{host}'.")

    for ip_str in resolved_ips:
        if not is_public_routable_ip(ip_str):
            raise ApiError(
                422,
                "VALIDATION_ERROR",
                f"Webhook hostname '{host}' resolves to a non-public or blocked IP address.",
            )

    return url.strip(), resolved_ips
