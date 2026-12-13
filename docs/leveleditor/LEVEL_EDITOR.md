# Claude Code — Implement the MIRAGE In-Game Level Editor

You are a senior C++ game engine developer, tools engineer, and graphics programmer. Your task is to design and implement a comprehensive, production-quality **in-game 3D Level Editor** for MIRAGE, my Mirror's Edge (2008) mod loader.

Repository: https://github.com/connorfrancey/mirage

The editor should bring the functionality and workflow of Unreal Engine's level editor into Mirror's Edge while adopting the clean, minimalistic visual language of Unity's editor.

This is not a conventional mod menu or trainer. It is a complete, extensible, runtime-integrated level editing environment that operates inside the running game.

The ultimate goal is to let users construct environments, manipulate objects, create custom geometry, organize scenes, configure gameplay elements, save custom levels, and immediately playtest their creations without leaving Mirror's Edge.

---

# 1. Initial Requirements — Repository Analysis

Before implementing anything, thoroughly inspect the existing MIRAGE repository.

Understand:

- Existing project architecture and directory structure.
- CMake configuration and dependency management.
- Existing Dear ImGui integration.
- Existing ImGuizmo integration.
- Rendering infrastructure and available rendering hooks.
- Game initialization and shutdown lifecycle.
- Existing game hooks and reverse-engineered SDK interfaces.
- Input handling and keybinding infrastructure.
- Logging and error handling systems.
- Filesystem and asset management infrastructure.
- Existing math, memory, and utility abstractions.

Do not blindly introduce new dependencies or duplicate existing infrastructure.

Use the project's existing conventions wherever possible.

Produce an initial architectural assessment identifying:
1. Existing systems that can be reused.
2. Systems that need extending.
3. Systems that must be implemented.
4. Potential compatibility limitations with Mirror's Edge.
5. Proposed implementation order.

Do not assume that Mirror's Edge exposes functionality that has not been verified in the repository.

Never invent game-engine APIs, memory offsets, function addresses, rendering capabilities, or object manipulation interfaces.

If a native engine capability is unavailable or not yet understood, isolate it behind an interface and implement a mock or MIRAGE-owned alternative.

# 2. Core Architecture

Build the level editor as a self-contained subsystem within MIRAGE.

Use a modular architecture with clearly separated responsibilities.

The editor should consist of these major subsystems:
Each subsystem is followed by a tag (e.g. "[CRITICAL]") that denotes how important the task is.
A subsystem marked with the tag [MINIMAL] can be finished after everything else, provided nothing else depends on it.

- Editor Application
- Editor Core [CRITICAL]
- Editor Scene System
- Scene Graph
- Object and Component System [CRITICAL]
- Scene Viewport
- Viewport Camera
- Gizmo System
- Selection System
- Hierarchy System
- Inspector System
- Asset Browser
- Asset Registry
- Prefab System
- Brush and Geometry System
- Editor Tool System
- Command and Transaction System
- Undo/Redo System [MINIMAL]
- Serialization System
- Editor Rendering System
- Play Mode System
- Game Runtime Integration
- Editor Configuration
- Editor Event System

Each subsystem should have its own public interfaces and implementation files.

Use modern C++ conventions, RAII, smart pointers where appropriate, explicit ownership, strong type safety, and clear separation of concerns.

Prefer composition over inheritance where appropriate.

Avoid excessive abstraction, unnecessary templates, global mutable state, and overly complicated dependency injection.

The editor must be extensible without becoming unnecessarily complex.

# 3. Editor Interface and Visual Design

Build the interface using the existing Dear ImGui integration.

Use an ImGui dockspace architecture with customizable, resizable, movable, and independently hideable panels.

Visual direction:

- Unity-inspired dark theme.
- Professional game-development software appearance.
- Compact typography.
- Subtle borders and separators.
- Consistent spacing.
- Clean iconography.
- Colored transform gizmos.
- Minimal visual clutter.
- Intuitive contextual menus.
- Consistent reusable styling.

The interface should feel like an actual game engine editor rather than a collection of ImGui demo windows.

## Main Layout

Implement these panels:

### A. Main Toolbar
As this should be very simple to write, so do it first. Some of the more complex buttons dont need wiring up just yet, just write the ui.

Include:

