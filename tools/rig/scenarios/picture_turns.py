# SPDX-License-Identifier: MIT
"""Turns that send a picture: one alone and one after her words, in clothes she was asked to change
into, at a new place and at none, by a composer that fails, and on the turn that starts a walk. Then
an invitation she accepts, which opens a date and sends no picture. The turns of the first user are
replayed.

The judge names a cadence in every verdict, so no nudges are drawn. The events a turn places have
lengths of their own, which are checked and then set to one time.
"""

from answers import says
from scenarios.judged_turns import (
    DIRECTOR,
    JUDGED,
    SECRETARY,
    in_time,
    needs,
    start,
    turn,
    verdict,
)
from steps import Calls, Http, Restart, Settle, Sql

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

COMPOSER, STEWARD = "rig/composer", "rig/steward"

SECTIONS = f"""{JUDGED}
[tasks.pde_scene]
model = "{DIRECTOR}"
filter_prompt = "Say where she is."

[tasks.scene_extraction]
model = "{SECRETARY}"
filter_prompt = "Note where she is now."

[tasks.pde_wardrobe]
model = "{STEWARD}"
filter_prompt = "Dress her."

[tasks.chat_image_prompt_compose]
model = "{COMPOSER}"
filter_prompt = "Say what the picture shows."
"""

DOING = "给我看看你在做什么"
DRESS = "换上女仆装让我看看"
STREET = "出门再拍一张吧"
ANYWHERE = "随便在哪都行，看一眼"
FORCED = "不管，先看图"
STUCK = "那这张呢，边说边拍"
WALK = "一起下楼走走"
SEASIDE = "周末去看海吗"

MAID = "黑白女仆装，系着白围裙"


def scene(message: str, now: str, after: str) -> list[dict]:
    """The director's place for the turn of `message`, and the secretary's for what follows."""
    return [says(DIRECTOR, {"now": now}, message), says(SECRETARY, after, message)]


def picture(message: str, clothing: str, shows: str, caption: str) -> list[dict]:
    return [
        says(STEWARD, clothing, message),
        says(COMPOSER, {"prompt": shows, "caption": caption}, message),
    ]


def down(message: str) -> dict:
    """The composer's answer to the picture of `message`."""
    return {
        "match": {"model": COMPOSER, "body_contains": message},
        "respond": {
            "openrouter_error": {"status": 503, "code": 503, "message": "no provider available"}
        },
    }


RULES = [
    verdict(
        DOING,
        action="reply_image",
        inner_state="想让他看看",
        aspect_ratio="3:4",
        **needs("high", "low", "high", None),
    ),
    *scene(DOING, "在书店的窗边", "在窗边翻书"),
    *picture(DOING, "米色开衫配长裙", "reading by a tall window", "在窗边看书"),
    verdict(DRESS, inner_state="有点害羞", action_response="accept"),
    *scene(DRESS, "在试衣镜前", "在卧室里"),
    *picture(DRESS, MAID, "turning in front of a mirror", "转了一圈"),
    verdict(STREET, action="reply_text_image", image_ref="previous"),
    *scene(STREET, "在河边的步道上", "沿着河走"),
    *picture(STREET, "黑白女仆装外面披着风衣", "walking along a river", "风有点大"),
    verdict(ANYWHERE, action="reply_image"),
    *scene(ANYWHERE, "[什么都没有]", "（无）"),
    *picture(ANYWHERE, "黑白女仆装", "a hand in front of the lens", "别拍啦"),
    verdict(FORCED, inner_state="真拿他没办法"),
    *scene(FORCED, "在厨房里", "在厨房煮茶"),
    says(STEWARD, "灰色家居服", FORCED),
    down(FORCED),
    verdict(STUCK, action="reply_text_image"),
    *scene(STUCK, "在厨房里", "端着茶坐下"),
    says(STEWARD, "灰色家居服", STUCK),
    down(STUCK),
    verdict(WALK, action_response="accept"),
    *scene(WALK, "在她家楼下", "走在林荫道上"),
    *picture(WALK, "牛仔外套", "walking side by side", "一起散步"),
    verdict(SEASIDE, action="reply_text_image", action_response="accept"),
    *scene(SEASIDE, "在书店里", "在书店里收拾东西"),
]


def left(number: int, words: int) -> tuple[str, ...]:
    """What is written by the end of the `number`th turn, `words` of them with a text."""
    return (
        f"SELECT count(*) = {2 * words} FROM engine.companion_memories "
        "WHERE session_id = '{session}'",
        f"SELECT count(*) = {number} FROM engine.companion_affinity_events e "
        "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
        "WHERE a.session_id = '{session}'",
        f"SELECT count(*) = {2 * number} FROM engine.chat_scene_events "
        "WHERE session_id = '{session}'",
    )


def calls(streams: int, pictures: int = 1) -> dict[str, int]:
    """Of the judge and her model, `streams` streamed calls, and those of the side tasks."""
    return {
        '"stream":true': streams,
        f'"model":"{DIRECTOR}"': 1,
        f'"model":"{SECRETARY}"': 1,
        f'"model":"{STEWARD}"': pictures,
        f'"model":"{COMPOSER}"': pictures,
    }


