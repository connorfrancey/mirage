# 0011 Drivable vehicles run on the engine's own SVehicle, reached from mod UnrealScript classes

- Date 2026-11-26
- Status Accepted (milestone 1 built, not yet run in the game)

Plan step 50 wants vehicles the player drives. Mirror's Edge ships UE3's vehicle stack, and it is intact. `SVehicle` has
its natives in the native table (`execSetWheelCollision` 0xAF9090, `execInitVehicleRagdoll` 0xAF9130,
`execHasWheelsOnGround` 0xAF9200). Its per-tick simulation (0xFB6360) drives PhysX `NxWheelShape`s and its `SimObj`.
DICE's `TdVehicle` (seats, enter and leave) and `TdVehicleSimCar` (UT3's `UTVehicleSimCar`) are there too. The Engine
`PlayerController.PlayerDriving` state feeds `SetInputs` from the movement axes, which `TdPlayerInput` fills. The
game's only spawned vehicle is the helicopter, but a rigged police car with a one-box physics asset ships in
`CookedPC/Vehicles/VH_NYC_PoliceVehicles.upk`.

Decisions:
- A vehicle is a mod UnrealScript class extending `TdVehicle`, compiled by the runtime like any mod class. Its defaults
  name the mesh and physics asset, a `TdVehicleSimCar` and the `SVehicleWheel`s. Lua or C# spawns it (`mirage.spawn`)
  and calls `TryToDrive` and `DriverLeave` (`mirage.call`). Milestone 1 adds no ABI.
- The class compiler's linker searches all of CookedPC, not only its top level, so defaults resolve objects in
  subfolder packages. The engine's package cache finds them at load the same way.
- `mirage mod check` compiles a mod's `.uc` classes offline (`mirage_assets compile`). A bad object path or a field the
  game's classes don't have is reported at its line, before any game launch.

Rejected alternatives:
- A Lua "raycast car" (a rigid body with forces from `physics_force` and traces): it needs no engine work, but it
  reimplements suspension, tyre friction and an upright assist that the engine already simulates natively. Its feel
  would differ from UE3 vehicles, and it costs Lua time every tick.
- A new `vehicle_*` ABI: nothing a mod needs is missing for milestone 1. Add one later only for what script can't reach,
  such as a generated physics asset.
- Driving the helicopter class: it is scripted flight (`TdAI_HeliController`), not player physics.

Consequences:
- Mods' own vehicle models need a generated `PhysicsAsset`/`RB_BodySetup` (milestone 2; UnrealLib has no authoring for
  them yet). The police van rig (`VH_PoliceVan_01`) is the first target.
- `TdVehicle.GetCameraStart` always uses the seat's camera socket, so a vehicle class without one needs its own
  `CalcCamera`.
- With no `ExitPositions`, `Vehicle.FindAutoExit` tries spots a pawn's radius from the actor's origin, which are inside a
  car's body. Vehicle classes list their exit spots.

[Plan step 50](../../docs/plan/mirage-plan.md) · [Test mod](../../tests/mods/vehicle-test) · [Class compiler](../../loader/src/runtime/content/class_source.cpp) · [Offline check](../../tools/mirage_tools/modcheck.py)
