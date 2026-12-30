# SPDX-License-Identifier: MIT
"""What the turns of a chat teach the engine about its two sides: the facts of the person, the
character's and the user's insights in the relationship, and the profile rebuilt after the
twentieth fact. The answers go through the forms models give them: bare JSON, fenced, in prose, in
an array, of the wrong type, and none."""

from answers import says
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

FACTS = "rig/facts"
CHARACTER_FACTS = "rig/character-facts"
CHARACTER_FIELDS = "rig/character-fields"
USER_FACTS = "rig/user-facts"
USER_FIELDS = "rig/user-fields"
PROFILE = "rig/profile-inline"
MODELS = (FACTS, CHARACTER_FACTS, CHARACTER_FIELDS, USER_FACTS, USER_FIELDS, PROFILE)

SECTIONS = "".join(
    f'\n[tasks.{task}]\nmodel = "{model}"\ntemperature = 0.2\nmax_tokens = {limit}\n{prompt}'
    for task, model, limit, prompt in (
        ("insight_extraction", FACTS, 1200, 'filter_prompt = "提取【真人用户】的事实。"\n'),
        ("character_insight_extraction", CHARACTER_FACTS, 800, 'filter_prompt = "她的事实。"\n'),
        ("character_insight_structuring", CHARACTER_FIELDS, 600, ""),
        ("user_insight_extraction", USER_FACTS, 800, 'filter_prompt = "他这一轮说的事实。"\n'),
        ("user_insight_structuring", USER_FIELDS, 600, ""),
        ("profile_rebuild", PROFILE, 1200, ""),
    )
)

SEED = """
INSERT INTO engine.human_profile_state (user_id, pending_facts, last_fact_at)
VALUES ('{user:known}', 19, '2026-12-01T00:00:00Z');
INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   first_seen_at, last_seen_at)
VALUES ('0fac0000-0000-4000-8000-000000000201', '{user:known}', '养了一只猫', 'fact', 'lifestyle',
        'explicit_statement', 'current', 'stable', 'high', '2026-11-01T00:00:00Z',
        '2026-11-02T00:00:00Z')
"""


class Turns:
    """The turns of one user in one session. `answers` are what each model says in a turn, in the
    order it is asked; a model without one must not be asked."""

    def __init__(self, user: str) -> None:
        self.user = user
        self.count = 0
        self.rules: list[dict] = []
        self.events = {"human": 0, "character": 0, "user": 0}
        self.steps: list = [
            Http(
                f"{user}_start",
                "POST",
                "/comp/chat/start",
                {"genome_id": "{genome}"},
                user=user,
                save={"session": "session_id", "instance": "instance_id"},
                status=200,
            )
        ]

    def turn(self, message: str, answers: dict[str, object]) -> "Turns":
        self.count += 1
        name = f"{self.user}_{self.count}"
        self.rules += [says(model, reply) for model, reply in answers.items()]
        for who, models in (
            ("human", (FACTS,)),
            ("character", (CHARACTER_FACTS, CHARACTER_FIELDS)),
            ("user", (USER_FACTS, USER_FIELDS)),
        ):
            self.events[who] += sum(model in answers for model in models)
        self.steps += [
            Http(
                f"{name}_send",
                "POST",
                "/comp/chat/{session}/message/stream",
                {"content": message, "client_msg_id": f"rig-insight-chains-{name:->13}"},
                user=self.user,
                status=200,
                frames=("meta", "delta", "done", "final"),
            ),
            Settle(
                f"{name}_settled",
                until=(
                    f"SELECT count(*) = {self.count} FROM engine.chat_turn_queue "
                    "WHERE session_id = '{session}' AND status = 'done'",
                    f"SELECT count(*) = {self.count} FROM engine.companion_affinity_events e "
                    "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
                    "WHERE a.session_id = '{session}'",
                    *(
                        f"SELECT count(*) = {count} FROM engine.{who}_insights_events "
                        "WHERE session_id = '{session}'"
                        for who, count in self.events.items()
                    ),
                ),
            ),
            Calls(
                f"{name}_calls",
                {f'"model":"{model}"': int(model in answers) for model in MODELS},
            ),
        ]
        return self

    def end(self, **wants: str) -> list:
        """The statuses in the three audit tables, by the table's first word."""
        return [
            *self.steps,
            Within(f"{self.user}_in_time", since=f"{self.user}_start", seconds=60),
            *(
                Sql(
                    f"{self.user}_{who}_events",
                    "SELECT string_agg(stage || ':' || status, ' ' ORDER BY created_at) FROM "
                    f"engine.{who}_insights_events WHERE session_id = '{{session}}'",
                    want=want,
                )
                for who, want in wants.items()
            ),
        ]


