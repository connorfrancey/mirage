/* Mirage mod API, ABI version 1 (Mirage step 4).
 *
 * The one header a native mod needs. Plain C, so a mod can be built with any compiler (another MSVC toolset, clang)
 * and still work: no STL, no exceptions and no C++ types cross the boundary, every struct starts with its size, and
 * every function pointer is __cdecl.
 *
 * A native mod is a 32-bit DLL (the game is 32-bit) next to its mod.toml (entry = "my_mod.dll") that exports
 *
 *     MIRAGE_EXPORT uint32_t mirage_mod_abi(void) { return MIRAGE_ABI_VERSION; }
 *     MIRAGE_EXPORT int32_t mirage_mod_load(const MirageApi* api, MirageMod* mod);    // 0 = loaded
 *     MIRAGE_EXPORT void mirage_mod_unload(void);                                      // optional
 *
 * mirage_mod_load registers the mod's modules and their settings through `api`, which stays valid until
 * mirage_mod_unload returns. The runtime refuses a mod whose mirage_mod_abi() is newer than its own ABI.
 *
 * Rules that keep old mods working (checked by tests/test_abi.cpp):
 *   - MirageApi only grows: functions are appended, never removed, reordered or changed. A mod built against a newer
 *     header checks `api->size` before using a function that may be missing (MIRAGE_API_HAS).
 *   - Structs the mod fills (MirageModuleDesc) start with `size`; the runtime reads only the fields that size covers.
 *   - Strings are UTF-8 and copied by the runtime: a mod may pass temporaries.
 *
 * Threads: on_tick runs on the game thread (the engine tick), on_render on the render thread, inside the menu's frame
 * (draw with api->draw_*). on_enable / on_disable run where the module is switched (usually the render thread).
 * Everything else may be called from any of these. */
#ifndef MIRAGE_API_H
#define MIRAGE_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIRAGE_ABI_VERSION 1u

#if defined(_WIN32)
#define MIRAGE_CALL __cdecl
#define MIRAGE_EXPORT __declspec(dllexport)
#else
#define MIRAGE_CALL
#define MIRAGE_EXPORT __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
#define MIRAGE_EXTERN_C extern "C"
#else
#define MIRAGE_EXTERN_C
#endif

/* Handles: owned by the runtime, valid until the mod is unloaded */
typedef struct MirageMod MirageMod;            /* The mod itself (its id, folder, config) */
typedef struct MirageModule MirageModule;      /* A row in the menu */
typedef struct MirageSetting MirageSetting;    /* A control in a module's settings panel */

typedef enum MirageLogLevel {
    MIRAGE_LOG_DEBUG = 0,
    MIRAGE_LOG_INFO = 1,
    MIRAGE_LOG_WARN = 2,
    MIRAGE_LOG_ERROR = 3
} MirageLogLevel;

/* MirageModuleDesc.flags */
#define MIRAGE_MODULE_ACTION 0x1u                /* A button: on_trigger, no on/off state */
#define MIRAGE_MODULE_ENABLED_BY_DEFAULT 0x2u    /* On the first time the mod is loaded (the config remembers after) */
#define MIRAGE_MODULE_PANEL_OPEN 0x8u             /* Its settings panel is open the first time (a module that is
                                                    mostly its panel: a list) */
#define MIRAGE_MODULE_EVERY_TICK 0x4u            /* on_tick is never deferred when the menu is over its time budget
                                                    (a module that must see one exact frame: a jump on landing) */

/* setting_type: what a setting holds */
typedef enum MirageSettingType {
    MIRAGE_SETTING_BOOL = 0,
    MIRAGE_SETTING_INT = 1,
    MIRAGE_SETTING_FLOAT = 2,
    MIRAGE_SETTING_STRING = 3,
    MIRAGE_SETTING_CHOICE = 4,
    MIRAGE_SETTING_KEY = 5,
    MIRAGE_SETTING_COLOR = 6,   /* setting_get_int: the color packed as the draw functions take it (0xAABBGGRR) */
    MIRAGE_SETTING_UNKNOWN = -1
} MirageSettingType;

typedef void(MIRAGE_CALL* MirageCallback)(void* user);

/* What a module is: filled by the mod, copied by module_register */
typedef struct MirageModuleDesc {
    uint32_t size;                  /* sizeof(MirageModuleDesc) */
    const char* name;               /* Unique in the menu ("Hello"); the config saves it under this name */
    const char* tab;                /* Menu column ("Mods" if NULL); created when no module had it yet */
    const char* description;        /* One line, shown on hover (may be NULL) */
    int32_t order;                  /* Position in the column, lower first (100 if 0) */
    int32_t key;                    /* Default toggle key (virtual-key code), 0 = none */
    uint32_t flags;                 /* MIRAGE_MODULE_* */
    void* user;                     /* Passed back to every callback */
    MirageCallback on_enable;       /* Each may be NULL */
    MirageCallback on_disable;      /* Also on unload: undo what the module changed */
    MirageCallback on_tick;         /* Game thread, every tick while on */
    MirageCallback on_render;       /* Render thread, every frame while on */
    MirageCallback on_trigger;      /* Action modules: clicked or key pressed */
    /* Appended in step 9 (a mod built before has a smaller `size`: the runtime doesn't read these) */
    MirageCallback on_panel;        /* Render thread: draws (with api->ui()) in the module's settings panel, below its
                                       settings, while the panel is open. The panel's width: ui->content_width() */
} MirageModuleDesc;

/* ---- Game objects, events and function hooks (step 6) -------------------------------------------------------------- */
typedef struct MirageObject MirageObject;           /* A game object (an Actor, a Controller, ...); not owned: it lives
                                                       as long as the game keeps it, so look it up again rather than keep
                                                       it across ticks */
typedef struct MirageCall MirageCall;               /* A call of a game function: one a hook sees, or one the mod makes */
typedef struct MirageHook MirageHook;               /* A function hook */
typedef struct MirageSubscription MirageSubscription;   /* An event subscription */
typedef struct MirageDetour MirageDetour;           /* A detour of native code */
typedef struct MirageMidHook MirageMidHook;         /* A hook in the middle of native code (mid_hook_create) */
typedef struct MirageNativeCall MirageNativeCall;   /* One call of a mod native from the game's bytecode */

/* A value read from or written to a game object or a call, by dotted path ("Location.Z", "NewLocation", "ReturnValue") */
typedef enum MirageValueType {
    MIRAGE_VALUE_NONE = 0,      /* Nothing there (the path didn't resolve) */
    MIRAGE_VALUE_BOOL = 1,      /* i: 0/1 */
    MIRAGE_VALUE_INT = 2,       /* i (bytes and enums too) */
    MIRAGE_VALUE_FLOAT = 3,     /* f */
    MIRAGE_VALUE_OBJECT = 4,    /* o (NULL: none) */
    MIRAGE_VALUE_TEXT = 5,      /* text: a name or a string (written: names; strings only as a call's parameters,
                                   in a call the mod makes with call_begin) */
    MIRAGE_VALUE_STRUCT = 6,    /* A struct: reach its members with a longer path ("Location" -> "Location.X") */
    MIRAGE_VALUE_ARRAY = 7      /* An array: i = how many elements; reach one with "[n]" ("StreamingLevels[0]",
                                   0-based). Elements are read and written, the array isn't resized */
} MirageValueType;
typedef struct MirageValue {
    int32_t type;               /* MIRAGE_VALUE_* */
    int32_t i;
    float f;
    MirageObject* o;
    char text[256];             /* UTF-8, cut at 255 bytes */
} MirageValue;

/* hook_function: when the hook runs */
#define MIRAGE_HOOK_BEFORE 0    /* Before the function: may change its parameters, or call_skip() it */
#define MIRAGE_HOOK_AFTER 1     /* After it: its out parameters and "ReturnValue" are set */
#define MIRAGE_HOOK_REPLACE 2   /* Instead of it: set "ReturnValue" (the highest priority replace runs, alone) */
typedef void(MIRAGE_CALL* MirageHookFn)(void* user, MirageCall* call);
typedef void(MIRAGE_CALL* MirageNativeFn)(void* user, MirageNativeCall* call);

/* event_subscribe: what happened (MirageEvent.type) and what comes with it */
#define MIRAGE_EVENT_TICK 0           /* Game thread, every engine tick while in a level: number = seconds since the last */
#define MIRAGE_EVENT_LEVEL_LOAD 1     /* Game thread: value 0 a load starts, 1 it finished; text = the map ("edge_p") */
#define MIRAGE_EVENT_DEATH 2          /* Game thread: value 0 the player died (before the game handles it), 1 after */
#define MIRAGE_EVENT_PLAYER_STATE 3   /* Game thread: the player's move state changed: value = new EMovement, value2 = old */
#define MIRAGE_EVENT_KEY 4            /* A key went down (the game window's thread): value = virtual-key code */
#define MIRAGE_EVENT_STATE_RESTORED 5 /* Game thread: the TAS put back a memory snapshot. The game's memory went back in
                                         time (a mod's own memory didn't): every game object kept from before may be
                                         another or gone, so look them up again */
#define MIRAGE_EVENT_MEMORY_PRESSURE 6 /* Game thread: the memory manager's pressure level changed, or holds at High or
                                         Critical (again every 5 s): value = MIRAGE_MEMORY_* now. Give back what can be
                                         made again (caches; Lua: collectgarbage()). Never the game's memory */
/* World lifecycle (step 14). Game thread. Actors are compared tick to tick, only while a mod subscribes to them: an
 * actor made and destroyed within one tick isn't seen, and a level streaming in or out adds or removes its actors. */
#define MIRAGE_EVENT_ACTOR_ADDED 7    /* An actor came into play (spawned, or its level streamed in): object = it,
                                         text = its class's name */
#define MIRAGE_EVENT_ACTOR_REMOVED 8  /* An actor left play (destroyed, or its level went): object = the handle it had,
                                         to compare with ones kept; never use it (it is no longer valid) */
#define MIRAGE_EVENT_LEVEL_STREAMED 9 /* A streaming level became visible (value 1) or stopped being (value 0): text = its
                                         package name */
#define MIRAGE_EVENT_RESTART 10       /* A checkpoint restart: the player is a new pawn in the same level. Objects of the
                                         old player are gone */
#define MIRAGE_EVENT_ACTION 11        /* Game thread (step 8): one of the mod's own input actions (mod.toml [actions.<name>])
                                         went down (value 1) or came up (0): text = its name. Only to the mod that
                                         declared it. The engine's input as it gets it: a TAS's replayed keys too */
typedef struct MirageEvent {
    uint32_t size;              /* sizeof(MirageEvent) */
    int32_t type;               /* MIRAGE_EVENT_* */
    int32_t value, value2;
    float number;
    const char* text;           /* Valid during the callback; "" if none */
    MirageObject* object;       /* The event's object (MIRAGE_EVENT_ACTOR_*), else NULL. Appended (step 14): check
                                   size >= offsetof(MirageEvent, object) + sizeof(void*) before reading it */
} MirageEvent;
typedef void(MIRAGE_CALL* MirageEventFn)(void* user, const MirageEvent* event);

/* objects_of_class: flags */
#define MIRAGE_OBJECTS_DEFAULTS 0x1u    /* Class default objects too */

/* ---- World access (step 14) -----------------------------------------------------------------------------------------
 * A MirageObject is the object's address: once the object is gone, another object can come at the same address and in
 * the same slot of the engine's object list, and the old pointer would quietly mean the new object. A MirageHandle
 * also keeps what identifies the object (its slot, its name, its class): handle_object gives the object back only
 * while all of it still matches, else NULL. Plain data: keep it as long as you like, across ticks and level loads. */
typedef struct MirageHandle {
    uint32_t size;              /* sizeof(MirageHandle) */
    MirageObject* object;
    uint32_t slot;              /* Its index in the engine's object list */
    int32_t name_index, name_number;    /* Its name (an FName) */
    MirageObject* object_class;
} MirageHandle;

/* mid_hook_create: the registers at the hooked instruction, given to the callback, which may change them (esp is
 * read-only). continue_at: 0 runs the instructions the hook replaced and goes on after them; an address skips them and
 * goes on there with the registers as left. */
typedef struct MirageRegisters {
    uint32_t size;              /* sizeof(MirageRegisters), set by the runtime */
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t eflags;
    uint32_t continue_at;
} MirageRegisters;
typedef void(MIRAGE_CALL* MirageMidHookFn)(void* user, MirageRegisters* registers);
/* test_register: 1 when the test passed; 0 when it failed, with why in `message` (capacity bytes, NUL-terminated) */
typedef int32_t(MIRAGE_CALL* MirageTestFn)(void* user, char* message, uint32_t capacity);