def replay(user: str, number: int, message: str, frames: tuple[str, ...],
           **options: object) -> list:
    """The turn sent once more. It asks no model."""
    name = f"{user}_{number}"
    return [
        Http(
            f"{name}_again",
            "POST",
            "/comp/chat/{session}/message/stream",
            {"content": message, "client_msg_id": f"rig-judged-{name:->16}", **options},
            user=user,
            status=200,
            frames=frames,
        ),
        Settle(f"{name}_replayed"),
        Calls(f"{name}_replay_calls", {"": 0}),
    ]


def pictures(user: str, want: str) -> Sql:
    """The audit rows of the session's pictures, and what the marker of each message says."""
    return Sql(
        f"{user}_pictures",
        "SELECT string_agg(concat_ws(':', e.source, e.status, e.inputs->>'clothing', "
        "e.inputs->>'place', e.inputs->>'last_place', m.metadata->'image'->>'caption', "
        "m.content = ''), ' ' ORDER BY e.created_at) FROM engine.chat_images_events e "
        "LEFT JOIN engine.chat_messages m "
        "ON m.metadata->'image'->>'compose_event_id' = e.id::text "
        "WHERE e.session_id = '{session}'",
        want=want,
    )


def lasted(user: str, kind: str, want: str) -> list[Sql]:
    """The event the user's turn placed, whose `want` holds of its length, set to end at one time
    in every run."""
    return [
        Sql(
            f"{user}_event",
            f"SELECT bool_and(kind = '{kind}' AND {want}) FROM engine.persona_events "
            "WHERE instance_id = '{instance}'",
            want="t",
        ),
        Sql(
            f"{user}_event_ends",
            "UPDATE engine.persona_events SET ends_at = '2126-12-01T00:00:00Z' "
            "WHERE instance_id = '{instance}'",
        ),
    ]


ALONE = ("meta", "done", "image_request", "final")
BOTH = ("meta", "delta", "done", "image_request", "final")
WORDS = ("meta", "delta", "done", "final")
ASKED = {"image": {"style": "anime", "aspect_ratio": "16:9"}}
MAID_STYLE = {"action": {"type": "ask_wear", "style": "maid"}, "image": {}}
INVITED = {
    "action": {"type": "date", "duration": "short", "place": "海边", "content": "看海"},
    "image": {},
}

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Restart("pictures", {}, SECTIONS),
    start("viewer"),
    *turn("viewer", 1, DOING, ("reasoning", "body_state", *ALONE), left(1, 0), calls(1), **ASKED),
    *replay("viewer", 1, DOING, ("body_state", "meta", "done", "final"), **ASKED),
    *turn("viewer", 2, DRESS, ("reasoning", "action_response", "body_state", *BOTH), left(2, 1),
          calls(2) | {"[对方想让她换上]": 1}, **MAID_STYLE),
    *turn("viewer", 3, STREET, ("reasoning", "body_state", *BOTH), left(3, 2),
          # The steward is told what she changed into, and where she is now.
          calls(2) | {f"[上次穿着]\\n{MAID}（": 1, "[此刻所在]\\n在河边的步道上": 2}, image={}),
    *turn("viewer", 4, ANYWHERE, ("reasoning", "body_state", *ALONE), left(4, 2),
          calls(1) | {"[此刻所在]": 0}, image={}),
    in_time("viewer"),
    *replay("viewer", 2, DRESS, ("action_response", "body_state", *WORDS), **MAID_STYLE),
    *replay("viewer", 3, STREET, ("body_state", *WORDS), image={}),
    pictures(
        "viewer",
        "chat_reply_image:ok:米色开衫配长裙:在书店的窗边::在窗边看书:t "
        f"chat_reply_text_image:ok:{MAID}:在试衣镜前::转了一圈:f "
        "chat_reply_text_image:ok:黑白女仆装外面披着风衣:在河边的步道上::风有点大:f "
        # Without a place of the director's, the picture has the one from before the turn.
        "chat_reply_image:ok:黑白女仆装::沿着河走:别拍啦:t",
    ),
    start("forcer"),
    *turn("forcer", 1, FORCED, ("reasoning", *ALONE), left(1, 0), calls(1), image={"force": True}),
    *turn("forcer", 2, STUCK, ("reasoning", *BOTH), left(2, 1), calls(2), image={}),
    in_time("forcer"),
    Sql(
        "forcer_exhausted",
        "SELECT string_agg(concat_ws(':', status, subject IS NULL, "
        "jsonb_array_length(llm_attempts)), ' ' ORDER BY created_at) "
        "FROM engine.chat_images_events WHERE session_id = '{session}'",
        want="exhausted:t:1 exhausted:t:1",
    ),
    start("stroller"),
    *turn("stroller", 1, WALK, ("reasoning", "action_response", *BOTH), left(1, 1), calls(2),
          action={"type": "walk_together"}, image={}, user_gender="male"),
    in_time("stroller"),
    *lasted("stroller", "walking_together", "ends_at > started_at"),
    start("inviter"),
    *turn("inviter", 1, SEASIDE, ("reasoning", "action_response", *WORDS), left(1, 1),
          calls(2, 0), **INVITED),
    in_time("inviter"),
    *replay("inviter", 1, SEASIDE, ("action_response", *WORDS), **INVITED),
    *lasted("inviter", "on_a_date", "ends_at - started_at = interval '1 hour'"),
    Sql(
        "inviter_date",
        "SELECT concat_ws(':', duration, place, content) FROM engine.activities "
        "WHERE session_id = '{session}'",
        want="short:海边:看海",
    ),
]
