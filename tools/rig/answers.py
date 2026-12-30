# SPDX-License-Identifier: MIT
"""Rules for the fake provider: what it answers the calls a scenario writes the answers of."""

import hashlib
import itertools
import json

_numbers = itertools.count(1)


def says(model: str, reply: object, containing: str = "") -> dict:
    """One call to `model` whose body holds `containing` gets `reply`: text, or a value that is
    written as JSON. Rules are used in their order, each of them once."""
    text = reply if isinstance(reply, str) else json.dumps(reply, ensure_ascii=False)
    number = hashlib.sha256(f"{model} {next(_numbers)}".encode()).hexdigest()[:16]
    body = {
        "id": f"fake-gen-{number}",
        "model": model,
        "choices": [{"message": {"role": "assistant", "content": text}, "finish_reason": "stop"}],
        "usage": {
            "prompt_tokens": 100,
            "completion_tokens": len(text),
            "total_tokens": 100 + len(text),
            "cost": len(text) / 1e6,
        },
    }
    match = {"model": model} | ({"body_contains": containing} if containing else {})
    return {"match": match, "respond": {"body": body}}


def embeds(containing: str, vectors: list[list[float]]) -> dict:
    """One embedding call whose body holds `containing` gets these vectors, padded with zeros to
    the store's 512 dimensions."""
    data = [
        {"object": "embedding", "index": index, "embedding": vector + [0.0] * (512 - len(vector))}
        for index, vector in enumerate(vectors)
    ]
    body = {"object": "list", "data": data, "usage": {"total_tokens": 10}}
    match = {"path": "/v1/embeddings", "body_contains": containing}
    return {"match": match, "respond": {"body": body}}
