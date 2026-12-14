# Arakio: Civilization Management Game

## 1. Game Overview

**Arakio** is a turn-based civilization management game for RazOS where the player manages a group of travelers settlers who must survive and thrive in a fantasy world. The goal is to settle a camp of settlers into a growing town, managing resources, population, environment, and threats.

### 1.1 Core Loop
1. **Observe**: View current population, resources, environment status
2. **Assign Tasks**: Direct settlers to gather, hunt, build, research, or explore
3. **Survive**: Manage hunger, health, weather, and threats
4. **Grow**: Expand from camp → village → town → city
5. **Thrive**: Unlock technologies and attract more settlers

### 1.2 Win/Lose Conditions
- **Win**: Reach "Metropolis" population threshold and complete the "Golden Age" technology
- **Lose**: Population drops to 0, all settlers die of starvation/disease, or the "World Event" (e.g., Dragon awakening) destroys the town

---

## 2. Technical Constraints & Design Requirements

### 2.1 RazOS Hard Limits
| Constraint | Value | Game Design Implication |
| :--- | :--- | :--- |
| **Max Tasks/Processes** | 16 | Maximum 16 "settler" NPCs + 1 UI shell + kernel |
| **Task Stack Size** | 16 KiB | Each settler AI uses minimal stack; state must be compact |
| **Identify-Mapped RAM** | 32 MiB total, 16 MiB reserved | Game state and asset tables fit in lower 16 MiB |
| **Timer Ticks** | 100 Hz, quantum=5 ticks | Game turns progress in tick-deltas (every 50ms = 1 game turn) |
| **Filesystem** | RSF (new) or FAT | Save games and asset files stored in RSF format |
| **Display** | 80x25 text + VBE framebuffer (1024x768x32 / 1280x720x32) | Rendering via `SYS_FB_TEXT` or framebuffer blits |
| **Input** | PS/2 keyboard + Mouse (SYS_MOUSE) | UI navigation and settler task assignment |
| **Syscall Available** | SYS_WRITE, SYS_EXEC, SYS_SPAWN, SYS_MOUSE, SYS_FB_* | Core game logic uses these for I/O |

### 2.2 Game State Memory Layout
Since RazOS uses identity-mapped memory (virt==phys for lower 16 MiB), the entire game state can be stored in a single contiguous buffer:

```
g_arakio_game_state (≈ 64 KiB)
+----------------------+ 0x00400000
| Settler AI States    | 0-16 KiB (16 settlers × 1 KiB)
| Resource Tables      | 16-32 KiB (food, wood, stone, gold)
| Town Building Grid   | 32-48 KiB (map tiles, structures)
| Game Turn Data       | 48-56 KiB (turn counter, world state)
| UI String Buffers    | 56-64 KiB (debug text, messages)
+----------------------+ 0x00404000
```

### 2.3 Task Management Strategy
- **Settlers as Tasks**: Each settler is a ring-3 user task (max 16 matches `MAX_TASKS`).
- **Kernel Task**: Game UI/management runs as the initial task or a dedicated kernel-mode game manager.
- **Context Switching**: Timer tick (100 Hz) triggers scheduler; each settler gets 5 ticks (50ms) to process AI.

---

## 3. Game Systems Design

### 3.1 Settler AI (Per Task)
Each settler has a simple finite state machine:

```c
typedef enum {
    SETTLER_STATE_IDLE,
    SETTLER_STATE_MOVING,
    SETTLER_STATE_GATHERING,
    SETTLER_STATE_HUNTING,
    SETTLER_STATE_BUILDING,
    SETTLER_STATE_RESTING,
    SETTLER_STATE_FLEEING
} SettlerState;

typedef struct {
    Task task;                  // Underlying RazOS task struct
    SettlerState state;
    uint16_t pos_x;             // Grid position in town
    uint16_t pos_y;
    uint16_t target_x;          // Target building/job site
    uint16_t target_y;
    uint32_t ticks_until_next_action; // AI decision interval
    uint8_t hunger;             // 0-100 (100 = starving)
    uint8_t health;             // 0-100
    char name[16];
} Settler;
```