- Save.
- Save As.
- Undo.
- Redo.
- Selection tool.
- Move tool.
- Rotate tool.
- Scale tool.
- Transform coordinate mode.
- Pivot mode.
- Grid snapping.
- Angle snapping.
- Surface snapping.
- Play.
- Stop.
- Pause.
- Editor settings.

The Play button should be visually prominent.

### B. Scene View

The central workspace.

Implement:

- 3D scene viewport. [CRITICAL]
- Perspective projection. [CRITICAL]
- Orthographic projection. [LOW]
- Independent free camera. [CRITICAL]
- World grid. [HIGH]
- World axes. [HIGH]
- Object selection. [CRITICAL]
- Object outlines. [LOW]
- Transform gizmos. [HIGH]
- Bounding boxes. [LOW]
- Scene overlays. [MEDIUM]
- Surface snapping. [MEDIUM]
- Grid snapping. [MEDIUM]
- Vertex snapping. [LOW]
- Viewport navigation. [HIGH]
- Camera bookmarks. [LOW]
- Focus selected object. [LOW]
- Frame all objects. [LOW]
- Viewport configuration. [HIGH]

The scene camera must be independent of the actual player camera.

Do not assume the original game supports arbitrary scene cameras. Investigate the available rendering infrastructure and design the viewport around verified capabilities.

### C. Hierarchy Window

Create a Unity-style scene hierarchy.

Features:

- Parent/child relationships.
- Object creation.
- Object deletion.
- Renaming.
- Drag-and-drop reparenting.
- Multi-selection.
- Duplicate.
- Grouping.
- Expand/collapse.
- Search.
- Filtering.
- Visibility toggles.
- Lock toggles.
- Context menus.
- Synchronization with viewport selection.

Example:

World
├── Environment
│   ├── Architecture
│   ├── Buildings
│   └── Props
├── Gameplay
│   ├── PlayerStart
│   ├── Checkpoints
│   └── TriggerVolumes
├── Brushes
└── EditorHelpers

Editor-only objects must never accidentally become playable scene objects.

### D. Inspector Window

Create a component-oriented property inspector.

Support:

- Transform.
- Position.
- Rotation.
- Scale.
- Static mesh references.
- Materials.
- Collision configuration.
- Visibility.
- Object metadata.
- Component properties.
- Custom registered property drawers.

Allow editing numeric values directly.

Support multi-object editing when appropriate.

Changes must integrate with the undo/redo system.

### E. Asset Browser

Build a project-style asset browser.

Support categories:

- Static meshes.
- Materials.
- Textures.
- Brushes.
- Prefabs.
- Gameplay objects.
- MIRAGE mod assets.
- User-imported assets.
- Editor-generated assets.

Features:

- Folder navigation.
- Search.
- Filtering.
- Thumbnails.
- Asset metadata.
- Favorites.
- Recently used assets.
- Drag-and-drop.
- Asset preview.
- Asset references.
- Thumbnail caching.

Implement an extensible asset provider interface so that original Mirror's Edge assets, MIRAGE mod assets, and editor-generated assets can coexist.

### F. Console

Include:

- Logs.
- Warnings.
- Errors.
- Filtering.
- Search.
- Category filtering.
- Timestamp display.
- Copy functionality.
- Clear functionality.

Integrate with MIRAGE's existing logging infrastructure.

# 4. Scene and Object System

Create an editor-owned scene representation independent of native Mirror's Edge object structures.

Implement:

- EditorScene.
- SceneGraph.
- EditorObject.
- ObjectRegistry.
- ComponentRegistry.
- ComponentStorage.
- SceneManager.
- SceneMetadata.
- SceneRevision.

Every editor object must have a persistent UUID.

Objects must support:

- Names.
- Parent relationships.
- Transform.
- Components.
- Visibility.
- Lock state.
- Asset references.
- Metadata.

Implement a component-based architecture.

Initial components:

- TransformComponent.
- StaticMeshComponent.
- CollisionComponent.
- LightComponent.
- TriggerComponent.
- CameraComponent.
- SpawnPointComponent.
- CheckpointComponent.
- VolumeComponent.
- BrushComponent.
- MetadataComponent.

Components should be registered through a central registry.

Support registering custom components from other MIRAGE systems or compatible mods.

