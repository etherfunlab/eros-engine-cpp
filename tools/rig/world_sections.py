# SPDX-License-Identifier: MIT
"""The model sections of the world's sweepers, one start of which is one pass: the director's tick
is an hour, and the town's 30 seconds are over before its second."""

DIRECTOR = "rig/world-director"
STORIES = "rig/world-stories"
COMMENT = "rig/world-comment"
REPLY = "rig/world-reply"

# A story reads three thousand days back, and a comment waits for its reply as long, so that the
# rows a scenario seeds have fixed times.
SECTIONS = f"""
[tasks.world_director]
model = "{DIRECTOR}"
filter_prompt = "导演"
temperature = 0.9
max_tokens = 3000

[tasks.world_stories_director]
model = "{STORIES}"
filter_prompt = "人生导演"
temperature = 0.7
max_tokens = 2000
context_days = 3000
structured_output = false

[tasks.world_comment]
model = "{COMMENT}"
filter_prompt = "评论"
temperature = 0.8
max_tokens = 800

[tasks.world_reply]
model = "{REPLY}"
filter_prompt = "回复"
temperature = 0.8
max_tokens = 300
reply_window_secs = 259200000
"""

ENVIRONMENT = {
    "WORLD_DISABLED": "0",
    "WORLD_TICK_SECS": "3600",
}