/* movement_get: what the player is doing (step 4 of the next ten steps). The moves are TdGame's EMovement values
 * (MOVE_Walking 1, MOVE_Falling 2, MOVE_Jump 11, ...: the generated SDK lists them); move_object is the current move's
 * object (TdPawn.Moves[move]: a TdMove_*, its tuning properties readable by path). */
typedef struct MirageMovement {
    uint32_t size;              /* sizeof(MirageMovement) */
    int32_t move;               /* TdPawn.MovementState */
    int32_t previous_move;      /* TdPawn.OldMovementState */
    int32_t physics;            /* Actor.Physics (EPhysics: PHYS_Walking 1, PHYS_Falling 2, ...) */
    float velocity[3];
    float speed;                /* Horizontal speed (units a second) */
    MirageObject* move_object;
} MirageMovement;

/* physics_body_get / physics_body_set (step 6 of the next ten steps): a rigid body (a KActor, a prop) */
typedef struct MirageBody {
    uint32_t size;              /* sizeof(MirageBody) */
    float location[3];
    int32_t rotation[3];        /* Pitch, yaw, roll (65536 = a full turn) */
    float linear_velocity[3];   /* Unreal units a second */
    float angular_velocity[3];  /* Radians a second */
    float mass_scale;           /* Get only: the mass scale a prop was spawned with (1: the mesh's own mass) */
    float gravity_scale;        /* RB_BodyInstance.CustomGravityFactor */
    int32_t awake;              /* Simulating now (not asleep) */
    int32_t simulated;          /* Get only: Physics is PHYS_RigidBody and there is a body */
} MirageBody;
/* physics_body_set: which fields */
#define MIRAGE_BODY_LOCATION 1u
#define MIRAGE_BODY_ROTATION 2u
#define MIRAGE_BODY_LINEAR 4u
#define MIRAGE_BODY_ANGULAR 8u
/* 16 (mass): refused, with the reason logged (a live body's mass can't be changed in this engine: physics_spawn takes it) */
#define MIRAGE_BODY_GRAVITY 32u
#define MIRAGE_BODY_AWAKE 64u

/* world_trace: what the trace hit */
typedef struct MirageHit {
    uint32_t size;              /* sizeof(MirageHit) */
    int32_t hit;                /* 1: something was hit (else the rest is zero) */
    MirageObject* actor;        /* The actor hit; the world's own geometry (BSP, static meshes): the level's WorldInfo */
    MirageObject* component;    /* The primitive component hit */
    float location[3];
    float normal[3];
    float time;                 /* Where along the trace, 0..1 */
    char bone[64];              /* A skeletal mesh's bone, else "" */
    MirageObject* material;     /* With MIRAGE_TRACE_MATERIAL: the material hit (a MaterialInterface) when the engine
                                   reports one (BSP; static meshes often don't), else NULL */
    MirageObject* phys_material; /* ... and the PhysicalMaterial hit (the hit's, else the material's), else NULL */
} MirageHit;
#define MIRAGE_TRACE_ACTORS 1u  /* world_trace: actors too (else only the world's geometry) */
#define MIRAGE_TRACE_MATERIAL 2u /* world_trace: the material and physical material hit (a little slower) */
/* physics_joint */
#define MIRAGE_JOINT_BALL 0     /* Turns freely about the point */
#define MIRAGE_JOINT_HINGE 1    /* Turns only about the joint's X axis (its rotation's forward) */
/* physics_collision_get / _set */
#define MIRAGE_COLLIDE_ACTORS 1u     /* bCollideActors: touches (triggers, overlaps) */
#define MIRAGE_BLOCK_ACTORS 2u       /* bBlockActors: blocks pawns and actors */
#define MIRAGE_BLOCK_RIGID_BODY 4u   /* The collision component's BlockRigidBody: rigid bodies collide with it */

/* trigger_create (step 7 of the next ten steps): a trigger the engine checks (its own Trigger actor, a cylinder) */
#define MIRAGE_SHAPE_CYLINDER 0     /* The only shape: a box or sphere would need a volume's brush model, not made at runtime */
#define MIRAGE_TRIGGER_ENTER 0
#define MIRAGE_TRIGGER_LEAVE 1
#define MIRAGE_TRIGGER_STAY 2       /* Once a tick for each actor inside (only with `stay` set) */
typedef struct MirageTriggerDesc {
    uint32_t size;              /* sizeof(MirageTriggerDesc) */
    int32_t shape;              /* MIRAGE_SHAPE_CYLINDER */
    float location[3];
    float radius;               /* The cylinder's radius */
    float height;               /* Half its height (as the engine's CylinderComponent has it) */
    const char* class_name;     /* Only actors of this class or a subclass ("Pawn"); NULL or "": any */
    const char* tag;            /* Only actors with this Tag; NULL or "": any */
    int32_t stay;               /* 1: MIRAGE_TRIGGER_STAY callbacks too */
} MirageTriggerDesc;
/* `kind`: MIRAGE_TRIGGER_*; `other`: the actor that came in, went out or is inside. Game thread. */
typedef void(MIRAGE_CALL* MirageTriggerFn)(void* user, MirageObject* trigger, MirageObject* other, int32_t kind);

/* piece_create (step 7): the game's traversal pieces. A springboard is geometry, not a piece (a step 64 units high,
 * then a ledge 80 to 148 high 112 units further); ladders and balance beams aren't supported yet. */
#define MIRAGE_PIECE_SWING 0        /* A swing pole (TdSwingVolume): the bar is across `yaw` */
#define MIRAGE_PIECE_ZIPLINE 1      /* A zipline (TdZiplineVolume): from `location` (the high end) to `end` */
#define MIRAGE_PIECE_THIN_GRIP 1u   /* Swing: the narrow grip (the game's default is the wide one) */
#define MIRAGE_PIECE_SHIMMY 2u      /* Swing: shimmying along the bar allowed (the default snaps to its middle) */
typedef struct MiragePieceDesc {
    uint32_t size;              /* sizeof(MiragePieceDesc) */
    int32_t kind;               /* MIRAGE_PIECE_* */
    float location[3];          /* Swing: the bar's middle. Zipline: its start */
    float end[3];               /* Zipline: its end */
    int32_t yaw;                /* Swing: the direction the player swings to (65536 = a full turn) */
    float length;               /* Swing: the bar's length (0: 200) */
    float reach;                /* How near the player must come to the bar or cable (0: 150 swing, 120 zipline) */
    float landing_strip;        /* Zipline: no getting on this near its end (0: the game's 500) */
    uint32_t flags;             /* MIRAGE_PIECE_THIN_GRIP, MIRAGE_PIECE_SHIMMY */
} MiragePieceDesc;

/* move_register (step 8): a mod's own move. The callback runs on the game thread as the player enters the move
 * (MIRAGE_MOVE_START, seconds 0), every tick in it (MIRAGE_MOVE_TICK, seconds since the last) and as the player leaves
 * it (MIRAGE_MOVE_STOP), whatever moved the player out (the game's landing, a grab, death, another move). */
#define MIRAGE_MOVE_START 0
#define MIRAGE_MOVE_TICK 1
#define MIRAGE_MOVE_STOP 2
typedef void(MIRAGE_CALL* MirageMoveFn)(void* user, int32_t phase, float seconds);
typedef struct MirageMoveDesc {
    uint32_t size;              /* sizeof(MirageMoveDesc) */
    const char* name;           /* "DoubleJump": for the log and the mod manager */
    const char* behaves_as;     /* The move class it runs as: a game move ("TdMove_Falling": an air move whose landing,
                                   grabs and wall runs the game handles) or a mod class extending TdMove (step 12).
                                   NULL: TdMove_Falling */
    MirageMoveFn fn;
    void* user;
    /* Appended (step 9): the animation the move plays as the player enters it (anim_play), stopped as they leave it
     * while it still plays. NULL or "": none. A mod built before these passes size MIRAGE_MOVE_DESC_V1_SIZE. */
    const char* anim;
    int32_t anim_slot;          /* MIRAGE_ANIM_* (the game's moves use MIRAGE_ANIM_FULL_BODY) */
    float anim_rate;            /* 0: 1 */
    float anim_blend_in, anim_blend_out;
} MirageMoveDesc;
#define MIRAGE_MOVE_DESC_V1_SIZE 20u

/* anim_play (step 9): a TdPawn's custom animation slots (the game's CustomNodeType); a slot plays on the first-person
 * and the third-person mesh together */
#define MIRAGE_ANIM_CANNED 0
#define MIRAGE_ANIM_CANNED_UPPER_BODY 1
#define MIRAGE_ANIM_FULL_BODY 2         /* What the game's moves play their animations on */
#define MIRAGE_ANIM_FULL_BODY_DIR 3
#define MIRAGE_ANIM_UPPER_BODY 4
#define MIRAGE_ANIM_LOWER_BODY 5
#define MIRAGE_ANIM_CAMERA 6
#define MIRAGE_ANIM_WEAPON 7
#define MIRAGE_ANIM_FACE 8
#define MIRAGE_ANIM_LOOP 0x1u           /* anim_play flags */
#define MIRAGE_ANIM_ROOT_MOTION 0x2u    /* The sequence's root motion moves the pawn */
typedef struct MirageAnimState {
    uint32_t size;              /* sizeof(MirageAnimState) */
    int32_t playing, looping;
    char sequence[64];          /* "" when the slot has none */
    float position, length, rate;   /* Seconds into it, its length, its play rate */
} MirageAnimState;

/* mover_create (step 7): a moving platform, lift or door: a static mesh that blocks, that pawns stand on and ride */
typedef struct MirageMoverDesc {
    uint32_t size;              /* sizeof(MirageMoverDesc) */
    const char* mesh;           /* A static mesh's path ("Package.Group.Name"), as physics_spawn takes it */
    float location[3];
    int32_t rotation[3];        /* Pitch, yaw, roll (65536 = a full turn) */
    float scale[3];             /* The mesh's scale on each axis (0, 0, 0: 1) */
} MirageMoverDesc;

/* actors_query: which actors (every field optional; zero = any). Actors of the levels in play (the persistent level and
 * the visible streaming levels), from the runtime's per-tick actor lists: no walk of the whole object list. */
typedef struct MirageActorQuery {
    uint32_t size;              /* sizeof(MirageActorQuery) */
    const char* class_name;     /* "TdBotPawn", or by path "TdGame.TdBotPawn": that class and its subclasses */
    const char* tag;            /* Actor.Tag */
    const char* name;           /* The object's name ("TdBotPawn_3") */
    MirageObject* near_object;  /* With radius > 0: around this actor's Location ... */
    float x, y, z;              /* ... or around this point (when near_object is NULL) */
    float radius;               /* > 0: only within this distance; the results then come nearest first */
} MirageActorQuery;

/* ---- Script patching (step 8) ---------------------------------------------------------------------------------------
 * A loaded UnrealScript function's bytecode, opened as a tree of tokens (script_open), edited (script_set, script_add,
 * script_set_children) and put in place of the function's own code (script_apply): the game's VM runs it, no native
 * detour. Jump targets and skip sizes are recomputed from the tree. script_restore, or the mod's unload, puts the
 * original back. Game thread. script_dump lists the tokens (with their indices) to find what to change. */
typedef struct MirageScript MirageScript;          /* A function's bytecode, open for editing (owned by the mod) */
typedef struct MirageToken {
    uint32_t size;              /* sizeof(MirageToken): set it before script_get / script_set / script_add */
    int32_t kind;               /* The token's kind: script_kind("FloatConst"), script_kind_name(kind) */
    int32_t native_index;       /* NativeFunction: the native's index (171: float * float, 174: float + float) */
    int32_t int_value;          /* IntConst */
    float floats[3];            /* FloatConst: floats[0]; VectorConst */
    int32_t ints[3];            /* RotationConst */
    MirageObject* object;       /* The object operand: a variable's property, a function, a class (NULL: none) */
    MirageObject* object2;      /* A second one (StructMember's struct, Context's property) */
    char name[64];              /* The name operand (VirtualFunction's function, NameConst); written: an existing name */
    uint16_t word, word2;       /* Skips and jump targets as decoded (script_apply recomputes them) */
    uint8_t byte_value, byte_value2, reserved[2];   /* ByteConst / IntConstByte, cast type, flags */
    int32_t target;             /* A jump added by the mod: the token it goes to (-1: as decoded, -2: the script's end) */
    uint32_t memory_offset;     /* Where it was in the code when opened (read only; 0 for an added token) */
    char text[256];             /* StringConst / UnicodeStringConst, UTF-8 */
} MirageToken;