Avoid making every editor object a native game object.

Distinguish between:

1. Native game objects.
2. MIRAGE-owned runtime objects.
3. Editor-only objects.

# 5. Transform Gizmo System

Integrate the existing ImGuizmo dependency.

Implement a complete transform manipulation workflow.

### Translate

Shortcut: W

- X/Y/Z axis manipulation.
- Plane manipulation.
- World-space movement.
- Local-space movement.
- Grid snapping.

### Rotate

Shortcut: E

- Axis rotation.
- Angular snapping.
- Local/world coordinate modes.
- Pivot-based rotation.

### Scale

Shortcut: R

- Uniform scaling.
- Non-uniform scaling.
- Axis constraints.
- Local/world coordinate modes.

Additional requirements:

- Pivot and center modes.
- Multi-object manipulation.
- Numeric transform entry.
- Custom gizmo handles.
- Transform constraints.
- Selection visualization.

Implement the necessary viewport picking and gizmo interaction logic.

Important: Do not commit an undo command every frame while dragging a gizmo.

Capture the initial transform when manipulation begins and commit a single transaction when manipulation ends.

# 6. Independent Free Camera

Implement a dedicated Scene View camera.

Controls:

- RMB + mouse: Look around.
- W/A/S/D: Move.
- Q/E: Vertical movement.
- Shift: Accelerate.
- Ctrl: Precision movement.
- Scroll: Adjust camera speed.
- F: Focus selection.
- Home: Frame all.
- Numpad 1: Front.
- Numpad 3: Side.
- Numpad 7: Top.
- Numpad 5: Projection toggle.

Features:

- Configurable movement speed.
- Acceleration and damping.
- Smooth rotation.
- Orbit around selection.
- Focus selected object.
- Orthographic views.
- Camera bookmarks.
- Configurable FOV.

Implement proper input routing so that viewport navigation does not interfere with the player's game controls.

# 7. Brush and Geometry System

Implement a dedicated brush system inspired by Unreal Engine's geometry editing workflow.

### Primitive brushes

- Cube.
- Sphere.
- Cylinder.
- Cone.
- Plane.
- Ramp.
- Staircase.
- Custom polygon.
- Extruded shape.

### Geometry operations

- Extrude.
- Inset.
- Bevel.
- Subdivide.
- Delete face.
- Merge.
- Split.
- Duplicate.
- Mirror.

### Brush operations

- Additive.
- Subtractive.
- Intersect.
- Volume.

Implement an editor-owned geometry representation.

A brush should contain:

- UUID.
- Primitive type.
- Transform.
- Vertices.
- Edges.
- Faces.
- Material slots.
- Operation type.
- Collision settings.
- Metadata.

Separate geometry generation, rendering, and collision generation.

Do not assume native Mirror's Edge BSP or CSG functionality is accessible.

Initially, generate MIRAGE-owned meshes and collision representations using verified game interfaces or an isolated rendering/collision backend.

The brush system must be non-destructive and fully integrated with undo/redo.

# 8. Undo and Redo System

Implement a command-based undo/redo architecture.

Create:

- IEditorCommand.
- EditorCommandHistory.
- EditorTransaction.
- UndoStack.
- RedoStack.

Commands should support:

- Execute.
- Undo.
- Redo.
- Description.
- Memory usage reporting.

Implement commands for:

- CreateObject.
- DeleteObject.
- TransformObject.
- RenameObject.
- DuplicateObject.
- ReparentObject.
- CreateBrush.
- DeleteBrush.
- ModifyGeometry.
- ChangeProperty.
- CreateComponent.
- DeleteComponent.

Requirements:

- Configurable history limit.
- Transaction grouping.
- Single-command gizmo operations.
- Proper restoration of deleted objects.
- Redo invalidation after new edits.
- Memory-aware history.
- Support for large geometry modifications.

Use immutable snapshots, copy-on-write, or other suitable approaches where appropriate.

# 9. Instant Play Mode

This is one of the most important features.

Users must be able to switch between editing and playing with minimal interruption.

Implement these states:

- Initializing.
- Editing.
- EnteringPlayMode.
- Playing.
- ReturningToEditMode.
- ShuttingDown.

### Entering Play Mode

Before entering gameplay, capture:

