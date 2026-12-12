---
paths:
  - "**/CLAUDE.md"
  - "**/AGENTS.md"
  - ".claude/rules/**"
---

# Writing rule files

Applies whenever you edit a file that is loaded as instructions: CLAUDE.md, AGENTS.md, `.claude/rules/*.md`, or similar.

1. **Write the rule, not the incident.** Keep the rule and compress its reason to one sentence. No dates, PR or issue numbers, line numbers, measured figures or post-mortems; evidence goes in the commit message.
2. **Delete cleanly.** No tombstones such as "X is deprecated, don't use it". The only exception: an implementation that was actually added back after removal keeps one line, "Do not re-add X: reason Y".
3. **AGENTS.md starts with an index.** The index says where each rule lives, in reading order. Rules for the whole repo follow it as sections; rules for certain paths go in `.claude/rules/` with a `paths:` list and get a row in the index. CLAUDE.md is one line: `@AGENTS.md`.
4. **"Final, do not change" is reserved for constraints the user stated verbatim.** A rule inferred from being corrected several times is written as "the current implementation is X because Y". Repeated corrections on one point mean the agent misunderstood; they do not mean the conclusion should be frozen.
5. **A memory that has become a rule is deleted from memory.** Keep one copy.
6. **One authoritative copy per rule file.** When the file is not in git, a hook mirrors it into a git repository for history. Never edit the mirror.
