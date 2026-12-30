# SPDX-License-Identifier: MIT
"""The rig's users, the tokens they carry and the BYOC tickets issued to them."""

import base64
import hashlib
import hmac
import json
import time
import uuid

JWT_SECRET = "rig-jwt-secret"


def user_id(name: str) -> str:
    return str(uuid.uuid5(uuid.NAMESPACE_URL, f"rig/{name}"))


def bearer(user: str, seconds: int = 3600, secret: str = JWT_SECRET) -> str:
    """An HS256 token for `user`, good for `seconds` from now."""

    def part(data: bytes) -> str:
        return base64.urlsafe_b64encode(data).rstrip(b"=").decode()

    claims = {"sub": user_id(user), "exp": int(time.time()) + seconds}
    header = {"alg": "HS256", "typ": "JWT"}
    signed = ".".join(part(json.dumps(p).encode()) for p in (header, claims))
    signature = hmac.digest(secret.encode(), signed.encode(), hashlib.sha256)
    return f"Bearer {signed}.{part(signature)}"


def byoc_ticket(secret: str, user: str, key: str) -> str:
    """The ticket `secret` signs for `user` and `key`, both in base64url without padding."""
    raw = base64.urlsafe_b64decode(key + "=" * (-len(key) % 4))
    signed = b"eros-byoc-init-v1" + uuid.UUID(user_id(user)).bytes + raw
    digest = hmac.digest(secret.encode(), signed, hashlib.sha256)
    return base64.urlsafe_b64encode(digest).rstrip(b"=").decode()