- Editor camera transform.
- Current selection.
- Active tool.
- Viewport configuration.
- Hierarchy state.
- Current scene revision.
- Relevant editor input state.

Then:

- Disable editor interaction.
- Disable transform gizmos.
- Release editor input capture.
- Restore normal player controls.
- Activate supported runtime scene objects.
- Enter gameplay.

### Returning to Edit Mode

When the user presses Stop:

- Return control to the editor.
- Restore the free camera.
- Restore selection.
- Restore active tool.
- Restore viewport state.
- Preserve pre-play edits.
- Discard runtime-only changes by default.
- Refresh runtime representations.

Implement an optional mechanism for selectively applying supported runtime changes.

Do not assume that resetting the entire game world is safe.

Play Mode must be designed around a clear state snapshot and restoration contract.

# 10. Runtime Integration

Create an abstraction layer between the editor and the original game.

Implement an interface similar to:

IWorldAdapter

Responsibilities:

- Create runtime objects.
- Update runtime objects.
- Destroy runtime objects.
- Synchronize editor and runtime state.
- Query supported object capabilities.
- Handle runtime state transitions.

Provide separate integration paths for:

- Native game actors.
- Static meshes.
- MIRAGE-generated geometry.
- Collision objects.
- Gameplay objects.
- Editor-only objects.

Implement a capability system.

Examples:

- Object spawning.
- Object transformation.
- Object destruction.
- Static mesh rendering.
- Dynamic mesh rendering.
- Collision creation.
- Native actor integration.
- Trigger volumes.
- Geometry editing.

Unsupported capabilities must be clearly reported and disabled gracefully.

Do not allow arbitrary editor operations to directly modify game memory without going through a validated integration layer.

# 11. Prefab System

Implement reusable object assemblies.

Support:

- Create prefab from selection.
- Instantiate prefab.
- Duplicate prefab instances.
- Nested prefabs.
- Prefab variants.
- Instance overrides.
- Apply changes.
- Revert overrides.

Prefab references should use stable asset identifiers.

# 12. Serialization and Persistence

Implement a separate MIRAGE scene format.

Do not initially depend on modifying original Mirror's Edge cooked level files.

Suggested format:

MyCustomLevel/
├── Scene.mirage
├── Assets/
│   ├── Prefabs/
│   ├── Meshes/
│   └── Materials/
├── Geometry/
├── Metadata/
└── Backups/

The format must support:

- Scene metadata.
- Object UUIDs.
- Parent relationships.
- Components.
- Transforms.
- Asset references.
- Brush geometry.
- Materials.
- Editor settings.
- Format version.

Implement:

- Save.
- Save As.
- Load.
- Autosave.
- Backup rotation.
- Crash recovery.
- Dirty scene tracking.
- Missing asset detection.
- Serialization validation.
- Version migration.

Use a versioned schema.

Saving must be transactional. Never overwrite a valid scene with an incomplete or corrupted serialization result.

Use the repository's existing serialization dependencies where appropriate.

# 13. Mirror's Edge-Specific Tools

Create a dedicated gameplay tool category.

Implement the architectural foundations for:

- Player Spawn Tool.
- Checkpoint Tool.
- Respawn Marker.
- Parkour Route Tool.
- Jump Marker.
- Height Marker.
- Speed Test Marker.
- Trigger Volume Tool.
- Camera Marker.
- Path Visualizer.

### Parkour Route Preview

Create a tool that lets users define a sequence of traversal markers.

Visualize:

- Route lines.
- Distances.
- Elevation changes.
- Jump gaps.
- Start and end positions.
- Route checkpoints.

The system should eventually integrate with MIRAGE's movement and speedrunning tools.

Do not invent unsupported native gameplay functionality. Keep these features modular and capability-aware.

# 14. Rendering Architecture

Implement a dedicated editor rendering layer.

Subsystems:

- EditorRenderer.
- ViewportRenderer.
- GridRenderer.
- GizmoRenderer.
- SelectionRenderer.
- OutlineRenderer.
- BrushRenderer.
- BoundsRenderer.
- DebugRenderer.
- OverlayRenderer.

Support:

- Grid visualization.
- Selection highlighting.
- Hover highlighting.
- Bounding boxes.
- Wireframes.
- Gizmos.
- Brush previews.
- Debug geometry.
- Viewport overlays.

