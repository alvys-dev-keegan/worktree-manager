// Worktree and chat logic. Every call returns a heap-allocated JSON string the UI consumes directly.
#pragma once
#include <stddef.h>

// Reads ~/.worktree-manager/config.json, GIT_ROOT and WTM_EDITOR; call once before anything else.
void wtm_init(void);
const char *wtm_editor(void); // display name of the configured editor app
char *wtm_state(void);
// Effective settings, defaults, detected editors and per-folder repo counts, for the Settings window.
char *wtm_config(void);
char *wtm_chats(void);
// POST /api/<name>. saveConfig replaces ~/.worktree-manager/config.json and applies it at once.
// *status is 200 on success and 500 on failure (the body is then {"error": ...}).
char *wtm_action(const char *name, const char *body, size_t body_len, int *status);
// Blocks until the background size workers are idle (benchmarking).
void wtm_wait_sizes(void);