**AI Decision Logic (runs on each task's quantum):**
1. If `hunger > 80`: Find food (gather/hunt) or rest if none available.
2. If `health < 30`: Rest or seek herbs/healing.
3. If task site empty: Look for queued jobs.
4. If resources low: Prioritize gathering.
5. Else: Random social or exploration action.

### 3.2 Resource Management
| Resource | Symbol | Uses |
| :--- | :--- | :--- |
| **Food** | `F` | Settler survival; required each game turn |
| **Wood** | `W` | Building construction, torches |
| **Stone** | `S` | Permanent structures, fortifications |
| **Gold** | `G` | Trade, rare technologies |
| **Iron** | `I` | Weapons, armor, tools |

**Resource Operations (syscalls):**
- `SYS_READ` from `/resources/food`, `/resources/wood`, etc.
- `SYS_WRITE` to deposit resources into town stock.
- `SYS_READDIR` to list town buildings.

### 3.3 Town Building System
Town is a 2D grid (e.g., 64×48 tiles, 32×32 pixels per tile in 1024x768 mode).

| Structure | Required Resources | Effect |
| :--- | :--- | :--- |
| **Hut** | 20 W, 10 S | Provides shelter; houses 2 settlers |
| **Farm** | 30 W, 15 S | Produces +5 food/turn |
| **Hunting Lodge** | 40 W, 20 S | +3 food/turn (hunt animals) |
| **Mine** | 50 W, 25 S | +2 gold/turn |
| **Tavern** | 20 W, 15 G | Increases settler happiness (reduces mortality) |
| **Wall** | 10 S | Blocks monster/path entry |

### 3.4 Game Turn Progression
- **Real-time**: RazOS timer at 100 Hz.
- **Game-turn**: Every 5 ticks (50 ms) = 1 game turn.
- **Per-turn events**:
  1. Decrement food stock; if depleted, reduce population health.
  2. Each settler AI runs (1/16 of tasks per tick due to quantum scheduling).
  3. Resource production from buildings is added to stock.
  4. Check for random events (weather, wanderer arrival, monster spawn).
  5. Update UI display.

### 3.5 World Map & Events
Beyond the town, a simple world map exists:

- **Fog of War**: Unexplored tiles are "hidden."
- **Wanderers**: Random events where new settlers may join or leave.
- **Monsters**: Nightly spawn checks; if no walls/defenses, settlers may be kidnapped/killed.
- **Seasons**: Every 50 game turns, season changes affecting food production (winter reduces farm output).

---

## 4. User Interface Design

### 4.1 Screen Layout (80x25 text mode + Framebuffer)
```
+-------------------------------------------------------------------+
| ARAKIO - CIVILIZATION MANAGEMENT                                 |  (Header line)
+-------------------------------------------------------------------+
| FOOD: [=====    ] 12/50   WOOD: [===     ] 25/100   GOLD: 5/20   |
+-------------------------------------------------------------------+
| SETTLER 0: Alde  | HUN: 20/100  HEA: 90/100  TASK: GATHER               |
| SETTLER 1: Borin  | HUN: 5/100   HEA: 80/100  TASK: FARM                  |
| SETTLER 2: Cael   | HUN: 95/100  HEA: 30/100  TASK: REST                   |
| SETTLER 3: Dalia  | HUN: 45/100  HEA: 100/100 TASK: BUILD                 |
+-------------------------------------------------------------------+
| [1] Assign Task   [2] View World   [3] Save Game   [4] Quit    |
+-------------------------------------------------------------------+
```

### 4.2 UI Controls
| Key | Action |
| :--- | :--- |
| **Arrow Keys** | Navigate menu/list |
| **Enter** | Select / Confirm |
| **Esc** | Cancel / Go back |
| **1-4** | Quick assign task to selected settler |
| **R** | Toggle resource overlay |
| **W** | Toggle world map |
| **S** | Show settler status detail |

### 4.3 Framebuffer Rendering (Optional)
For a more detailed view, the game can switch to `SYS_FB_ENABLE` mode (1024x768x32) and render:
- Top-down town map as pixel art
- Settler sprites (small 8×8 or 16×16)
- Resource bar graphs
- Season/weather icons

---

## 5. Implementation Roadmap

### 5.1 Phase 1: Core Loop & Settler AI (Weeks 1-3)
- [ ] Create new git project: `arakio/`
- [ ] Implement `src/userland/arakio_shell.c` - main game shell
- [ ] Implement settler task AI within the 16-task limit
- [ ] Basic resource generation and consumption
- [ ] Game turn scheduler (every 50ms via PIT)
- [ ] Text UI in 80x25 mode

### 5.2 Phase 2: Town Building & Save/Load (Weeks 4-6)
- [ ] RSF filesystem integration for save games
- [ ] Town grid and structure placement
- [ ] Building construction cost/construction time
- [ ] Save/Load using `fat_read`/`fat_write` or RSF reads
- [ ] UI for building placement mode

### 5.3 Phase 3: World Events & Win/Lose (Weeks 7-9)
- [ ] Seasonal cycles and weather effects
- [ ] Monster/spawn mechanics
- [ ] Wanderer recruitment system
- [ ] Win condition: reach population 50 + Golden Age tech
- [ ] Lose condition: population 0 or town destroyed

### 5.4 Phase 4: Polish & Framebuffer Mode (Weeks 10-12)
- [ ] Framebuffer 1024x768x32 rendering
- [ ] Settler sprites and animations
- [ ] Sound effects (via PC speaker or serial)
- [ ] Configuration system (keybinds, difficulty)
- [ ] Smoke test integration with RazOS build

### 5.5 Phase 5: Optimization & Bug Fixes (Weeks 13-16)
- [ ] Ensure < 16 tasks total (kernel + shell + 15 settlers max)
- [ ] Memory footprint < 64 KiB game state
- [ ] No scheduler starvation (fair quantum distribution)
- [ ] Save game integrity checks
- **Release v0.1 "Campfire"**

---

## 6. File Structure (Proposed)

```
arakio/                          # New git project
├─ src/
│  ├─ userland/
│  │  ├─ arachii/                # Game-specific userland code
│  │  │  ├─ shell.c              # Main game shell / UI
│  │  │  ├─ settler_ai.c         # Per-settler AI tasks
│  │  │  ├─ resource_mgr.c       # Food/wood/gold management
│  │  │  ├─ building_mgr.c       # Town structure handling
│  │  │  ├─ world_map.c         # Fog of war / events
│  │  │  └─ savegame.c           # RSF save/load routines
│  │  └─ lib/
│  │     └─ arachio_terms.c    # UI term helper (wraps SYS_FB_TEXT)
├─ docs/
│  └─ arachio_game_spec.md       # This document
├─ assets/
│  └─ fonts/                     # 8x16 pixel font for text mode
└─ build/                        # Generated during scons build
```

---

## 7. Integration with RazOS Build

### 7.1 SConstruct Updates
Add to top-level `SConstruct` or create `build_scripts/arakio`:
```python
# Enable arachio game as optional component
Defining 'ARACHIO_GAME'
...

# Include game source files
env.Append(CPPPATH=['src/userland/arachio'])

# Build game shell binary
shell_elf = ELF('src/userland/arakio/shell.elf')
```

### 7.2 Boot Process
1. RazOS kernel boots, mounts RSF disk image.
2. Stage 2 loads `kernel.bin` + `/bin/shell.elf` (FAT/RSF).
3. GUI spawns `/bin/arakio_shell.elf` as a child process over pipes.
4. Game takes over display, accepts input, runs the civilization loop.

### 7.3 Required Syscall Usage
| Function | Syscall | Purpose |
| :--- | :--- | :--- |
| `vfs_open("/arakio/savegame")` | SYS_OPEN | Open save file |
| `vfs_read()` | SYS_READ | Read resource state |
| `vfs_write()` | SYS_WRITE | Save current game state |
| `SYS_MOUSE` | Get mouse position for UI |
| `SYS_FB_TEXT` | Render text UI |
| `SYS_FB_ENABLE` | Switch to 1024x768 for detailed map |
| `SYS_EXEC` / `SYS_SPAWN` | Spawn settler child tasks |

---

## 8. Design Philosophies for RazOS

### 8.1 Forced Simplicity
Since `MAX_TASKS = 16`, the game *must* have at most 15 settlers + 1 UI shell. This creates a tight, focused experience rather than an expansive 4X game.

### 8.2 Turn-Based in Real-Time
Using the 100 Hz PIT, the game progresses in discrete turns every 50ms, but because only one task runs at a time (round-robin), it feels sequential and manageable.

### 8.3 Memory is Precious
All game data (settler states, resources, town grid) must fit within the identity-mapped 16 MiB low RAM. No dynamic allocation beyond what the kernel heap provides.

### 8.4 No Virtual Memory
User tasks share the kernel PDEs for the identity-mapped region. Game code must not exceed certain virtual address ranges, or it will overwrite kernel data.

### 8.5 Input is Limited
No keyboard repeat, no gamepad, no joystick. Only PS/2 keyboard + mouse. UI must be navigable with minimal keys.

### 8.6 Aesthetic Nostalgia
The game deliberately uses 80x25 text with attribute colors, reminiscent of early Dungeon Manager / RPG games from the 1980s, but with management depth.

---

## 9. Future Expansion Ideas (Post-v0.1)

If the game succeeds, future versions could:
- Support **ext2 filesystem** for larger save games.
- Introduce **multi-tasking priorities** (some settlers act faster).
- Add **magic/tech tree** (spells, ancient ruins).
- Support **procedurally generated world maps** (seed-based).
- Add **network play** (two RazOS machines linking via serial).
- Introduce **3D framebuffer renderer** (VBE 1280x720x32 with sprite blitting).

---

*Designed for RazOS v0.1 — optimized for i686 hobby OS constraints.*