Investigate the original game's rendering lifecycle before implementing hooks.

Keep rendering integration isolated from editor scene logic.

Do not assume the game supports multiple independent scene cameras or modern render-target APIs.

If a separate Scene View cannot initially render the world independently, implement a documented fallback strategy rather than pretending the capability exists.

# 15. Performance and Memory

The editor must remain responsive while operating inside Mirror's Edge.

Integrate with MIRAGE's existing performance, caching, and memory infrastructure.

Implement or reuse:

- Asset thumbnail cache.
- Object registry.
- Spatial index.
- Geometry cache.
- Selection cache.
- Hierarchy cache.
- Render batching.
- Background asset loading.
- Command memory tracking.
- Viewport culling.

Use a BVH or appropriate spatial acceleration structure for picking and spatial queries.

Avoid rebuilding the hierarchy or asset browser every frame.

Support different rendering modes:

- Full editor.
- Reduced editor.
- Hidden editor.
- Play Mode.

When the editor is hidden, suspend unnecessary editor-only processing.

# 16. Proposed Project Structure

Use the following as the target architecture, adapting it to the actual repository conventions.

Public headers:

include/mirage/editor/
├── Editor.hpp
├── EditorContext.hpp
├── EditorConfig.hpp
├── core/
├── scene/
├── viewport/
├── gizmos/
├── hierarchy/
├── inspector/
├── assets/
├── brushes/
├── tools/
├── playmode/
├── rendering/
├── integration/
└── serialization/

Implementations:

src/core/editor/
├── Editor.cpp
├── EditorContext.cpp
├── core/
├── scene/
├── viewport/
├── gizmos/
├── hierarchy/
├── inspector/
├── assets/
├── brushes/
├── tools/
├── playmode/
├── rendering/
├── integration/
└── serialization/

Organize implementation files by subsystem.

Keep public interfaces under include/mirage/editor/ and implementations under src/core/editor/.

Add supporting directories for tests, documentation, and examples using the existing repository conventions.

# 17. Dependencies

Prefer existing MIRAGE dependencies.

Potential dependencies:

- Dear ImGui: Editor UI.
- ImGuizmo: Transform gizmos.
- GLM: Mathematics.
- EnTT: Entity/component management, if appropriate.
- nlohmann/json: Scene serialization.
- spdlog: Logging.
- Tracy: Profiling.

Do not introduce every library automatically.

Evaluate whether each dependency is already available and whether it genuinely improves the implementation.

Integrate dependencies using the existing CMake and CPM infrastructure.

Do not duplicate Dear ImGui or create conflicting dependency instances.

# 18. Testing Requirements

Build testable systems independently of the game.

Implement unit tests for:

- UUID generation and persistence.
- Scene graph operations.
- Parent/child relationships.
- Object registry.
- Component registry.
- Transform mathematics.
- Gizmo mathematics.
- Selection.
- Command execution.
- Undo/redo.
- Transactions.
- Brush geometry.
- Serialization.
- Deserialization.
- Version migration.
- Play Mode state transitions.
- Runtime adapter capability handling.

Use a mock IWorldAdapter to test editor behavior without launching Mirror's Edge.

Add integration tests where possible.

Ensure the project can be configured and tested on Ubuntu.

Do not claim runtime compatibility without actual testing against the game.

# 19. Implementation Roadmap

Implement the editor incrementally.

Do not attempt to generate every subsystem in one enormous implementation pass.

## Phase 1 — Foundation

Implement:
- Editor lifecycle.
- Editor context.
- Dockspace.
- Panel registration.
- Input routing.
- Scene representation.
- Object registry.
- UUID system.
- Basic editor configuration.

Deliverable: A working in-game editor shell.

## Phase 2 — Viewport

Implement:
- Scene View.
- Independent camera.
- Viewport input.
- Raycasting.
- Selection.
- Hierarchy.
- Inspector.
- Transform gizmos.
- Grid and snapping.

Deliverable: Users can navigate, select, and manipulate supported objects.

## Phase 3 — Scene Construction

Implement:
- Asset Browser.
- Asset providers.
- Drag-and-drop.
- Primitive brushes.
- Geometry generation.
- Prefabs.
- Collision representations.

