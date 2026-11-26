#pragma once
// The levels' Kismet, read (step 5 of the next ten steps; the plan's step 18). Everything Kismet is is UObjects already in
// the engine: a level's sequences (USequence, nested ones inside), their objects (SequenceObjects: events, actions,
// conditions, variables), each op's input, output and variable links, and its runtime state. This reads them as they
// are in memory. The edit primitives below change them; the mod API (kismet_link, kismet_unlink, kismet_create) records
// each edit's undo in the change log, so a mod's edits go when it unloads.
//
// Objects are named by their path ("Edge_p.TheWorld:PersistentLevel.Main_Sequence.SeqEvent_Touch_3"), the same name
// object_find takes. Game thread.

#include <string>
#include <vector>

namespace Classes
{
    class UClass;
    class USequence;
    class USequenceObject;
    class USequenceOp;
}

namespace mirage::kismet
{
    struct Link
    {
        std::string op;     // The op it leads to (path)
        int input = 0;      // Which of that op's inputs
    };

    struct Output
    {
        std::string desc;       // "Out", "Touched", "Finished"
        std::vector<Link> links;
    };

    struct VariableLink
    {
        std::string desc;                   // "Instigator", "Target"
        std::vector<std::string> variables; // Paths of the SeqVar objects linked
    };

    struct Op
    {
        std::string path, name, cls;    // name: the object's name; cls: its class ("SeqEvent_Touch")
        std::string title, comment;     // ObjName (the editor's title) and ObjComment, when cooking kept them
        int x = 0, y = 0;               // ObjPosX / ObjPosY: where the editor drew it
        enum class Kind { Event, Action, Condition, Variable, Sequence, Other } kind = Kind::Other;

        bool active = false;
        int activations = 0;                // ActivateCount
        std::vector<std::string> inputs;    // Input links' descriptions
        std::vector<Output> outputs;
        std::vector<VariableLink> variables;
        std::string originator;             // An event's Originator (the actor that fires it), path
    };

    struct Sequence
    {
        std::string path, name;
        std::string level;                  // The package of the level it belongs to ("Edge_p", a streamed sublevel's)
        std::string parent;                 // The sequence it is nested in ("" for a level's root sequence)
        bool enabled = true;
        std::vector<Op> ops;                // Every object in SequenceObjects (variables too: Kind::Variable)
    };

    // Every sequence of the loaded levels, root ones first. Game thread.
    std::vector<Sequence> Read();

    // The loaded levels' sequences as objects, unordered (cheap: no op is read). Game thread.
    std::vector<Classes::USequence *> Sequences();

    // One sequence; `withOps` false: only its names and place. Game thread.
    Sequence ReadSequence(Classes::USequence* sequence, bool withOps = true);

    // The same as JSON: [{"path", "name", "level", "parent", "enabled", "ops": [{"path", "name", "class", "kind", "title",
    // "comment", "active", "activations", "x", "y", "inputs": [...], "outputs": [{"desc", "links": [{"op", "input"}]}],
    // "variables": [{"desc", "linked": [...]}], "originator"}]}]
    std::string ToJson(const std::vector<Sequence>& sequences);

    const char * KindName(Op::Kind kind);

    // Every sequence object of the loaded levels (sequences too), unordered. Game thread.
    std::vector<Classes::USequenceObject *> LevelObjects();

    // The package of the level an object is in ("Edge_p")
    std::string LevelOf(const Classes::USequenceObject* o);

    // The level package's own Kismet, read from its file (UnrealLib; any thread, seconds: it reads the script packages'
    // reflection too): every SequenceObject export as an Op with path, name, class and output links (inputs, variables
    // and runtime state left empty), in export order. Empty and `error` when the package can't be read.
    std::vector<Op> ReadPackage(const std::string& level, std::string* error);

    // ---- Editing (game thread; the callers check the objects are alive) ----------------------------------------------
    // An output's (input's) index from its description ("Touched") or a decimal index ("0"); NULL or "": 0. -1: none such
    int OutputIndex(Classes::USequenceOp* op, const char* which);

    int InputIndex(Classes::USequenceOp* op, const char* which);

    enum class LinkResult { Added, Exists, Failed };

    // from.OutputLinks[output] -> to.InputLinks[input], both ops in the same sequence. `at`: where in the output's list
    // (-1: the end). Engine arrays grow through GMalloc.
    LinkResult AddLink(Classes::USequenceOp* from, int output, Classes::USequenceOp* to, int input, int at,
                       std::string* error);

    // Removes that link; returns where it was in the output's list, -1 if it wasn't there
    int RemoveLink(Classes::USequenceOp* from, int output, Classes::USequenceOp* to, int input);

    // A variable slot's index from its description ("Target") or a decimal index, as OutputIndex
    int VariableIndex(Classes::USequenceOp* op, const char* which);

    // op.VariableLinks[slot] -> `variable` (a SequenceVariable of the op's sequence, of the slot's ExpectedType when it
    // has one; a slot full at MaxVars refuses). `at`: where in the slot's list (-1: the end).
    LinkResult AddVariableLink(Classes::USequenceOp* op, int slot, Classes::USequenceObject* variable, int at,
                               std::string* error);

    // Removes that variable link; returns where it was in the slot's list, -1 if it wasn't there
    int RemoveVariableLink(Classes::USequenceOp* op, int slot, Classes::USequenceObject* variable);

    // A new sequence object of `cls` (any SequenceObject class that isn't abstract: ops and variables) in `sequence`,
    // as Construct makes ops
    Classes::USequenceObject* ConstructObject(Classes::USequence* sequence, Classes::UClass* cls, std::string* error);

    // A new op of `cls` (a SequenceOp class, not abstract) in `sequence`: constructed by the engine
    // (StaticConstructObject: its links come from the class defaults), its ParentSequence set, added to SequenceObjects
    Classes::USequenceOp* Construct(Classes::USequence* sequence, Classes::UClass* cls, std::string* error);

    // What TakeOut removed, to put back as it was (an op that was running is not running again)
    struct Removed
    {
        Classes::USequence* sequence = nullptr;
        Classes::USequenceObject* object = nullptr;
        int index = -1;         // Its place in SequenceObjects
        struct In
        {
            Classes::USequenceOp* from;
            int output, input, at;
        };
        std::vector<In> links;      // Output links that led to it, in the order they go back
        struct Var
        {
            Classes::USequenceOp* op;
            int slot, at;
        };
        std::vector<Var> variables;     // Variable links to it (it was a variable), the same way
        bool wasEnabled = false;        // An event's bEnabled
    };

    // Takes `object` out of `sequence`: SequenceObjects, the active and delayed lists, every flow and variable link to
    // it. An event is disabled too: its originator still lists it, and an event with no sequence would crash the
    // engine when it fires. With `out` the removal is recorded and the object kept from the garbage collector (until
    // PutBack, or the next level load starts: ReleaseKept); without it, the GC frees it. False if it wasn't there.
    bool TakeOut(Classes::USequence* sequence, Classes::USequenceObject* object, Removed* out);

    // A TakeOut undone: the object back in its place, its links back where they were (those whose ends are still there)
    void PutBack(const Removed& removed);

    // Every object TakeOut kept let go (a level load is starting: they belong to the old level)
    void ReleaseKept();

    // TakeOut without the record
    bool RemoveOp(Classes::USequence* sequence, Classes::USequenceObject* op);
}
