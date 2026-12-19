#pragma once

#include "theme.h"

// ---------------------------------------------------------------------------
// Manta: file manager state, rendering, actions and key/mouse handlers.
// ---------------------------------------------------------------------------
#define MANTA_MAX_ENTRIES 160

typedef struct {
    char name[64];
    unsigned int size;
    unsigned char isDir;
} MantaEntry;

#define MP_NONE    0
#define MP_NEWDIR  1
#define MP_RENAME  2
#define MP_GOTO    3
#define MP_DELETE  4
#define MP_FILTER  5

void manta_load(const char* path);
int manta_rows(void);
void manta_clamp(void);
MantaEntry* manta_selected(void);
void manta_child_path(char* out, unsigned int cap, const char* name);
void manta_parent_path(char* out, unsigned int cap);
void manta_set_msg(const char* msg);

// Prompt state (new folder / rename / goto / filter / delete confirm).
void manta_start_prompt(int kind, const char* initial);
int manta_prompt_kind(void);
int manta_prompt_cursor_offset(void); // column offset from window x, -1 if none

// Actions (also invoked by menus).
void manta_open_selected(void);
void manta_copy_selected(int cut);
void manta_paste(void);
void manta_undo_trash(void);
void manta_delete_selected(void);
void manta_refresh(void);        // reload current directory
void manta_confirm_delete(void); // menu/keyboard delete confirmation prompt
void manta_begin_filter(void);   // open the filter prompt with current text
void manta_next_sort(void);      // cycle sort order and reload

// Input + composition.
void manta_key(int ch);
void manta_click(int row, int col, int isDouble);
void manta_right_click(int row, int col, int mx, int my);
void manta_scroll(int wheel);
void compose_manta_content(ScreenCell frame[25][80], int ix, int iy, int iw, int ih);
