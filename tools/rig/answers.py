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


def streams(
    model: str,
    pieces: list[str],
    containing: str,
    end: str | None = None,
    finish: str | None = "stop",
    delay_ms: int = 0,
) -> dict:
    """One streamed call to `model` whose body holds `containing` gets `pieces`, a frame each. Every
    frame names the generation, and the last one has the usage. With `end` the stream breaks off
    that way after them, as `fake_provider.py` describes it. The answer begins after `delay_ms`."""
    generation = hashlib.sha256(f"{model} {next(_numbers)}".encode()).hexdigest()[:16]
    frames = [
        {
            "id": f"fake-gen-{generation}",
            "model": model,
            "choices": [{"delta": {"content": piece}, "finish_reason": None}],
        }
        for piece in pieces
    ]
    size = len("".join(pieces))
    frames[-1]["choices"][0]["finish_reason"] = finish
    frames[-1]["usage"] = {
        "prompt_tokens": 100,
        "completion_tokens": size,
        "total_tokens": 100 + size,
        "cost": size / 1e6,
    }
    texts = [json.dumps(frame, ensure_ascii=False) for frame in frames]
    if end is None:
        texts.append("[DONE]")
    respond = {"delay_ms": delay_ms, "chunks": [{"data": f"data: {text}\n\n"} for text in texts]}
    if end is not None:
        respond["end"] = end
    return {"match": {"model": model, "body_contains": containing}, "respond": respond}


def fails(model: str, status: int, containing: str, **headers: str) -> dict:
    """One call to `model` whose body holds `containing` gets an OpenRouter error of `status`, with
    these headers too, their underscores as hyphens."""
    return {
        "match": {"model": model, "body_contains": containing},
        "respond": {
            "headers": {name.replace("_", "-"): value for name, value in headers.items()},
            "openrouter_error": {"status": status, "code": status, "message": "the model is down"},
        },
    }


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