/* ---- The UI layer (step 9): windows and widgets, immediate mode (they are made again every frame) ------------------
 * The menu's own ImGui, through a C table, so a mod never links ImGui (any version, any compiler). Call these only on
 * the render thread: in on_render (windows of the mod's own: window_begin / window_end) or in on_panel (widgets in the
 * module's settings panel). Every window_begin and child_begin has its end; table_begin, tree_node and popup_begin
 * too when they returned 1. Widgets are told apart by their label: two with the same label in one window need an
 * id_push or a "##suffix" ("Delete##3" shows "Delete"). Sizes are pixels; 0 means "fit". Colors are 0xAABBGGRR. */
typedef struct MirageUi MirageUi;

/* window_begin flags (ImGui's ImGuiWindowFlags) */
#define MIRAGE_WINDOW_NO_TITLE 0x1u
#define MIRAGE_WINDOW_NO_RESIZE 0x2u
#define MIRAGE_WINDOW_NO_MOVE 0x4u
#define MIRAGE_WINDOW_NO_SCROLLBAR 0x8u
#define MIRAGE_WINDOW_NO_COLLAPSE 0x20u
#define MIRAGE_WINDOW_AUTO_SIZE 0x40u
#define MIRAGE_WINDOW_NO_BACKGROUND 0x80u
#define MIRAGE_WINDOW_NO_INPUTS 0xC0200u        /* Click-through: an overlay */
#define MIRAGE_WINDOW_MENU_ONLY 0x80000000u     /* Mirage: shown only while the menu is open */
/* input_text flags */
#define MIRAGE_INPUT_ENTER_RETURNS 0x20u        /* Returns 1 when Enter is pressed, not on every change */
#define MIRAGE_INPUT_READ_ONLY 0x4000u
#define MIRAGE_INPUT_PASSWORD 0x8000u
#define MIRAGE_INPUT_MULTILINE 0x40000000u      /* Mirage: a text box of several lines (`height` tall) */
/* table_begin flags (ImGuiTableFlags) */
#define MIRAGE_TABLE_RESIZABLE 0x1u
#define MIRAGE_TABLE_ROW_BG 0x40u
#define MIRAGE_TABLE_BORDERS 0x780u
#define MIRAGE_TABLE_SIZING_FIXED 0x2000u
#define MIRAGE_TABLE_SCROLL_Y 0x2000000u        /* Rows scroll inside the given height */
/* table_column flags (ImGuiTableColumnFlags) */
#define MIRAGE_COLUMN_STRETCH 0x8u              /* Shares what is left */
#define MIRAGE_COLUMN_FIXED 0x10u               /* `width` pixels wide */
/* color_push: what is colored (ImGuiCol) */
#define MIRAGE_COLOR_TEXT 0
#define MIRAGE_COLOR_TEXT_DISABLED 1
#define MIRAGE_COLOR_WINDOW_BG 2
#define MIRAGE_COLOR_CHILD_BG 3
#define MIRAGE_COLOR_BORDER 5
#define MIRAGE_COLOR_FRAME_BG 7
#define MIRAGE_COLOR_BUTTON 21
#define MIRAGE_COLOR_BUTTON_HOVERED 22
#define MIRAGE_COLOR_BUTTON_ACTIVE 23
#define MIRAGE_COLOR_HEADER 24
#define MIRAGE_COLOR_PLOT_LINES 40
#define MIRAGE_COLOR_PLOT_HISTOGRAM 42

struct MirageUi {
    uint32_t size;                  /* sizeof(MirageUi) of the runtime: like MirageApi, it only grows */

    /* Windows. Always call window_end after window_begin, whatever it returned (0: collapsed or hidden, draw nothing
     * in it). `open` (may be NULL) gets a close button and is set to 0 when it's clicked. window_next_pos / _size go
     * before window_begin; unless `always`, only the first time the window is seen (the menu remembers where the
     * player put it). x or y < 0: centered on the screen. */
    int32_t(MIRAGE_CALL* window_begin)(const char* title, int32_t* open, uint32_t flags);
    void(MIRAGE_CALL* window_end)(void);
    void(MIRAGE_CALL* window_next_pos)(float x, float y, int32_t always);
    void(MIRAGE_CALL* window_next_size)(float width, float height, int32_t always);
    void(MIRAGE_CALL* window_next_bg_alpha)(float alpha);
    int32_t(MIRAGE_CALL* child_begin)(const char* id, float width, float height, int32_t border);  /* Always child_end */
    void(MIRAGE_CALL* child_end)(void);

    /* Layout */
    void(MIRAGE_CALL* same_line)(float offset, float spacing);       /* Next widget on this line (0, -1: the defaults) */
    void(MIRAGE_CALL* separator)(void);
    void(MIRAGE_CALL* spacing)(void);
    void(MIRAGE_CALL* indent)(float width);                          /* 0: the default; unindent by the same */
    void(MIRAGE_CALL* unindent)(float width);
    void(MIRAGE_CALL* next_width)(float width);                      /* The next widget's width; < 0: leave that much */
    float(MIRAGE_CALL* content_width)(void);                         /* Room left on this line */
    float(MIRAGE_CALL* content_height)(void);
    float(MIRAGE_CALL* line_height)(void);                           /* A line of text, with its spacing */
    void(MIRAGE_CALL* cursor_screen_pos)(float* x, float* y);        /* Where the next widget goes, screen pixels */
    void(MIRAGE_CALL* dummy)(float width, float height);             /* Empty space */
    void(MIRAGE_CALL* id_push)(const char* id);
    void(MIRAGE_CALL* id_push_int)(int32_t id);
    void(MIRAGE_CALL* id_pop)(void);
    void(MIRAGE_CALL* disabled_begin)(int32_t disabled);            /* Always disabled_end */
    void(MIRAGE_CALL* disabled_end)(void);
    void(MIRAGE_CALL* color_push)(int32_t what, uint32_t color);     /* MIRAGE_COLOR_*: pop as many as pushed */
    void(MIRAGE_CALL* color_pop)(int32_t count);
    void(MIRAGE_CALL* font_scale)(float scale);                     /* The current window's text size (1: normal) */

    /* Text */
    void(MIRAGE_CALL* text)(const char* text);
    void(MIRAGE_CALL* text_colored)(uint32_t color, const char* text);
    void(MIRAGE_CALL* text_disabled)(const char* text);
    void(MIRAGE_CALL* text_wrapped)(const char* text);
    void(MIRAGE_CALL* label_text)(const char* label, const char* text);     /* "text   label", aligned like a widget */
    void(MIRAGE_CALL* bullet_text)(const char* text);

    /* Widgets: 1 when the player used it this frame (clicked it, changed the value) */
    int32_t(MIRAGE_CALL* button)(const char* label, float width, float height);
    int32_t(MIRAGE_CALL* small_button)(const char* label);
    int32_t(MIRAGE_CALL* checkbox)(const char* label, int32_t* value);
    int32_t(MIRAGE_CALL* radio)(const char* label, int32_t active);
    int32_t(MIRAGE_CALL* slider_float)(const char* label, float* value, float min, float max, const char* format);
    int32_t(MIRAGE_CALL* slider_int)(const char* label, int32_t* value, int32_t min, int32_t max, const char* format);
    int32_t(MIRAGE_CALL* drag_float)(const char* label, float* value, float speed, float min, float max, const char* format);
    int32_t(MIRAGE_CALL* drag_int)(const char* label, int32_t* value, float speed, int32_t min, int32_t max);
    int32_t(MIRAGE_CALL* input_int)(const char* label, int32_t* value, int32_t step);
    int32_t(MIRAGE_CALL* input_float)(const char* label, float* value, float step, const char* format);
    /* Edits the text in `buffer` (`capacity` bytes, with the terminator). MIRAGE_INPUT_MULTILINE: `height` tall. */
    int32_t(MIRAGE_CALL* input_text)(const char* label, char* buffer, uint32_t capacity, uint32_t flags, float height);
    /* `items`: the choices, each ended by a zero byte, the list by one more. *current: the chosen index */
    int32_t(MIRAGE_CALL* combo)(const char* label, int32_t* current, const char* items);
    int32_t(MIRAGE_CALL* selectable)(const char* label, int32_t selected, float width, float height);
    int32_t(MIRAGE_CALL* color_edit)(const char* label, uint32_t* rgba);
    void(MIRAGE_CALL* progress_bar)(float fraction, float width, float height, const char* overlay);   /* overlay: NULL */
    /* A chart of `count` values; min == max: from the values */
    void(MIRAGE_CALL* plot_lines)(const char* label, const float* values, int32_t count, float min, float max,
                                   float width, float height, const char* overlay);
    void(MIRAGE_CALL* plot_histogram)(const char* label, const float* values, int32_t count, float min, float max,
                                       float width, float height, const char* overlay);

    /* Trees: tree_node returns 1 when open (then tree_pop); a collapsing header has no pop */
    int32_t(MIRAGE_CALL* tree_node)(const char* label, int32_t default_open);
    void(MIRAGE_CALL* tree_pop)(void);
    int32_t(MIRAGE_CALL* collapsing_header)(const char* label, int32_t default_open);

    /* Tables: table_begin returns 1 when shown (then table_end). The columns first, then row by row. */
    int32_t(MIRAGE_CALL* table_begin)(const char* id, int32_t columns, uint32_t flags, float width, float height);
    void(MIRAGE_CALL* table_column)(const char* name, uint32_t flags, float width);
    void(MIRAGE_CALL* table_headers)(void);                          /* A row with the columns' names */
    void(MIRAGE_CALL* table_next_row)(void);
    int32_t(MIRAGE_CALL* table_next_column)(void);                   /* 1: that column is visible */
    void(MIRAGE_CALL* table_end)(void);

    /* The last widget, and popups */
    int32_t(MIRAGE_CALL* item_hovered)(void);
    int32_t(MIRAGE_CALL* item_clicked)(int32_t button);              /* 0 left, 1 right, 2 middle */
    int32_t(MIRAGE_CALL* item_active)(void);                         /* Held down, or being edited */
    void(MIRAGE_CALL* item_rect)(float* x1, float* y1, float* x2, float* y2);   /* Its box, screen pixels */
    void(MIRAGE_CALL* tooltip)(const char* text);                    /* Shown now (call it when item_hovered) */
    void(MIRAGE_CALL* popup_open)(const char* id);
    int32_t(MIRAGE_CALL* popup_begin)(const char* id);               /* 1: open, draw it, then popup_end */
    int32_t(MIRAGE_CALL* popup_context_item)(const char* id);        /* Right-click on the last widget; 1: popup_end */
    void(MIRAGE_CALL* popup_end)(void);
    void(MIRAGE_CALL* popup_close)(void);                            /* The popup being drawn */
    void(MIRAGE_CALL* focus_keyboard)(void);                         /* The next widget gets the keyboard */

    /* Scrolling of the current window */
    float(MIRAGE_CALL* scroll_y)(void);
    float(MIRAGE_CALL* scroll_max_y)(void);
    void(MIRAGE_CALL* scroll_to_bottom)(void);

    /* Drawing in the current window (over its widgets), screen pixels like draw_* */
    void(MIRAGE_CALL* window_draw_rect)(float x1, float y1, float x2, float y2, uint32_t color, float rounding,
                                         float thickness);          /* thickness 0: filled */
    void(MIRAGE_CALL* window_draw_text)(float x, float y, uint32_t color, const char* text);
    void(MIRAGE_CALL* window_draw_line)(float x1, float y1, float x2, float y2, uint32_t color, float thickness);
    void(MIRAGE_CALL* window_draw_circle)(float x, float y, float radius, uint32_t color, float thickness);  /* 0: filled */

    /* Input as the menu's ImGui sees it */
    int32_t(MIRAGE_CALL* key_pressed)(int32_t vk);                   /* Went down this frame (repeats when held) */
    int32_t(MIRAGE_CALL* wants_keyboard)(void);                      /* A text box has the keyboard */
    void(MIRAGE_CALL* mouse_pos)(float* x, float* y);
    float(MIRAGE_CALL* time)(void);                                  /* Seconds the menu has run */
    float(MIRAGE_CALL* delta_time)(void);                            /* Seconds since the last frame */

