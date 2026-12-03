"""Isolated token-bucket rate limiter for BLACK 0.6 Phase F4 Control Plane.

Enforces separate buckets for anonymous bootstrap, public status, authenticated
players, ticket issuance, admin login/MFA, and global planes so unauthenticated
floods never starve authenticated or admin operations.
"""
from __future__ import annotations

import math
import threading
import time
from typing import Dict, Tuple

from .models import ApiError


class TokenBucketLimiter:
    def __init__(self, time_fn=time.monotonic) -> None:
        self._time_fn = time_fn
        self._lock = threading.Lock()
        self._buckets: Dict[str, Tuple[float, float]] = {}

    def reset(self) -> None:
        with self._lock:
            self._buckets.clear()

    def check(self, bucket_key: str, rate_per_minute: float, burst: float | None = None) -> None:
        if burst is None:
            burst = max(1.0, rate_per_minute)
        rate_per_sec = rate_per_minute / 60.0
        now = self._time_fn()
        with self._lock:
            tokens, stamp = self._buckets.get(bucket_key, (burst, now))
            elapsed = max(0.0, now - stamp)
            tokens = min(burst, tokens + elapsed * rate_per_sec)
            if tokens < 1.0:
                needed = 1.0 - tokens
                retry_after = max(1, int(math.ceil(needed / rate_per_sec)))
                self._buckets[bucket_key] = (tokens, now)
                raise ApiError(
                    status_code=429,
                    code="RATE_LIMITED",
                    message="Rate limit exceeded. Try again later.",
                    details={"retry_after": retry_after},
                    headers={"Retry-After": str(retry_after)},
                )
            self._buckets[bucket_key] = (tokens - 1.0, now)

    def check_anonymous_bootstrap(self, client_ip: str, origin: str) -> None:
        self.check("global:anon", rate_per_minute=600.0, burst=600.0)
        self.check(f"anon_boot:ip:{client_ip}", rate_per_minute=5.0, burst=5.0)
        if origin:
            self.check(f"anon_boot:origin:{origin}", rate_per_minute=20.0, burst=20.0)

    def check_public_status(self, client_ip: str, origin: str) -> None:
        self.check("global:anon", rate_per_minute=600.0, burst=600.0)
        self.check(f"pub_status:ip:{client_ip}", rate_per_minute=60.0, burst=60.0)

    def check_player_me(self, player_id: str) -> None:
        self.check("global:auth", rate_per_minute=600.0, burst=600.0)
        self.check(f"player_me:{player_id}", rate_per_minute=30.0, burst=30.0)

    def check_join_ticket(self, player_id: str, client_ip: str) -> None:
        self.check("global:auth", rate_per_minute=600.0, burst=600.0)
        self.check(f"join_ticket:player:{player_id}", rate_per_minute=10.0, burst=10.0)
        self.check(f"join_ticket:ip:{client_ip}", rate_per_minute=30.0, burst=30.0)

    def check_admin_auth(self, client_ip: str, handle: str) -> None:
        self.check("global:admin", rate_per_minute=600.0, burst=600.0)
        self.check(f"admin_auth:ip:{client_ip}:handle:{handle}", rate_per_minute=5.0, burst=5.0)