def fact(content: str, **rest: str) -> dict:
    return {"content": content, **rest}


CONFIDING = (
    Turns("confiding")
    .turn(
        "我在东京做编辑，周末常去爬山。",
        {
            FACTS: "```json\n"
            '{"facts":[{"content":"在东京做编辑","category":"fact","domain":"career",'
            '"evidence_type":"explicit_statement","temporality":"current",'
            '"persistence":"ongoing","confidence":"high"},'
            '{"content":"周末常去爬山","category":"pastime","domain":"politics","weight":1.50}]}'
            "\n```",
            CHARACTER_FACTS: {
                "facts": ["今晚在旧书店值班"],
                "details": [{"fact": "今晚在旧书店值班", "quote": 'the "good" quiet'}],
            },
            CHARACTER_FIELDS: {
                "location": "旧书店",
                "likes": ["雨天的味道", 3],
                "habits": "",
                "mood": "calm",
            },
            USER_FACTS: {"facts": ["在东京做编辑", 7], "details": "none"},
            USER_FIELDS: '```\n{"location":"东京","occupation":"编辑"}\n```',
        },
    )
    .turn(
        "上次说的那座山，这周又去了一次。",
        {
            FACTS: {"facts": [fact(" 周末常去爬山 "), fact("讨厌开会"), "只是一句话", fact(" ")]},
            CHARACTER_FACTS: '好的：\n```json\n{"facts":["妹妹在读高三"]}\n```\n以上。',
            CHARACTER_FIELDS: [{"relationships": ["妹妹在读高三"], "location": None}],
            USER_FACTS: {"facts": ["讨厌没有结论的会"]},
            USER_FIELDS: [{"dislikes": ["没有结论的会"]}],
        },
    )
)
EVASIVE = (
    Turns("evasive")
    .turn(
        "嗯。",
        {
            FACTS: [fact("不爱说话")],
            CHARACTER_FACTS: {"facts": []},
            USER_FACTS: "抱歉，这一轮没有可以提取的事实。",
        },
    )
    .turn(
        "今天没什么好说的。",
        {
            FACTS: '{"facts":[{"content":"今天',
            CHARACTER_FACTS: {"facts": ["没有睡好"]},
            CHARACTER_FIELDS: "这个我答不了。",
            USER_FACTS: {"facts": "没什么好说的"},
        },
    )
)
KNOWN = Turns("known").turn(
    "我换工作了，现在在医院上班。",
    {
        FACTS: {"facts": [fact("在医院上班", domain="career", persistence="ongoing")]},
        CHARACTER_FACTS: {},
        USER_FACTS: {"facts": None},
        PROFILE: {"occupation": "在医院上班", "interests": ["在家陪猫"]},
    },
)

RULES = [*CONFIDING.rules, *EVASIVE.rules, *KNOWN.rules]

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Sql("seed", SEED),
    Restart("chains", sections=SECTIONS),
    *CONFIDING.end(
        human="facts:ok facts:ok",
        character="extraction:ok structuring:ok extraction:ok structuring:ok",
        user="extraction:ok structuring:ok extraction:ok structuring:parse_error",
    ),
    Sql(
        "confiding_facts",
        "SELECT string_agg(concat_ws(' ', content, domain, occurrences), ', ' ORDER BY "
        "first_seen_at, content COLLATE \"C\") FROM engine.human_facts "
        "WHERE user_id = '{user:confiding}'",
        want="周末常去爬山 ideology 2, 在东京做编辑 career 1, 讨厌开会 other 1",
    ),
    Sql(
        "confiding_character",
        "SELECT concat_ws('|', location, habits, likes, relationships) FROM "
        "engine.character_insights WHERE instance_id = '{instance}'",
        want="旧书店||{雨天的味道}|{妹妹在读高三}",
    ),
    Sql(
        "confiding_user",
        "SELECT concat_ws('|', location, occupation, dislikes) FROM engine.user_insights "
        "WHERE instance_id = '{instance}'",
        want="东京|编辑|{}",
    ),
    *EVASIVE.end(
        human="facts:empty facts:parse_error",
        character="extraction:empty extraction:ok structuring:parse_error",
        user="extraction:parse_error extraction:empty",
    ),
    *KNOWN.end(human="facts:ok", character="extraction:empty", user="extraction:empty"),
    Sql(
        "known_profile",
        "SELECT concat_ws('|', occupation, interests, pending_facts, claimed_at) FROM "
        "engine.human_insights JOIN engine.human_profile_state USING (user_id) "
        "WHERE user_id = '{user:known}'",
        want="在医院上班|{在家陪猫}|0",
    ),
]
