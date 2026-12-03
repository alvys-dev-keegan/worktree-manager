// Worktree and chat logic. Every call returns a heap-allocated JSON string the UI consumes directly.
#pragma once
#include <stddef.h>

void wtm_init(void);
char *wtm_state(void);
char *wtm_chats(void);
// POST /api/<name>. *status is 200 on success and 500 on failure (the body is then {"error": ...}).
char *wtm_action(const char *name, const char *body, size_t body_len, int *status);
// Blocks until the background size workers are idle (benchmarking).
void wtm_wait_sizes(void);