    /* Appended */
    void(MIRAGE_CALL* next_open)(int32_t open, int32_t always);      /* The next tree node opened or closed */
    int32_t(MIRAGE_CALL* input_text_hint)(const char* label, const char* hint, char* buffer, uint32_t capacity,
                                          uint32_t flags);           /* input_text with a grey hint while empty */
    void(MIRAGE_CALL* align_text_to_frame)(void);                    /* Text on this line lines up with widgets */
    void(MIRAGE_CALL* text_size)(const char* text, float* width, float* height);
    float(MIRAGE_CALL* frame_height)(void);                          /* A widget's height */
    void(MIRAGE_CALL* window_rect)(float* x1, float* y1, float* x2, float* y2);  /* The current window's box */
    /* Drawing over every window (the foreground), screen pixels; thickness 0: filled */
    void(MIRAGE_CALL* overlay_rect)(float x1, float y1, float x2, float y2, uint32_t color, float rounding, float thickness);
    /* Text `size` pixels tall in the current window (0: the window's size) */
    void(MIRAGE_CALL* window_draw_text_sized)(float x, float y, uint32_t color, float size, const char* text);
    /* Style of what comes next until style_pop: MIRAGE_STYLE_* (x, and y where it has one) */
    void(MIRAGE_CALL* style_push)(int32_t what, float x, float y);
    void(MIRAGE_CALL* style_pop)(int32_t count);
    void(MIRAGE_CALL* font_push)(int32_t font);                      /* MIRAGE_FONT_*; pop with font_pop */
    void(MIRAGE_CALL* font_pop)(void);
    void(MIRAGE_CALL* clipboard_set)(const char* text);
    int32_t(MIRAGE_CALL* item_double_clicked)(void);                 /* The last widget, left button */
    int32_t(MIRAGE_CALL* item_deactivated)(void);                    /* The last widget stopped being edited this frame */
};

/* font_push */
#define MIRAGE_FONT_MENU 0
#define MIRAGE_FONT_MONO 1        /* Monospace (the console's) */

/* style_push: what */
#define MIRAGE_STYLE_WINDOW_PADDING 0     /* x, y */
#define MIRAGE_STYLE_WINDOW_BORDER 1      /* x: the border's thickness (0: none) */
#define MIRAGE_STYLE_ITEM_SPACING 2       /* x, y */
#define MIRAGE_STYLE_FRAME_PADDING 3      /* x, y */

/* theme_color: which */
#define MIRAGE_THEME_ACCENT 0
#define MIRAGE_THEME_TEXT 1
#define MIRAGE_THEME_TEXT_DIM 2
#define MIRAGE_THEME_PANEL 3      /* A settings panel's background */

/* ---- 3D drawing in the world (step 9) ------------------------------------------------------------------------------
 * Flat-colored triangles and lines in world units, drawn by the runtime's Direct3D renderer inside the game's frame
 * (hidden behind the world where its depth buffer is there, else an overlay), with the engine's own view. One scene at
 * a time (the last mod to set it): the collision view's. Layers are replaced whole; set them from the game thread. */
typedef struct MirageWorldVertex {
    float x, y, z;
    uint32_t color;             /* 0xAARRGGBB (Direct3D's order, not the draw functions') */
} MirageWorldVertex;
typedef struct MirageWorldLabel {
    float x, y, z;
    uint32_t color;             /* 0xAARRGGBB */
    const char* text;           /* Copied */
} MirageWorldLabel;
typedef struct MirageWorldMesh {
    uint32_t size;              /* sizeof(MirageWorldMesh) */
    const MirageWorldVertex* triangles;     /* A triangle list: 3 vertices each */
    uint32_t triangle_vertices;
    const MirageWorldVertex* lines;         /* A line list: 2 vertices each */
    uint32_t line_vertices;
    const MirageWorldLabel* labels;         /* Text at a world position (MIRAGE_WORLD_SCENE only) */
    uint32_t label_count;
    uint32_t shapes;            /* For the stats: how many shapes it is */
    float build_ms;             /* For the stats: how long building it took */
} MirageWorldMesh;
/* world_draw_set: the layer */
#define MIRAGE_WORLD_SCENE 0      /* The main scene (rebuilt now and then) */
#define MIRAGE_WORLD_MOVING 1     /* Small geometry that moves, replaced every tick */
#define MIRAGE_WORLD_STATIC 2     /* Large world geometry; its faces at static_opacity */
typedef struct MirageWorldStyle {
    uint32_t size;              /* sizeof(MirageWorldStyle) */
    float opacity;              /* Faces (outlines are opaque) */
    int32_t overlay;            /* 1: always on top (no depth test) */
    float fov_offset;           /* Degrees added to the camera's */
    float aspect;               /* 0: from the viewport */
    float near_plane;           /* Used when the engine's is unknown */
    float static_opacity;       /* Faces of MIRAGE_WORLD_STATIC */
} MirageWorldStyle;
typedef struct MirageWorldStats {
    uint32_t size;              /* sizeof(MirageWorldStats): set it before world_draw_stats */
    int32_t drawn;              /* The last frame drew something */
    int32_t in_scene;           /* ... inside the game's frame (depth tested); 0: as an overlay */
    int32_t overlay_fallback;   /* The game's scene pass wasn't found: overlay only */
    uint32_t triangles, lines, shapes, labels, static_triangles, static_lines;
    float build_ms;
} MirageWorldStats;
/* camera_get: the player's view */
typedef struct MirageCamera {
    uint32_t size;              /* sizeof(MirageCamera): set it before the call */
    float x, y, z;
    int32_t pitch, yaw, roll;   /* Unreal rotation units (65536 a turn) */
    float fov;                  /* Degrees */
} MirageCamera;

/* memory_stats: the process's memory and the mod's share (the runtime's memory manager) */
#define MIRAGE_MEMORY_NORMAL 0
#define MIRAGE_MEMORY_ELEVATED 1
#define MIRAGE_MEMORY_HIGH 2
#define MIRAGE_MEMORY_CRITICAL 3
typedef struct MirageMemoryStats {
    uint32_t size;                  /* sizeof(MirageMemoryStats): set it before the call */
    int32_t pressure;               /* MIRAGE_MEMORY_* */
    uint64_t process_private;       /* The process's commit charge (bytes) */
    uint64_t process_working_set;
    uint64_t address_free;          /* Free address space (a 32-bit game: what runs out first) */
    uint64_t address_largest_free;  /* Its largest block; 0 = not measured yet */
    uint64_t menu_heap;             /* The menu's own heap, live */
    uint64_t mod_lua;               /* This mod's Lua state(s), 0 for a native mod (its own CRT is its own) */
} MirageMemoryStats;

/* tas_command: what to do (the runtime's TAS engine) */
#define MIRAGE_TAS_PLAY 0
#define MIRAGE_TAS_RESTART 1
#define MIRAGE_TAS_STOP 2
#define MIRAGE_TAS_TOGGLE_PAUSE 3
#define MIRAGE_TAS_ADVANCE 4          /* arg: frames */
#define MIRAGE_TAS_TAKE_OVER 5
#define MIRAGE_TAS_GOTO 6             /* arg: the frame */
#define MIRAGE_TAS_FRAME_BACK 7       /* arg: frames */
#define MIRAGE_TAS_GOTO_BOOKMARK 8    /* arg: +1 next, -1 previous */
#define MIRAGE_TAS_REWIND 9
#define MIRAGE_TAS_KEY_CAMERA 10      /* arg: the frame: a camera key from the current view */
#define MIRAGE_TAS_CLEAR 11
#define MIRAGE_TAS_RESET_SYNC 12
#define MIRAGE_TAS_UNSAVED 13         /* Returns 1 when the replay has changes not saved to a file */

/* input_key_state: a key as the game gets it */
typedef struct MirageKeyState {
    uint32_t size;          /* sizeof(MirageKeyState): set it before the call */
    int32_t held;
    uint32_t presses;       /* Since the counts were last reset (input_reset_counts) */
    double down, up;        /* When it last went down / came up, on input_now()'s clock; < 0: never */
} MirageKeyState;