Deliverable: Users can construct custom environments.

## Phase 4 — Editing Infrastructure

Implement:
- Command history.
- Undo/redo.
- Transactions.
- Serialization.
- Autosave.
- Recovery.
- Validation.

Deliverable: Users can reliably save and modify custom scenes.

## Phase 5 — Runtime Integration

Implement:
- Game world adapter.
- Supported runtime object creation.
- Object synchronization.
- Play Mode.
- State preservation.
- Runtime restoration.

Deliverable: Users can build and playtest custom environments inside Mirror's Edge.

## Phase 6 — Advanced Features

Implement:
- Advanced brush operations.
- Vertex/edge/face editing.
- Advanced snapping.
- Parkour tools.
- Checkpoint and trigger tools.
- Advanced prefab functionality.
- Mod asset integration.
- Performance optimization.

Deliverable: A fully featured MIRAGE level editor.

---

# 20. Development Rules

Follow these rules throughout implementation.

1. Inspect existing code before modifying it.
2. Follow existing MIRAGE coding conventions.
3. Write complete implementations, not pseudocode.
4. Do not leave important functionality as TODO comments.
5. Avoid placeholder classes that pretend to implement functionality.
6. Do not create unnecessary abstractions.
7. Use RAII and explicit resource ownership.
8. Avoid raw owning pointers.
9. Handle errors explicitly.
10. Add useful logging.
11. Document public APIs.
12. Use descriptive names.
13. Keep functions reasonably focused.
14. Avoid excessive header dependencies.
15. Forward-declare types where appropriate.
16. Keep CMake integration organized.
17. Write automated tests for independently testable systems.
18. Ensure the project remains buildable after each implementation phase.
19. Do not break existing MIRAGE functionality.
20. Never invent undocumented Mirror's Edge APIs or reverse-engineered interfaces.

When a feature depends on an unavailable engine capability, implement its interface, document the limitation, and continue with independently functional portions.

Do not silently substitute a fake implementation for a real one.

# 21. Final Deliverables

The finished implementation should include:

- Complete C++ source files.
- Public headers.
- Implementation files.
- CMake integration.
- Dependency integration where necessary.
- Unit tests.
- Integration tests where possible.
- API documentation.
- Architecture documentation.
- User-facing editor documentation.
- Keybinding documentation.
- Scene format documentation.
- Runtime compatibility documentation.
- Example scene.
- Example custom brush.
- Example prefab.
- Ubuntu build and testing instructions.

Create a detailed documentation directory:

doc/editor/
├── README.md
├── ARCHITECTURE.md
├── SCENE_SYSTEM.md
├── VIEWPORT.md
├── GIZMOS.md
├── BRUSH_SYSTEM.md
├── ASSET_BROWSER.md
├── PREFABS.md
├── UNDO_REDO.md
├── PLAY_MODE.md
├── SERIALIZATION.md
├── RUNTIME_INTEGRATION.md
├── API.md
└── DEVELOPMENT.md

# 22. Definition of Done

The first production-ready milestone is complete when a user can:

1. Launch Mirror's Edge with MIRAGE.
2. Open the Level Editor using a configurable keybind.
3. Navigate a dedicated scene viewport using a free camera.
4. Select supported objects.
5. View and edit objects in the Hierarchy and Inspector.
6. Manipulate transforms using move, rotate, and scale gizmos.
7. Drag supported assets into the scene.
8. Create and manipulate primitive brushes.
9. Undo and redo editing operations.
10. Save a custom MIRAGE scene.
11. Reload the scene without losing its contents.
12. Press Play and test the environment.
13. Stop and return to the editor with the previous editing state restored.

The editor must integrate cleanly with MIRAGE and must not destabilize the original game.

---

# Final Direction

Think of this project as building a miniature Unity/Unreal-style level editor directly into Mirror's Edge.

Prioritize architectural quality, usability, modularity, extensibility, and real functionality.

Do not sacrifice a clean architecture for rapid code generation.

Start by inspecting the repository and producing the architectural assessment. Then implement Phase 1, integrate it into the existing build system, test it, and proceed incrementally through the remaining phases.

Maintain a development checklist and update the documentation as features are implemented.

The final result should be a professional in-game level editor that becomes one of MIRAGE's flagship features.