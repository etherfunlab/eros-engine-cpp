# SPDX-License-Identifier: MIT
"""The feed of a town page by page, and the user's comments, with what each of the two refuses."""

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"

ARIA = "0a0d0000-0000-4000-8000-0000000000a1"
POST = "0a0d0000-0000-4000-8000-0000000000"
HIDDEN = "0a0d0000-0000-4000-8000-0000000000e0"
NEIGHBOURS = "0a0d0000-0000-4000-8000-0000000000e1"

SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('0a0d0000-0000-4000-8000-0000000000b1', 'Aria "A"', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, created_at) VALUES
  ('{ARIA}', '0a0d0000-0000-4000-8000-0000000000b1', '{{user:reader}}', '2026-10-01T12:00:00Z'),
  ('0a0d0000-0000-4000-8000-0000000000a2', '0a0d0000-0000-4000-8000-0000000000b1',
   '{{user:neighbour}}', '2026-10-02T12:00:00Z');
INSERT INTO engine.world_enrollments (owner_uid, town_enabled)
VALUES ('{{user:reader}}', true), ('{{user:neighbour}}', true), ('{{user:townless}}', false);
-- The first two share their time, and the others show every length of a fraction.
INSERT INTO engine.world_posts
  (id, owner_uid, instance_id, content, scheduled_at, published_at, created_at)
SELECT id::uuid, '{{user:reader}}', '{ARIA}', content, '2026-12-01T12:00:00Z', at::timestamptz,
       '2026-12-01T06:00:00Z'
FROM (VALUES
  ('{POST}01', '一', '2026-12-01T12:00:00Z'),
  ('{POST}02', E'二\\n"两行"', '2026-12-01T12:00:00Z'),
  ('{POST}03', '三', '2026-12-01T12:00:00.25Z'),
  ('{POST}04', '四', '2026-12-01T12:00:00.250001Z'),
  ('{HIDDEN}', '还没发', NULL)
) posts (id, content, at);
INSERT INTO engine.world_posts
  (id, owner_uid, instance_id, content, scheduled_at, published_at, created_at)
VALUES ('{NEIGHBOURS}', '{{user:neighbour}}', '0a0d0000-0000-4000-8000-0000000000a2', '隔壁',
        '2026-12-01T12:00:00Z', '2026-12-01T12:00:00Z', '2026-12-01T06:00:00Z');
INSERT INTO engine.world_post_comments
  (id, post_id, author_instance_id, source, content, created_at) VALUES
  ('0a0d0000-0000-4000-8000-0000000000c1', '{POST}04', '{ARIA}', 'reply', '后来的',
   '2026-12-03T12:00:00Z'),
  ('0a0d0000-0000-4000-8000-0000000000c2', '{POST}04', NULL, NULL, '先来的',
   '2026-12-02T12:00:00Z')
"""

FEED = "/world/town/{user:reader}/feed"


def feed(name: str, query: str = "", status: int = 200, **more) -> Http:
    return Http(name, "GET", FEED + query, user="reader", status=status, **more)


def says_so(name: str, body: object, status: int, post: str = POST + "01", **more) -> Http:
    path = "/world/town/{user:reader}/posts/" + post + "/comments"
    return Http(name, "POST", path, body, **{"user": "reader"} | more, status=status)


STEPS = [
    Sql("seed", SEED),
    feed("whole"),
    feed("first_page", "?limit=3", save={"cursor": "next_cursor"}),
    Sql("encoded", "SELECT replace(replace('{cursor}', '+', '%2B'), '|', '%7C')", save="next"),
    feed("last_page", "?limit=3&cursor={next}"),
    feed("cursor_with_a_blank", "?cursor={cursor}", status=400),
    feed("cursor_in_utc", f"?cursor=2026-12-01T12:00:00.25Z%7C{POST}03"),
    feed("exactly_full", "?limit=4"),
    feed("limit_below", "?limit=-7"),
    feed("limit_above", "?limit=9223372036854775807"),
    feed("limit_no_number", "?limit=ten", status=400),
    feed("cursor_bad", "?cursor=yesterday", status=400),
    feed("cursor_bad_id", "?cursor=2026-12-01T12:00:00Z%7C7", status=400),
    feed("cursor_empty", "?cursor=", status=400),
    Http("townless", "GET", "/world/town/{user:townless}/feed", user="townless", status=200),
    Http("unknown", "GET", "/world/town/{user:nobody}/feed", user="nobody", status=200),
    Http("not_mine", "GET", FEED, user="neighbour", status=403),
    Http("no_token", "GET", FEED, status=401),
    Http("bad_user", "GET", "/world/town/me/feed", user="reader", status=400),
    says_so("comment", {"content": "  带我一个\n🥖 ", "more": 1}, 200),
    says_so("longest", {"content": " " + "长" * 1000 + " "}, 200),
    says_so("too_long", {"content": "长" * 1001}, 400),
    says_so("blank", {"content": " \n\u3000"}, 400),
    says_so("missing", {}, 422),
    says_so("null", {"content": None}, 422),
    says_so("not_json", "{", 400),
    says_so("not_typed", {"content": "x"}, 415, content_type="text/plain"),
    says_so("unpublished", {"content": "x"}, 404, HIDDEN),
    says_so("neighbours_post", {"content": "x"}, 404, NEIGHBOURS),
    says_so("bad_post", {"content": "x"}, 400, "7"),
    says_so("anothers_town", {"content": "x"}, 403, user="neighbour"),
    says_so("anothers_town_and_no_body", {}, 422, user="neighbour"),
    feed("with_comments"),
    Settle("quiet", until=("SELECT count(*) = 4 FROM engine.world_post_comments "
                           "WHERE post_id::text LIKE '0a0d%'",)),
    Calls("no_calls", {"": 0}),
]