/* The runtime's functions. Only grows; `size` says how much of it this runtime has. */
typedef struct MirageApi {
    uint32_t size;                  /* sizeof(MirageApi) of the runtime */
    uint32_t abi_version;           /* MIRAGE_ABI_VERSION of the runtime */
    const char* runtime_version;    /* "0.1.0" */

    /* ---- Logging: into the menu's log, prefixed with the mod's id ---------------------------------------------- */
    void(MIRAGE_CALL* log)(MirageMod* mod, int32_t level, const char* text);

    /* ---- The mod ------------------------------------------------------------------------------------------------ */
    const char*(MIRAGE_CALL* mod_id)(MirageMod* mod);            /* "hello" (from mod.toml) */
    const char*(MIRAGE_CALL* mod_version)(MirageMod* mod);       /* "1.0.0" */
    const char*(MIRAGE_CALL* mod_dir)(MirageMod* mod);           /* Its folder, UTF-8, no trailing slash */

    /* ---- Modules ------------------------------------------------------------------------------------------------ */
    /* NULL when the name is taken or the description is invalid (the reason is logged) */
    MirageModule*(MIRAGE_CALL* module_register)(MirageMod* mod, const MirageModuleDesc* desc);
    int32_t(MIRAGE_CALL* module_enabled)(MirageModule* module);
    void(MIRAGE_CALL* module_set_enabled)(MirageModule* module, int32_t on);

    /* ---- Settings: controls in the module's panel, saved with the menu's config ------------------------------- */
    /* Made in mod_load, before the config is read: the saved value replaces `value`. NULL if the name is taken. */
    MirageSetting*(MIRAGE_CALL* setting_checkbox)(MirageModule* module, const char* name, int32_t value,
                                                  const char* tooltip);
    MirageSetting*(MIRAGE_CALL* setting_slider)(MirageModule* module, const char* name, float value, float min,
                                                float max, const char* format, const char* tooltip);
    /* min and max are clamped to +-(INT32_MAX / 2), the most an int slider takes */
    MirageSetting*(MIRAGE_CALL* setting_slider_int)(MirageModule* module, const char* name, int32_t value, int32_t min,
                                                    int32_t max, const char* tooltip);
    MirageSetting*(MIRAGE_CALL* setting_text)(MirageModule* module, const char* name, const char* value,
                                              const char* tooltip);
    MirageSetting*(MIRAGE_CALL* setting_key)(MirageModule* module, const char* name, int32_t vk, const char* tooltip);

    /* Values. bool/int/float read any numeric setting (a checkbox is 0/1); a key setting's value is its key. */
    int32_t(MIRAGE_CALL* setting_get_int)(MirageSetting* setting);
    float(MIRAGE_CALL* setting_get_float)(MirageSetting* setting);
    void(MIRAGE_CALL* setting_set_int)(MirageSetting* setting, int32_t value);      /* Clamped to the range */
    void(MIRAGE_CALL* setting_set_float)(MirageSetting* setting, float value);
    /* Text: copies up to `capacity` bytes (with the terminator) and returns the full length */
    uint32_t(MIRAGE_CALL* setting_get_text)(MirageSetting* setting, char* buffer, uint32_t capacity);
    void(MIRAGE_CALL* setting_set_text)(MirageSetting* setting, const char* value);
    /* A key setting is held down right now (with the modifiers it was bound with) */
    int32_t(MIRAGE_CALL* key_down)(MirageSetting* setting);

    /* ---- Per-mod config: <mod folder>/config.toml, for what isn't a setting ----------------------------------- */
    /* Copies up to `capacity` bytes and returns the full length; `fallback` (may be NULL) when the key isn't set */
    uint32_t(MIRAGE_CALL* config_get)(MirageMod* mod, const char* key, const char* fallback, char* buffer,
                                      uint32_t capacity);
    void(MIRAGE_CALL* config_set)(MirageMod* mod, const char* key, const char* value);    /* Written right away */

    /* ---- Drawing: only in on_render, in screen pixels, colors 0xAABBGGRR (as ImGui's IM_COL32) ---------------- */
    void(MIRAGE_CALL* screen_size)(float* width, float* height);
    void(MIRAGE_CALL* draw_text)(float x, float y, uint32_t color, const char* text);
    void(MIRAGE_CALL* draw_line)(float x1, float y1, float x2, float y2, uint32_t color, float thickness);
    void(MIRAGE_CALL* draw_rect)(float x1, float y1, float x2, float y2, uint32_t color, float thickness);
    void(MIRAGE_CALL* draw_rect_filled)(float x1, float y1, float x2, float y2, uint32_t color);
    void(MIRAGE_CALL* text_size)(const char* text, float* width, float* height);

    /* ---- Settings declared in mod.toml ([settings.<key>]) ---------------------------------------------------------
     * The runtime makes them when their module registers (module_register returns with them in place). Their values
     * are read and written with the setting_get / setting_set functions above (a choice is its option's index as an
     * int, its option's text as text). */
    MirageSetting*(MIRAGE_CALL* setting_find)(MirageMod* mod, const char* key);    /* NULL if the mod has none such */
    int32_t(MIRAGE_CALL* setting_type)(MirageSetting* setting);                    /* MIRAGE_SETTING_* */

    /* ---- Events (step 6). Each callback runs on the thread named at its MIRAGE_EVENT_*. Removed at the mod's unload. */
    MirageSubscription*(MIRAGE_CALL* event_subscribe)(MirageMod* mod, int32_t type, MirageEventFn fn, void* user);
    void(MIRAGE_CALL* event_unsubscribe)(MirageSubscription* subscription);

    /* ---- Function hooks (step 6): the game's UnrealScript functions, by path ("Engine.Actor.SetLocation", a state's
     * "TdGame.TdPawn.Walking.EndState"). Game thread. Hooks of one function run by priority, higher first. A native
     * function (FUNC_Native) can be hooked before and after, without parameters; one called by native index from
     * script isn't seen at all. NULL when it can't be hooked (the log says why); a function not loaded yet (a level's)
     * is hooked when it is. Removed at the mod's unload. */
    MirageHook*(MIRAGE_CALL* hook_function)(MirageMod* mod, const char* function, int32_t when, int32_t priority,
                                            MirageHookFn fn, void* user);
    void(MIRAGE_CALL* hook_remove)(MirageHook* hook);

    /* ---- Calls: what a hook sees, or a call the mod makes (call_begin, set its parameters, call_invoke, read its
     * out parameters and "ReturnValue", call_end). Game thread. */
    MirageObject*(MIRAGE_CALL* call_object)(MirageCall* call);          /* The object it's called on */
    const char*(MIRAGE_CALL* call_function)(MirageCall* call);          /* "Engine.Actor.SetLocation" */
    void(MIRAGE_CALL* call_skip)(MirageCall* call);                     /* A before hook: the function doesn't run */
    int32_t(MIRAGE_CALL* call_get)(MirageCall* call, const char* path, MirageValue* out);       /* 0: no such parameter */
    int32_t(MIRAGE_CALL* call_set)(MirageCall* call, const char* path, const MirageValue* in);  /* 0: not set */
    MirageCall*(MIRAGE_CALL* call_begin)(MirageObject* object, const char* function);  /* Its class's (or a parent's) */
    int32_t(MIRAGE_CALL* call_invoke)(MirageCall* call);                /* 1: it ran */
    void(MIRAGE_CALL* call_end)(MirageCall* call);

    /* ---- Game objects (step 6). Game thread. NULL while loading or outside a level. */
    MirageObject*(MIRAGE_CALL* player_pawn)(void);
    MirageObject*(MIRAGE_CALL* player_controller)(void);
    MirageObject*(MIRAGE_CALL* world_info)(void);
    MirageObject*(MIRAGE_CALL* object_find)(const char* full_name);    /* "TdGame.Default__TdPawn", "Class Engine.Actor" */
    int32_t(MIRAGE_CALL* object_get)(MirageObject* object, const char* path, MirageValue* out);
    int32_t(MIRAGE_CALL* object_set)(MirageObject* object, const char* path, const MirageValue* in);
    uint32_t(MIRAGE_CALL* object_name)(MirageObject* object, char* buffer, uint32_t capacity);         /* "TdPlayerPawn_0" */
    uint32_t(MIRAGE_CALL* object_class_name)(MirageObject* object, char* buffer, uint32_t capacity);   /* "TdPlayerPawn" */
    int32_t(MIRAGE_CALL* object_is_a)(MirageObject* object, const char* class_name);   /* An instance of it or a subclass */

    /* ---- Native code (step 6): detours of the game's functions, chained by the runtime ----------------------------
     * Several mods may detour one function: they run by priority, higher first, each calling its *original (the next
     * detour, or the real function); the runtime keeps every *original right as detours come and go, so keep it in a
     * variable that lives as long as the mod. A function the menu hooks itself is refused. Removed at the mod's unload. */
    MirageDetour*(MIRAGE_CALL* detour_create)(MirageMod* mod, void* target, void* detour, int32_t priority, void** original);
    void(MIRAGE_CALL* detour_remove)(MirageDetour* detour);
    /* A byte pattern in the game's code ('x' in `mask` must match, '?' is any byte), NULL if not found */
    void*(MIRAGE_CALL* find_pattern)(const char* pattern, const char* mask);

    /* ---- Script patching (step 8; see MirageToken). Game thread. -------------------------------------------------
     * Token indices are 0-based; script_children / script_set_children with index -1 are the top-level statements. */
    MirageScript*(MIRAGE_CALL* script_open)(MirageMod* mod, const char* function);   /* NULL: none, or no script */
    void(MIRAGE_CALL* script_close)(MirageScript* script);
    int32_t(MIRAGE_CALL* script_count)(MirageScript* script);                        /* Tokens */
    int32_t(MIRAGE_CALL* script_get)(MirageScript* script, int32_t index, MirageToken* out);       /* 0: no such */
    int32_t(MIRAGE_CALL* script_set)(MirageScript* script, int32_t index, const MirageToken* in);  /* 0: not set */
    int32_t(MIRAGE_CALL* script_add)(MirageScript* script, const MirageToken* in);   /* Its index, -1 if refused */
    /* Copies up to `capacity` indices and returns how many there are (-1: no such token) */
    int32_t(MIRAGE_CALL* script_children)(MirageScript* script, int32_t index, int32_t* out, int32_t capacity);
    int32_t(MIRAGE_CALL* script_set_children)(MirageScript* script, int32_t index, const int32_t* children, int32_t count);
    int32_t(MIRAGE_CALL* script_apply)(MirageScript* script);        /* 1: in place (the log says why not) */
    int32_t(MIRAGE_CALL* script_restore)(MirageMod* mod, const char* function);      /* 1: it was patched */
    uint32_t(MIRAGE_CALL* script_dump)(MirageScript* script, char* buffer, uint32_t capacity);    /* Full length */
    int32_t(MIRAGE_CALL* script_kind)(const char* name);            /* -1: no such kind */
    const char*(MIRAGE_CALL* script_kind_name)(int32_t kind);        /* "Bad" if none */

    /* ---- The menu (step 9) ---------------------------------------------------------------------------------------- */
    void(MIRAGE_CALL* notify)(MirageMod* mod, const char* text);   /* A notification on screen for a few seconds. Any thread */
    /* More drawing (on_render only, like the others) */
    void(MIRAGE_CALL* draw_circle)(float x, float y, float radius, uint32_t color, float thickness);
    void(MIRAGE_CALL* draw_circle_filled)(float x, float y, float radius, uint32_t color);
    float(MIRAGE_CALL* frame_rate)(void);       /* Frames per second, averaged over the last second or so */
    /* A color picker; `rgba` packed like the draw colors (0xAABBGGRR). Its value: setting_get_int */
    MirageSetting*(MIRAGE_CALL* setting_color)(MirageModule* module, const char* name, uint32_t rgba, const char* tooltip);

    /* ---- More game objects (step 9). Game thread. ----------------------------------------------------------------
     * The live objects of a class or its subclasses: `class_name` is a short name ("GameEngine") or a path
     * ("Engine.GameEngine"). Class default objects ("Default__GameEngine") only with MIRAGE_OBJECTS_DEFAULTS.
     * Copies up to `capacity` handles into `out` (may be NULL) and returns how many there are; -1 when no such class is
     * loaded. Like any MirageObject, look them up again rather than keep them across ticks. */
    int32_t(MIRAGE_CALL* objects_of_class)(const char* class_name, uint32_t flags, MirageObject** out, int32_t capacity);

    /* ---- The player and input (step 9) ------------------------------------------------------------------------------
     * In a MIRAGE_EVENT_PLAYER_STATE callback: the game doesn't handle the new move state this tick (the pawn's physics
     * step is skipped for it, so a jump made in the callback takes its place). Only for a change seen in that physics
     * step (the engine starts it over when the move changes within a tick); a change seen at the end of a tick is
     * reported after the game handled it, and skipping it does nothing. Anywhere else: nothing. */
    void(MIRAGE_CALL* event_skip)(const MirageEvent* event);
    int32_t(MIRAGE_CALL* menu_open)(void);                /* The menu is open (it has the mouse and the keyboard) */
    /* A real key press (down 1) or release (down 0) of a virtual-key code, as the keyboard sends it: the game reads it
     * as the player's own. Any thread. A mod releases what it pressed (on_disable). */
    void(MIRAGE_CALL* input_key)(int32_t vk, int32_t down);
    /* Values a mod shares with other mods and the menu's tests, as text by key ("kick_buffer.held"). Any thread.
     * share_get copies up to `capacity` bytes and returns the full length (0, "" when not set). */
    void(MIRAGE_CALL* share_set)(MirageMod* mod, const char* key, const char* value);
    uint32_t(MIRAGE_CALL* share_get)(const char* mod_id, const char* key, char* buffer, uint32_t capacity);

    /* ---- The UI layer (step 9; see MirageUi) ------------------------------------------------------------------------ */
    const MirageUi*(MIRAGE_CALL* ui)(void);
    /* Shows or hides a setting in its module's panel (one that only matters while another is on). Any thread. */
    void(MIRAGE_CALL* setting_set_visible)(MirageSetting* setting, int32_t visible);
    /* More drawing (on_render, like draw_*): text `size` pixels tall (0: the menu's), rounded rectangles, triangles */
    void(MIRAGE_CALL* draw_text_sized)(float x, float y, uint32_t color, float size, const char* text);
    void(MIRAGE_CALL* text_size_sized)(const char* text, float size, float* width, float* height);
    void(MIRAGE_CALL* draw_rect_rounded)(float x1, float y1, float x2, float y2, uint32_t color, float rounding,
                                         float thickness);          /* thickness 0: filled */
    void(MIRAGE_CALL* draw_triangle_filled)(float x1, float y1, float x2, float y2, float x3, float y3, uint32_t color);

    /* ---- The game's input (step 9): what the engine really gets from the keyboard and mouse. The player's own while
     * they play (not while the menu is open: the game doesn't get it then), a TAS macro's while one records or plays.
     * Key names are the engine's, any case: "W", "SpaceBar", "LeftMouseButton", "MouseScrollUp", "one". Any thread.
     * Without the monitor (a build without the TAS engine) input_key_state returns 0: read the keyboard yourself. */
    int32_t(MIRAGE_CALL* input_key_state)(const char* key, MirageKeyState* out);    /* 1: the monitor has it */
    void(MIRAGE_CALL* input_mouse)(float window_seconds, float* x, float* y);       /* Movement in the last window */
    int32_t(MIRAGE_CALL* input_kps)(void);                                          /* Presses in the last second */
    double(MIRAGE_CALL* input_now)(void);                                           /* The monitor's clock (seconds) */
    void(MIRAGE_CALL* input_reset_counts)(void);
    int32_t(MIRAGE_CALL* tas_session)(void);    /* 0: no TAS session; 1 recording; 2 playing back */

    /* ---- Files in the mod's own folder (step 9). `path` is relative to it ("layouts/Movement.json"); "..", drive
     * letters and absolute paths are refused. Any thread. */
    /* Copies up to `capacity` bytes and returns the file's size; -1: no such file */
    int32_t(MIRAGE_CALL* file_read)(MirageMod* mod, const char* path, char* buffer, uint32_t capacity);
    int32_t(MIRAGE_CALL* file_write)(MirageMod* mod, const char* path, const char* data, uint32_t size);   /* 1: written */
    /* The names of the files in a folder (`extension` like ".json", or NULL: all), one per line, sorted; full length */
    uint32_t(MIRAGE_CALL* file_list)(MirageMod* mod, const char* folder, const char* extension, char* buffer, uint32_t capacity);
    uint64_t(MIRAGE_CALL* file_stamp)(MirageMod* mod, const char* path);            /* Last write; 0: no such file */
    void(MIRAGE_CALL* file_open_folder)(MirageMod* mod, const char* folder);        /* In Explorer (made first) */

    /* ---- The generated SDK (sdk/, step 3) in a native mod. The SDK's headers are public: a native mod that links
     * mirage::sdk sets its globals from these once (in mirage_mod_load), then reads game objects directly:
     *     void* names; void* objects; api->sdk_globals(&names, &objects);
     *     Classes::FName::GNames = (decltype(Classes::FName::GNames))names; ... GObjects likewise
     * Memory the SDK reaches is the game's: the game thread only, like every game object. */
    void(MIRAGE_CALL* sdk_globals)(void** gnames, void** gobjects);

    /* ---- The menu (step 9) */
    int32_t(MIRAGE_CALL* module_state)(const char* name);     /* Any module, by name: 1 on, 0 off, -1 no such module */
    uint32_t(MIRAGE_CALL* theme_color)(int32_t which);        /* MIRAGE_THEME_*, packed like the draw colors */

    /* ---- The player's state (step 9): everything plain about the player (position, speed, move, health, timers of
     * their moves, the camera...) as JSON text, put back later: what save states are made of. Game thread.
     * player_state_capture copies up to `capacity` bytes and returns the full length (0: no player, or the layout of
     * the game's values couldn't be worked out). player_state_apply puts one back: 1 done, 0 not (another level,
     * another player class, no player, the player can't be moved now; the log says which). Every apply counts in
     * mirage.shared("mirage", "save_state.loads"). */
    uint32_t(MIRAGE_CALL* player_state_capture)(char* buffer, uint32_t capacity);
    int32_t(MIRAGE_CALL* player_state_apply)(const char* state);
    void(MIRAGE_CALL* player_reset_movement)(void);   /* Back to plain walking: out of a death fall, a slide, stuck input */
    /* Any module, by name (another mod's too), switched on or off as the player would. 0: no such module. Any thread. */
    int32_t(MIRAGE_CALL* module_set_state)(const char* name, int32_t on);

    /* ---- 3D drawing in the world and the camera (step 9; see MirageWorldMesh). ---------------------------------------
     * world_draw_active: on, the renderer draws the layers (and follows the camera); off, nothing. The mod's unload
     * switches it off if it was the one that switched it on. */
    void(MIRAGE_CALL* world_draw_active)(MirageMod* mod, int32_t on);
    void(MIRAGE_CALL* world_draw_set)(int32_t layer, const MirageWorldMesh* mesh);     /* NULL clears the layer */
    void(MIRAGE_CALL* world_draw_style)(const MirageWorldStyle* style);
    void(MIRAGE_CALL* world_draw_stats)(MirageWorldStats* out);
    /* A world position on screen (pixels) with the last frame's view; 0: behind the camera or no frame yet */
    int32_t(MIRAGE_CALL* world_to_screen)(float x, float y, float z, float* sx, float* sy);
    /* The player's view as the game has it this tick; 0: no camera yet. Any thread. */
    int32_t(MIRAGE_CALL* camera_get)(MirageCamera* out);

    /* ---- The menu's ImGui for a native mod built against the same ImGui (step 9) -----------------------------------
     * For a mod whose UI is more than MirageUi has (a timeline, a file browser): the menu's ImGui context, when the mod
     * was built with the same ImGui version and the same struct sizes (else NULL, with the reason in the log). The mod
     * calls ImGui::SetCurrentContext(ctx) and ImGui::SetAllocatorFunctions(alloc, free, user) in each of its render
     * callbacks (loader/include/mirage/imgui.hpp does it). MirageUi is the stable way: this one ties the mod to an ImGui version. */
    void*(MIRAGE_CALL* imgui_context)(const char* version, uint32_t io_size, uint32_t style_size, uint32_t vertex_size,
                                       void** alloc_fn, void** free_fn, void** user);
    /* A setting's own control, drawn where the panel is (on_panel; a setting set_visible 0 is only drawn this way) */
    void(MIRAGE_CALL* setting_draw)(MirageSetting* setting, float width);
    /* A choice (a combo box): `items` like MirageUi::combo's ("A\0B\0"), `index` the default */
    MirageSetting*(MIRAGE_CALL* setting_choice)(MirageModule* module, const char* name, const char* items, int32_t index,
                                                 const char* tooltip);
    /* Keys the mod is using right now (a TAS session's controls): the menu's own hotkeys don't fire on them. Replaces
     * the mod's previous set; count 0 clears it. Any thread. */
    void(MIRAGE_CALL* reserved_keys)(MirageMod* mod, const int32_t* vks, int32_t count);

    /* ---- The TAS engine (step 9): the runtime's (loader/src/tas), for its UI. Options and status are JSON; the replay is in
     * the .merp format both ways. Any thread (commands run on the game thread). */
    int32_t(MIRAGE_CALL* tas_available)(void);                                   /* The engine's hooks were found */
    uint32_t(MIRAGE_CALL* tas_status)(char* json, uint32_t capacity);            /* Full length */
    void(MIRAGE_CALL* tas_set_options)(const char* json);
    int32_t(MIRAGE_CALL* tas_command)(int32_t command, int64_t arg);             /* MIRAGE_TAS_* */
    void(MIRAGE_CALL* tas_record)(int32_t start, const char* command, const char* map, const char* checkpoint);
    uint64_t(MIRAGE_CALL* tas_replay_revision)(void);                            /* Changes whenever the replay does */
    uint32_t(MIRAGE_CALL* tas_replay_get)(char* data, uint32_t capacity);        /* Its size; copied only when it fits */
    int32_t(MIRAGE_CALL* tas_replay_set)(const char* data, uint32_t size);       /* 1: it replaced the replay */
    int32_t(MIRAGE_CALL* tas_file)(int32_t save, const char* path, char* error, uint32_t capacity);  /* 1: done */
    uint32_t(MIRAGE_CALL* tas_folder)(int32_t autosaves, char* path, uint32_t capacity);   /* replays\ or its autosaves */
    uint32_t(MIRAGE_CALL* tas_preflight)(char* json, uint32_t capacity);         /* What may desync a playback */

    /* Every module in the menu (every mod's and the runtime's own), as JSON: [{"name", "tab", "enabled", "action"}, ...]
     * in the menu's order. Copies up to `capacity` bytes, returns the full length. Any thread. */
    uint32_t(MIRAGE_CALL* module_list)(char* json, uint32_t capacity);

    /* ---- Memory (the runtime's memory manager) ---------------------------------------------------------------------
     * The process's memory, the pressure level and the mod's own Lua memory. 1: filled. Any thread. To be told when
     * memory gets short, subscribe to MIRAGE_EVENT_MEMORY_PRESSURE. */
    int32_t(MIRAGE_CALL* memory_stats)(MirageMod* mod, MirageMemoryStats* out);

    /* ---- Script injection (step 11): the mod's code called from inside a script function's bytecode, at a point:
     *   "head"                  before its first statement
     *   "return"                before every return
     *   "before:<Function>[#n]" before each statement that calls <Function> (only the n-th one with #n)
     *   "after:<Function>[#n]"  after it
     *   "token:<i>"             before the statement holding token i (script_dump's indices)
     * The callback gets a MirageCall: call_get / call_set read and write the function's parameters AND its locals by
     * name; call_skip returns from the function there, with what "ReturnValue" holds (ignored inside a ForEach).
     * Callbacks at one place run by priority, higher first. Game thread. NULL when the point matches nothing or the
     * function isn't loaded (the log says why). hook_remove removes it; so does the mod's unload. */
    MirageHook*(MIRAGE_CALL* inject_function)(MirageMod* mod, const char* function, const char* point, int32_t priority,
                                              MirageHookFn fn, void* user);

    /* ---- Mod natives (step 11): a mod function the game's bytecode calls like engine code. `signature` is
     * "float(float, int)": argument types int, float, bool, byte, object, name (arrives as text); return int, float,
     * bool, byte, object or void. Returns the native index to put in a script patch's NativeFunction token (> 0), 0 when
     * it can't be registered (the log says why). The same mod and name again (a hot reload) gets the same index. After
     * the mod's unload its natives return zero. Game thread for the calls. */
    int32_t(MIRAGE_CALL* native_register)(MirageMod* mod, const char* name, const char* signature, MirageNativeFn fn, void* user);
    int32_t(MIRAGE_CALL* native_arg)(MirageNativeCall* call, int32_t index, MirageValue* out);    /* 0: no such argument */
    void(MIRAGE_CALL* native_return)(MirageNativeCall* call, const MirageValue* value);
    MirageObject*(MIRAGE_CALL* native_self)(MirageNativeCall* call);    /* The object the calling script runs on */

    /* ---- Classes from UnrealScript (step 12): `path` (relative to the mod's folder, or absolute) is a `.uc` file
     * holding one class, named like the file ("MirageBouncePad.uc": `class MirageBouncePad extends Trigger;`, its
     * variables, functions and events, defaultproperties). It is compiled into a script package and the engine loads
     * it: the class (a UClass) spawns and reflects like a cooked one. NULL when it doesn't compile or load: `error`
     * gets why (up to `capacity` bytes; may be NULL). The same source again gives the same class; an edited one (a hot
     * reload) gives a new class of the same name. Game thread. */
    MirageObject*(MIRAGE_CALL* class_load)(MirageMod* mod, const char* path, char* error, uint32_t capacity);
    /* A class described instead of written, as JSON: {"name": "MyPad", "extends": "Trigger", "placeable": true,
     * "vars": ["float Strength", "var() int Count"], "functions": ["Touch", "function int Count()"],
     * "defaults": ["Strength=1500.0"], "extra": "<more UnrealScript>"}. A function given by name overrides the parent's
     * (its declaration, an empty body); one given as a declaration is new (an empty body too). Their code is the mod's:
     * inject_function(<the class's path>.<function>, "head", ...) reads the parameters and self, sets ReturnValue and
     * returns early. The runtime writes the .uc to mirage\classes\generated\<mod>\ and loads it as class_load does.
     * Game thread. */
    MirageObject*(MIRAGE_CALL* class_define)(MirageMod* mod, const char* spec_json, char* error, uint32_t capacity);
    /* "Package.Outer.Name" ("MirageBouncePad_1a2b3c4d.MirageBouncePad"): copies up to capacity, returns the full length */
    uint32_t(MIRAGE_CALL* object_path)(MirageObject* object, char* buffer, uint32_t capacity);
    /* Keeps an object from the garbage collector (keep 1) or lets it go (0); the mod's unload lets go of all it kept.
     * A mod's classes go with it: unloading destroys their actors and they can't be spawned until loaded again.
     * Game thread. */
    int32_t(MIRAGE_CALL* object_keep)(MirageMod* mod, MirageObject* object, int32_t keep);

    /* ---- Level additions (step 13): a mod's levels/<map>.toml places actors into a level (spawned on level load and
     * again, fresh, at every checkpoint restart; removed with the mod). The actor named `name` there in the current
     * level, of the mod `mod_id` (NULL or "": the calling mod's own). NULL: none (not spawned, another level). Game thread. */
    MirageObject*(MIRAGE_CALL* layer_actor)(MirageMod* mod, const char* mod_id, const char* name);

    /* ---- World access (step 14; see MirageHandle, MirageActorQuery, MIRAGE_EVENT_ACTOR_*). Game thread. */
    /* The handle of a live object: 1, or 0 (no object, or it is gone). Set out->size first. */
    int32_t(MIRAGE_CALL* object_handle)(MirageObject* object, MirageHandle* out);
    /* The object a handle names, while it is still that object; NULL once it is gone (or another took its place) */
    MirageObject*(MIRAGE_CALL* handle_object)(const MirageHandle* handle);
    /* The actors in play that match, up to `capacity` of them into `out` (may be NULL to count); returns how many match */
    int32_t(MIRAGE_CALL* actors_query)(const MirageActorQuery* query, MirageObject** out, int32_t capacity);

    /* ---- Reversible changes (step 15). Game thread. Writes with object_set between change_begin and change_end are a
     * transaction: the value each property had before its first write is kept, and put back by change_revert, and by
     * the runtime when the mod unloads, reloads or crashes (newest transaction first; an object gone since is skipped).
     * Writes outside a transaction aren't recorded (gameplay writes, such as moving the player, stay as they are). */
    /* Opens one, named for the mod manager's list: its id (> 0), or 0 (one is open already) */
    int32_t(MIRAGE_CALL* change_begin)(MirageMod* mod, const char* name);
    void(MIRAGE_CALL* change_end)(MirageMod* mod);
    /* Puts back transaction `id` (-1: every one of the mod's not reverted yet): how many values were put back */
    int32_t(MIRAGE_CALL* change_revert)(MirageMod* mod, int32_t id);
    /* The mod's transactions as JSON: [{"id", "name", "values": ["Object.Path", ...], "reverted"}]; its full length */
    uint32_t(MIRAGE_CALL* change_list)(MirageMod* mod, char* buffer, uint32_t capacity);

    /* ---- Engine symbols and hooks (the plan's next ten steps, step 2). The game's functions and globals by name, the
     * runtime's table of them (its symbols.toml, found by pattern at start, and what its own code works out):
     * "ProcessEvent", "Tick", "StaticLoadObject", "GMalloc", ... Any thread. */
    /* The address (a function, or a global's variable); NULL if the name isn't known or wasn't found on this game */
    void*(MIRAGE_CALL* symbol_find)(const char* name);
    /* detour_create on a symbol: NULL (and the reason in the log) if it isn't known. Every detour (detour_create's too)
     * runs behind a guard: when it faults in the mod's own code, the call goes on in its *original as if it weren't
     * there, and the mod is stopped and named like a crash in any of its callbacks (its hooks and detours removed). */
    MirageDetour*(MIRAGE_CALL* detour_symbol)(MirageMod* mod, const char* symbol, void* detour, int32_t priority, void** original);
    /* A hook at an instruction (not only a function's start): `callback` runs there on the thread that runs that code,
     * with the registers. A fault in it skips it from then on and stops the mod. NULL if the place can't be hooked
     * (the reason in the log). Removed with mid_hook_remove, or the mod's unload. */
    MirageMidHook*(MIRAGE_CALL* mid_hook_create)(MirageMod* mod, void* at, MirageMidHookFn callback, void* user);
    void(MIRAGE_CALL* mid_hook_remove)(MirageMidHook* hook);

    /* ---- Mod tests (the next ten steps' step 3: `mirage mod test`). A test the mod carries, run by the self-test's
     * "Mod tests" step on the game thread with a level loaded and the mod on: it checks what the mod does in the game.
     * A fault in it fails it and stops the mod, like any crash. Removed with the mod's unload. 1, or 0 (no name or
     * function). */
    int32_t(MIRAGE_CALL* test_register)(MirageMod* mod, const char* name, MirageTestFn fn, void* user);

    /* ---- The player and movement (step 4 of the next ten steps). Tuning a move is data: a content mod's
     * content/*.toml sets the move class's defaults ("TdGame.Default__TdMove_Jump", BaseJumpZ = 945.0) and, with
     * instances = true, the move objects the player has now; put back when the mod goes off (docs/movement-survey.md
     * lists the 262 tuning values). Game thread. */
    /* What the player is doing now: 1, or 0 (no player). Set out->size first. */
    int32_t(MIRAGE_CALL* movement_get)(MirageMovement* out);

    /* ---- Kismet (step 5 of the next ten steps): the loaded levels' sequences as the engine holds them, as JSON:
     * [{"path", "name", "level", "parent", "enabled", "ops": [{"path", "name", "class", "kind" (event, action, condition,
     * variable, sequence), "title", "comment", "active", "activations", "inputs": [...], "outputs": [{"desc", "links":
     * [{"op", "input"}]}], "variables": [{"desc", "linked": [...]}], "originator"}]}]. Objects by path (object_find with
     * the class in front: "Sequence Edge_p.TheWorld:PersistentLevel.Main_Sequence"). `level`: only that level's package
     * ("Edge_p"); NULL or "": every loaded level. Copies up to capacity, returns the full length. Game thread. */
    uint32_t(MIRAGE_CALL* kismet_read)(const char* level, char* buffer, uint32_t capacity);
    /* Kismet edits. Each is recorded in the mod's open transaction (change_begin; one is opened for the edit when none
     * is), so change_revert and the mod's unload put the graph back. `output` / `input`: a link's description
     * ("Touched", "In") or its index ("0"); NULL or "": the first. The two ops must be in the same sequence. 1: done
     * (kismet_link: or linked already), 0: not (the log says why). Game thread. */
    int32_t(MIRAGE_CALL* kismet_link)(MirageMod* mod, MirageObject* from, const char* output, MirageObject* to, const char* input);
    int32_t(MIRAGE_CALL* kismet_unlink)(MirageMod* mod, MirageObject* from, const char* output, MirageObject* to, const char* input);
    /* A new op in `sequence`: `class_name` a SequenceOp class ("SeqAct_Log", "Engine.SeqAct_Toggle", a mod's class from
     * class_define extending SequenceAction, its Activated injected). Its links are the class defaults'. Taken out of the
     * sequence again on revert. NULL when it can't (the log says why). */
    MirageObject*(MIRAGE_CALL* kismet_create)(MirageMod* mod, MirageObject* sequence, const char* class_name);
    /* Fires `event` (a SequenceEvent op) as the engine does when it happens (SequenceEvent.CheckActivate): `output`
     * the output to activate (a description, "Touched", or an index; NULL or "": the first), `instigator` NULL the
     * player's pawn. The event's general conditions apply (enabled, MaxTriggerCount, ReTriggerDelay), not its class's
     * own (a touch event's overlap with its trigger): firing it is the mod saying it happened. 1 when it activated, 0 when the event refused (disabled, fired its
     * MaxTriggerCount, inside its ReTriggerDelay). An event with no Originator (one made with kismet_create) fires with
     * the instigator as its originator. Not recorded: firing is gameplay, not an edit. Game thread. */
    int32_t(MIRAGE_CALL* kismet_fire)(MirageMod* mod, MirageObject* event, const char* output, MirageObject* instigator);
    /* The execution trace: which ops activate, on which tick, how many times (each op's ActivateCount compared tick to
     * tick while any mod has it on; nothing runs while off). kismet_trace_read gives the mod's entries since it last
     * read them as JSON [{"tick", "op", "class", "times"}] (up to 4096 kept), copies up to capacity and returns the full
     * length; the entries are taken only when it all fit. Game thread. */
    void(MIRAGE_CALL* kismet_trace)(MirageMod* mod, int32_t on);
    uint32_t(MIRAGE_CALL* kismet_trace_read)(MirageMod* mod, char* buffer, uint32_t capacity);

    /* The player's last 256 move transitions, oldest first, as JSON [{"tick", "time", "from", "to", "from_name",
     * "to_name", "skipped"}]: EMovement values and their names ("MOVE_Walking"), the engine tick and the level's
     * time (WorldInfo.TimeSeconds); skipped: a mod's PLAYER_STATE callback kept the game from handling it
     * (event_skip). Recorded whether or not a mod listens. Copies up to capacity, returns the full length. Any thread. */
    uint32_t(MIRAGE_CALL* movement_transitions)(char* buffer, uint32_t capacity);

    /* ---- Physics and world queries (step 6 of the next ten steps). Vectors are 3 floats (x, y, z), Unreal units.
     * Bodies through the engine's own functions (SetRBLinearVelocity, AddImpulse, ...). Velocity, impulses, forces,
     * mass and gravity are gameplay: not recorded. A spawned prop and a collision change are recorded in the open
     * transaction (or one of their own): put back on revert and unload. Game thread. */
    /* 1, or 0 (no such actor). Set out->size first. Actors without a body report location, rotation, velocity. */
    int32_t(MIRAGE_CALL* physics_body_get)(MirageObject* actor, MirageBody* out);
    /* `fields`: MIRAGE_BODY_* bits of `in` to apply. 0: the actor has no rigid body (the log says why). */
    int32_t(MIRAGE_CALL* physics_body_set)(MirageMod* mod, MirageObject* actor, const MirageBody* in, uint32_t fields);
    /* An impulse (mass x velocity; `velocity_change` 1: a velocity change, the mass ignored) or a force (applied over the
     * next physics step) at `at` (NULL: the centre of mass). Wakes the body. 0: no rigid body. */
    int32_t(MIRAGE_CALL* physics_impulse)(MirageMod* mod, MirageObject* actor, const float* impulse, const float* at, int32_t velocity_change);
    int32_t(MIRAGE_CALL* physics_force)(MirageMod* mod, MirageObject* actor, const float* force, const float* at);
    /* A physics prop: a KActorSpawnable with the static mesh at `mesh` (any loaded StaticMesh with collision:
     * "PX_LevelEffects2.CardboardBox_01.S_CardboardBox_01"), at `location`, `rotation` 3 ints (NULL: none), simulated and
     * awake, its mass the mesh's times `mass_scale` (0 or 1: the mesh's own). Mass is given here only: the engine reads
     * it from the mesh when it makes the body and never makes it again. The engine caps the mesh's MassScale times this
     * at 100 (a mesh of 50: 2x at most); the scale is capped to match (a warning, and physics_body_get reads what the body
     * got). Destroyed on revert and unload. NULL when it can't (the log says why). */
    MirageObject*(MIRAGE_CALL* physics_spawn)(MirageMod* mod, const char* mesh, const float* location, const int32_t* rotation,
                                              float mass_scale);
    /* MIRAGE_COLLIDE_ACTORS | MIRAGE_BLOCK_ACTORS | MIRAGE_BLOCK_RIGID_BODY as the actor has them; -1: no such actor */
    int32_t(MIRAGE_CALL* physics_collision_get)(MirageObject* actor);
    int32_t(MIRAGE_CALL* physics_collision_set)(MirageMod* mod, MirageObject* actor, uint32_t flags);
    /* A line trace from `start` to `end`, or a box swept along it (`extent`: half sizes; NULL: a line), through the
     * engine's own line check (UWorld::SingleLineCheck). `flags`: MIRAGE_TRACE_ACTORS. `ignore`: an actor it passes
     * through (NULL: none). 1: hit, 0: nothing, -1: not done (the engine's line check wasn't found, or the mod went over
     * its 4,000 traces this tick: the log says which). Set out->size first. */
    int32_t(MIRAGE_CALL* world_trace)(MirageMod* mod, const float* start, const float* end, const float* extent, uint32_t flags,
                                      MirageObject* ignore, MirageHit* out);
    /* Actors in play whose collision bounds touch the sphere (bounds, not shapes), of `class_name` or a subclass (NULL
     * or "": any), as of this tick (an actor spawned now is found from the next). Fills up to capacity, returns how many
     * there are. */
    int32_t(MIRAGE_CALL* world_overlap)(const float* center, float radius, const char* class_name, MirageObject** out, int32_t capacity);
    /* A joint between two bodies (`b` NULL: `a` held to the world) at `location`, `rotation` 3 ints (NULL: none; a
     * hinge turns about its X axis), MIRAGE_JOINT_BALL or _HINGE, breaking under `break_threshold` (0: never): the
     * engine's RB_ConstraintActorSpawnable and InitConstraint. Removed on revert and unload. NULL when it can't (the log
     * says why). */
    MirageObject*(MIRAGE_CALL* physics_joint)(MirageMod* mod, MirageObject* a, MirageObject* b, const float* location,
                                              const int32_t* rotation, int32_t kind, float break_threshold);

    /* ---- Triggers (step 7 of the next ten steps). The engine's own Trigger actor, sized as asked: the engine finds what
     * touches it (its Touching list) and the runtime reports the changes each tick (the engine doesn't send its Touch
     * event to a Trigger spawned at runtime). `fn` runs on the game thread for each actor that passes the filters.
     * Removed (and the callbacks stopped) on revert and unload. NULL when it can't (the log says why: a box or sphere
     * shape is refused). */
    MirageObject*(MIRAGE_CALL* trigger_create)(MirageMod* mod, const MirageTriggerDesc* desc, MirageTriggerFn fn, void* user);
    /* Actors inside the trigger now; -1: not a trigger of a mod */
    int32_t(MIRAGE_CALL* trigger_count)(MirageObject* trigger);

    /* ---- Pieces (step 7). A swing pole or zipline: the game's own volume class (without a brush), its spline filled
     * from the two ends, given to the player as the volume the game's move uses when they come within reach. Removed
     * on revert and unload. NULL when it can't (the log says why). Level layers place them too ([[piece]]). */
    MirageObject*(MIRAGE_CALL* piece_create)(MirageMod* mod, const MiragePieceDesc* desc);

    /* ---- Movers (step 7). A moving platform, lift or door: the game's spawnable static-mesh actor moved like an
     * InterpActor (an encroacher: it pushes what it moves into, and carries a pawn standing on it), by the runtime each
     * tick at a constant speed toward where it was sent. Removed on revert and unload. NULL when it can't (the log says
     * why). */
    MirageObject*(MIRAGE_CALL* mover_create)(MirageMod* mod, const MirageMoverDesc* desc);
    /* Sent toward `location`, arriving after `seconds` (0: at once; world time). 1, or 0 when it isn't a mover. */
    int32_t(MIRAGE_CALL* mover_move)(MirageObject* mover, const float* location, float seconds);
    /* 1 moving, 0 still, -1 not a mover */
    int32_t(MIRAGE_CALL* mover_moving)(MirageObject* mover);

    /* ---- Moves (step 8). A mod's own move: a slot of the player's move table no player move uses (its EMovement
     * number: what movement_get and MIRAGE_EVENT_PLAYER_STATE report while the player is in it), holding a move object
     * of the class it behaves as, in the player's pawn and again in every new one. The game moves the player into and
     * out of it like any of its moves. Removed with move_remove, the mod's revert or unload: the slot as it was, a
     * player in it put in the game's falling or walking move. Game thread. */
    /* Its EMovement number, or 0 when it can't (the log says why) */
    int32_t(MIRAGE_CALL* move_register)(MirageMod* mod, const MirageMoveDesc* desc);
    /* Puts the player into it now (the game's SetMove; the START callback runs before this returns): 1, or 0 (the log
     * says why) */
    int32_t(MIRAGE_CALL* move_start)(MirageMod* mod, int32_t move);
    void(MIRAGE_CALL* move_remove)(MirageMod* mod, int32_t move);

    /* ---- Animation (step 9). The game's own playback on a TdPawn (PlayCustomAnim, StopCustomAnim,
     * GetCustomAnimation): a sequence by name, from the AnimSets the pawn's meshes have. Game thread. */
    /* Plays `sequence` on `slot` (MIRAGE_ANIM_*), `rate` 0 meaning 1, blending in and out over those seconds, with
     * MIRAGE_ANIM_LOOP / _ROOT_MOTION: 1, or 0 (not a TdPawn, or no sequence of that name: the log says why) */
    int32_t(MIRAGE_CALL* anim_play)(MirageObject* pawn, int32_t slot, const char* sequence, float rate, float blend_in,
                                    float blend_out, uint32_t flags);
    int32_t(MIRAGE_CALL* anim_stop)(MirageObject* pawn, int32_t slot, float blend_out);
    /* What `slot` plays now: 1, or 0 (no such slot). Set out->size first. */
    int32_t(MIRAGE_CALL* anim_state)(MirageObject* pawn, int32_t slot, MirageAnimState* out);
    /* The AnimSets of the actor's skeletal meshes as JSON: [{"mesh": "Mesh1p", "sets": [{"slot", "name", "path",
     * "sequences": [{"name", "length", "frames", "rate", "notifies": [{"time", "notify", "comment"}]}]}]}]. Copies up to
     * capacity, returns the full length. */
    uint32_t(MIRAGE_CALL* anim_sets)(MirageObject* actor, char* buffer, uint32_t capacity);

    /* ---- Actors (step 28) */
    /* An actor of class `cls` at `location`, `rotation` 3 ints (NULL: none): a .uc file of the mod ("classes/X.uc",
     * compiled first: seconds the first time), another loaded mod's ("mirage-ai:classes/MirageBot.uc", built as that
     * mod's), or a class path ("Engine.Trigger"). Destroyed on revert and unload (a checkpoint restart doesn't).
     * Properties are set on the object after, before its first tick. NULL when it can't (the log says why). Game thread. */
    MirageObject*(MIRAGE_CALL* actor_spawn)(MirageMod* mod, const char* cls, const float* location, const int32_t* rotation);

    /* ---- Sound (step 30) */
    /* Plays a WAV file of the mod's folder ("sounds/x.wav": PCM, 8 or 16 bit, mono or stereo) on the audio device,
     * mixed with the game's sound. `volume` 0 to 1; flags: MIRAGE_SOUND_LOOP plays it until sound_stop. A handle (above
     * 0), or 0 when it can't (the log says why). Stopped when the mod unloads. Any thread. */
    int32_t(MIRAGE_CALL* sound_play)(MirageMod* mod, const char* path, float volume, uint32_t flags);
    /* Stops a sound of the mod's (nothing if it has ended) */
    void(MIRAGE_CALL* sound_stop)(MirageMod* mod, int32_t handle);
    /* 1 while it plays, else 0 */
    int32_t(MIRAGE_CALL* sound_playing)(MirageMod* mod, int32_t handle);

    /* ---- Post-processing (step 31) */
    /* A full-screen effect from an HLSL pixel shader of the mod's folder ("shaders/x.hlsl": ps_3_0, entry point
     * `main(float2 uv : TEXCOORD0) : COLOR0`). Its inputs: s0 the game's frame so far, c0 (seconds, width, height,
     * width / height), c1 to c15 the mod's (postfx_set). Drawn each frame while enabled, after the game's frame (its HUD
     * too) and before the menu, in the order made. Compiled when first drawn: postfx_error says what went wrong. A
     * handle (above 0), or 0 when the file can't be read. Removed when the mod unloads. Any thread. */
    int32_t(MIRAGE_CALL* postfx_create)(MirageMod* mod, const char* path);
    /* c`index` (1 to 15) of the effect: 4 floats. 0 for another mod's effect or an index out of range. */
    int32_t(MIRAGE_CALL* postfx_set)(MirageMod* mod, int32_t handle, int32_t index, const float* value);
    /* Drawn (1) or not (0) */
    int32_t(MIRAGE_CALL* postfx_enable)(MirageMod* mod, int32_t handle, int32_t on);
    /* The compile error ("" none, or not drawn yet). Copies up to capacity, returns the full length. */
    uint32_t(MIRAGE_CALL* postfx_error)(MirageMod* mod, int32_t handle, char* buffer, uint32_t capacity);

    /* ---- The game's options menu (step 31) */
    /* A slider on the "Mod settings" page of the game's own pause menu (Pause > Options > Mod settings), drawn by the
     * game's UI. `value` (clamped to [min, max]) is where it starts and what the page's Defaults puts back; `step` is a
     * nudge of its arrows (0: a tenth of the range). An id (above 0). The page holds the first three sliders of all
     * mods. Removed when the mod unloads. Any thread. */
    int32_t(MIRAGE_CALL* menu_slider)(MirageMod* mod, const char* label, float min, float max, float step, float value);
    /* Its value now (the page's while it is open; Cancel puts it back): 1, or 0 for another mod's id or one that's gone */
    int32_t(MIRAGE_CALL* menu_slider_value)(MirageMod* mod, int32_t id, float* value);

    /* ---- The mod's own 3D lines (step 31) */
    /* Lines in the world (a line list: 2 vertices each) that are this mod's: drawn together with every other mod's and
     * the moving layer (world_draw_set's MIRAGE_WORLD_MOVING), so mods don't replace each other's. The next call replaces
     * them; NULL or 0 removes them. The 3D drawing is on while any mod has lines. Gone when the mod unloads. Any thread. */
    void(MIRAGE_CALL* world_draw_lines)(MirageMod* mod, const MirageWorldVertex* lines, uint32_t count);

    /* ---- The mod's models as meshes (step 31) */
    /* A model file of the mod ("models/x.glb", converted with `mirage model --convert`) as a game StaticMesh, for an
     * actor's mesh (SetStaticMesh). Built the first time in the background: NULL with *pending = 1 until it is ready (ask
     * again on a later tick), NULL with *pending = 0 when it can't be (the log says why, once). Game thread. */
    MirageObject*(MIRAGE_CALL* model_mesh)(MirageMod* mod, const char* file, int32_t* pending);

    /* The engine class by short name: PortalTeleporter, PortalMarker, PortalVolume, SceneCapturePortalActor,
     * SceneCapturePortalComponent, SceneCaptureReflectActor, SceneCaptureReflectComponent, SceneCaptureActor,
     * or SceneCaptureComponent. Returns NULL if the name is unknown or the class is unavailable. Game thread. */
    MirageObject*(MIRAGE_CALL* portal_class)(const char* name);

    /* ---- Materials (step 51) */
    /* A new MaterialInstanceConstant of `parent` (a Material or a material instance), the mod's own: kept from the
     * garbage collector until the mod unloads (object_keep). Its parameters are set with its own functions through
     * call_begin: SetScalarParameterValue, SetVectorParameterValue, SetTextureParameterValue. A flat colour of the
     * mod's choosing: parent EngineMaterials.LevelColorationUnlitMaterial, its vector parameter "Color" (unlit: drawn
     * as set). NULL if `parent` isn't a material (the log says why). Game thread. */
    MirageObject*(MIRAGE_CALL* material_instance)(MirageMod* mod, MirageObject* parent);
    /* `material` on element `element` of a MeshComponent (NULL: the mesh's own material again). Recorded like an
     * object_set: in the open transaction, else in one of its own, so change_revert and the mod's unload put back the
     * material it replaced. 1, or 0 when it isn't a mesh component, the element doesn't exist or `material` isn't a
     * material (the log says why). Game thread. */
    int32_t(MIRAGE_CALL* material_assign)(MirageMod* mod, MirageObject* component, int32_t element,
                                          MirageObject* material);
    /* An image file of the mod ("textures/x.png": PNG, JPEG, TGA, BMP or DDS) as a game Texture2D, for a material
     * instance's texture parameter. Built the first time in the background: NULL with *pending = 1 until it is ready
     * (ask again on a later tick), NULL with *pending = 0 when it can't be (the log says why, once). A changed file is
     * built again. Game thread. */
    MirageObject*(MIRAGE_CALL* texture_file)(MirageMod* mod, const char* file, int32_t* pending);
    /* A render target of the mod's (TextureRenderTarget2D, A8R8G8B8), `width` x `height` (each 1 to 2048), filled with
     * `clear` (R, G, B, A from 0 to 1; NULL: opaque black) until something draws into it: a SceneCapture2DComponent
     * (SetCaptureParameters) shows a camera's view on it, and a material instance's texture parameter puts it on a mesh.
     * The mod's until it unloads (object_keep 0 lets it go sooner). A mod's render targets together are at most 32 MiB
     * (two 2048x2048): NULL past that, the log says why. Game thread. */
    MirageObject*(MIRAGE_CALL* render_target)(MirageMod* mod, int32_t width, int32_t height, const float* clear);
    /* A camera at `location` looking along `rotation` (pitch, yaw, roll; NULL: none) with a horizontal field of view of
     * `fov` degrees (0: 90), drawing the level into `target` (a render_target) every frame. Returns its
     * SceneCapture2DComponent: SetView moves it, SetFrameRate slows it. Recorded like actor_spawn: in the open transaction,
     * else in one of its own, so change_revert and the mod's unload take it away. NULL if it can't be made (the log says
     * why). Game thread. */
    MirageObject*(MIRAGE_CALL* scene_capture)(MirageMod* mod, MirageObject* target, const float* location,
                                              const int32_t* rotation, float fov);
    /* `pixels` (width * height of them, 0xAARRGGBB, rows top first) into `target` (a render_target of that size), shown
     * from the next frame: a texture the mod updates as often as it likes (each call copies the pixels; the newest
     * before a frame wins). 1, or 0 when it isn't a render target or the size isn't its (the log says why). Game thread. */
    int32_t(MIRAGE_CALL* texture_pixels)(MirageMod* mod, MirageObject* target, const uint32_t* pixels, int32_t width,
                                         int32_t height);
    /* A new Material from a node graph, its shaders compiled by the game. `graph` is TOML: [nodes.<name>] tables, each `class = "MaterialExpression..."` and the node's
     * properties; a [material] table of the Material's own properties. A string naming a node, given to an input
     * (EmissiveColor, or a node's A, B, Input, Coordinate...), links it:
     *   [nodes.tint]  class = "MaterialExpressionConstant3Vector"  R = 1.0
     *   [material]    EmissiveColor = "tint"   LightingModel = 2
     * The mod's own until it unloads; put it on meshes with material_assign. NULL when the graph is wrong or doesn't
     * compile (the log says why). Compiling takes about 50 ms the first time; the same graph again (this session or a
     * later one) reuses the shaders the game cached. Game thread. */
    MirageObject*(MIRAGE_CALL* material_new)(MirageMod* mod, const char* graph);
} MirageApi;

#define MIRAGE_SOUND_LOOP 0x1u

/* The runtime has `field` (a mod built against a newer header, running on an older runtime) */
#define MIRAGE_API_HAS(api, field) \
    ((api)->size >= offsetof(MirageApi, field) + sizeof((api)->field) && (api)->field != NULL)

/* What a native mod exports */
typedef uint32_t(MIRAGE_CALL* MirageModAbiFn)(void);
typedef int32_t(MIRAGE_CALL* MirageModLoadFn)(const MirageApi* api, MirageMod* mod);
typedef void(MIRAGE_CALL* MirageModUnloadFn)(void);

#ifdef __cplusplus
}
#endif

#endif /* MIRAGE_API_H */
