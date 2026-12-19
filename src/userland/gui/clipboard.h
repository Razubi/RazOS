#pragma once

// ---------------------------------------------------------------------------
// System clipboard: a shared text buffer for copied terminal/editor text.
// ---------------------------------------------------------------------------
void clipboard_set(const char* data, int len);
const char* clipboard_get(void);
int clipboard_len(void);
