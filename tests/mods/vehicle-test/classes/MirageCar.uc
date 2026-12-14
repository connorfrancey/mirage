// A drivable car on the engine's own vehicle physics (SVehicle: a PhysX rigid body on wheel shapes, driven by
// TdVehicleSimCar, DICE's copy of UT3's car simulation). The mesh is the rigged police car the game ships but never
// drives (VH_NYC_PoliceVehicles: bones Main and four *_Tire, a one-body physics asset). Tuning starts from UT3's Scorpion
// in the 3717 source, limited to the fields Mirror's Edge's sim classes have.
class MirageCar extends TdVehicle
    placeable;

var() float ChaseDistance;
var bool bCamPlaced;
var float CamYaw, LookYaw, LookPitch, LookHold;   // The chase camera's state: its yaw, the mouse's offset from it, the pause before it eases back
var() Vector ChasePivot;     // Where the camera orbits, in the car's frame: its middle, raised

// A spawned rigid body starts asleep and a sleeping car hangs where it was dropped: wake it (found by the self-test, the
// car stayed at its spawn height with zero velocity)
simulated event PostBeginPlay()
{
    Super.PostBeginPlay();
    if (Mesh != None)
        Mesh.WakeRigidBody();
}

// bDriverIsVisible only governs the seat's own driver mesh: the player's pawn stays in the world, standing in the
// car and playing its walk animation. Hide it while it drives (a driving pose needs an animation the game doesn't have).
function bool DriverEnter(Pawn P)
{
    local bool bEntered;

    bEntered = Super.DriverEnter(P);
    if (bEntered && P != None)
    {
        P.SetHidden(true);
        // The view stays on the player's pawn (first person, from inside the car) unless it is pointed at the car: the
        // car's CalcCamera is the chase camera
        if (PlayerController(Controller) != None)
            PlayerController(Controller).SetViewTarget(self);
    }
    return bEntered;
}

function bool DriverLeave(bool bForceLeave)
{
    local Pawn Leaving;
    local PlayerController PC;
    local bool bLeft;

    Leaving = Driver;
    PC = PlayerController(Controller);
    bLeft = Super.DriverLeave(bForceLeave);
    if (bLeft && Leaving != None)
    {
        Leaving.SetHidden(false);
        if (PC != None)
            PC.SetViewTarget(Leaving);
    }
    return bLeft;
}

// The wheels' own steering barely turns this car (front tyres at 16 degrees, a few degrees of yaw in 1.5 s), so steering
// sets the turn rate directly, arcade style: a quick turn when slow, a wider one at speed, nothing when it is not moving.
simulated event Tick(float DeltaTime)
{
    local float Forward, Rate;

    Super.Tick(DeltaTime);
    Forward = ForwardVel;
    if (bDriving && Abs(Forward) > 40.0 && Abs(OutputSteering) > 0.01)
    {
        Rate = 1.8 - FMin(Abs(Forward), 1100.0) / 1100.0 * 1.0;   // Radians per second
        Rate *= FMin(1.0, Abs(Forward) / 300.0);
        if (Forward < 0.0)
            Rate = -Rate;
        Mesh.SetRBAngularVelocity(vect(0, 0, 1) * (-OutputSteering * Rate), false);
    }
}

// TdVehicle's camera starts at the seat's camera socket and this mesh has none (it would sit at the world's origin).
// A GTA-style chase camera instead: it swings behind where the car is heading (its velocity when it moves, its nose when
// it crawls or reverses), looking with the mouse offsets it and it eases back to the heading a moment after the mouse
// stops, and it pulls back and widens the view with speed. A wall between the car and the camera pulls it in.
simulated function bool CalcCamera(float DeltaTime, out Vector out_CamLoc, out Rotator out_CamRot, out float out_FOV)
{
    local PlayerController PC;
    local Vector Pivot, Desired, HitLocation, HitNormal;
    local float Speed, Distance, Blend;
    local int Heading;
    local Rotator VelRot;
    local Vector Nose;

    Speed = VSize(Velocity);
    Nose = Vector(Rotation);
    if (Speed > 300.0 && (Velocity Dot Nose) > 0.0)
    {
        VelRot = Rotator(Velocity);   // Not Rotator(Velocity).Yaw: the member of a call's result crashed the engine's script VM
        Heading = VelRot.Yaw;
    }
    else
        Heading = Rotation.Yaw;

    if (!bCamPlaced)
    {
        CamYaw = Rotation.Yaw;   // The first frame starts behind the car, not swinging round to it
        bCamPlaced = true;
    }

    // Swing toward the heading; a slow car turns the camera slowly so a spin does not whip the view
    Blend = FMin(1.0, DeltaTime * (1.5 + FMin(Speed, 1000.0) / 400.0));
    CamYaw += NormalizeRotAxis(Heading - CamYaw) * Blend;

    PC = PlayerController(Controller);
    if (PC != None && PC.PlayerInput != None
        && (Abs(PC.PlayerInput.aTurn) > 0.01 || Abs(PC.PlayerInput.aLookUp) > 0.01))
    {
        LookYaw += PC.PlayerInput.aTurn;
        LookPitch = FClamp(LookPitch + PC.PlayerInput.aLookUp, -5000.0, 8000.0);
        LookHold = 1.2;
    }
    else if (LookHold > 0.0)
        LookHold -= DeltaTime;
    else
    {
        Blend = FMin(1.0, DeltaTime * 3.0);
        LookYaw -= LookYaw * Blend;
        LookPitch -= LookPitch * Blend;
    }

    out_CamRot.Yaw = int(CamYaw + LookYaw);
    out_CamRot.Pitch = int(-1800.0 + LookPitch);
    out_CamRot.Roll = 0;

    Distance = ChaseDistance + FMin(Speed, 1100.0) * 0.12;
    out_FOV = 82.0 + FMin(Speed, 1100.0) / 1100.0 * 18.0;
    Pivot = Location + (ChasePivot >> Rotation);
    Desired = Pivot - Vector(out_CamRot) * Distance;
    if (Trace(HitLocation, HitNormal, Desired, Pivot, false, vect(0, 0, 0)) != None)
        Desired = HitLocation + HitNormal * 8.0;
    out_CamLoc = Desired;
    return true;
}

defaultproperties
{
    Begin Object Name=SVehicleMesh
        SkeletalMesh=SkeletalMesh'VH_NYC_PoliceVehicles.SK_NYC_PoliceCar_01'
        PhysicsAsset=PhysicsAsset'VH_NYC_PoliceVehicles.PH_NYC_PoliceCar_01_Physics'
    End Object

    Begin Object Class=TdVehicleSimCar Name=SimObject
        WheelSuspensionStiffness=100.0
        WheelSuspensionDamping=3.0
        WheelSuspensionBias=0.1
        ChassisTorqueScale=0.0
        MaxBrakeTorque=5.0
        StopThreshold=100.0
        MaxSteerAngleCurve=(Points=((InVal=0.0,OutVal=40.0),(InVal=600.0,OutVal=15.0),(InVal=1100.0,OutVal=8.0)))
        SteerSpeed=110.0
        LSDFactor=0.0
        TorqueVSpeedCurve=(Points=((InVal=-600.0,OutVal=0.0),(InVal=-300.0,OutVal=80.0),(InVal=0.0,OutVal=130.0),(InVal=950.0,OutVal=130.0),(InVal=1050.0,OutVal=10.0),(InVal=1150.0,OutVal=0.0)))
        EngineRPMCurve=(Points=((InVal=-500.0,OutVal=2500.0),(InVal=0.0,OutVal=500.0),(InVal=1100.0,OutVal=5000.0)))
        EngineBrakeFactor=0.025
        ThrottleSpeed=0.2
        WheelInertia=0.2
        bClampedFrictionModel=true
        WheelLongExtremumSlip=0.1
        WheelLongExtremumValue=1.0
        WheelLongAsymptoteSlip=2.0
        WheelLongAsymptoteValue=0.6
        WheelLatExtremumSlip=0.35
        WheelLatExtremumValue=0.9
        WheelLatAsymptoteSlip=1.4
        WheelLatAsymptoteValue=0.9
    End Object
    SimObj=SimObject

    // The tyres measure 82.6 units across (their vertices in the mesh): radius 41
    Begin Object Class=SVehicleWheel Name=RLWheel
        BoneName="R_L_Tire"
        WheelRadius=41.0
        SuspensionTravel=30.0
        bPoweredWheel=true
        Side=SIDE_Left
        LongSlipFactor=2.0
        LatSlipFactor=2.75
        HandbrakeLongSlipFactor=0.7
        HandbrakeLatSlipFactor=0.3
        ParkedSlipFactor=10.0
    End Object
    Wheels(0)=RLWheel

    Begin Object Class=SVehicleWheel Name=RRWheel
        BoneName="R_R_Tire"
        WheelRadius=41.0
        SuspensionTravel=30.0
        bPoweredWheel=true
        Side=SIDE_Right
        LongSlipFactor=2.0
        LatSlipFactor=2.75
        HandbrakeLongSlipFactor=0.7
        HandbrakeLatSlipFactor=0.3
        ParkedSlipFactor=10.0
    End Object
    Wheels(1)=RRWheel

    Begin Object Class=SVehicleWheel Name=FLWheel
        BoneName="F_L_Tire"
        WheelRadius=41.0
        SuspensionTravel=30.0
        bPoweredWheel=true
        SteerFactor=1.0
        Side=SIDE_Left
        LongSlipFactor=2.0
        LatSlipFactor=3.0
        HandbrakeLongSlipFactor=0.8
        HandbrakeLatSlipFactor=0.8
        ParkedSlipFactor=10.0
    End Object
    Wheels(2)=FLWheel

    Begin Object Class=SVehicleWheel Name=FRWheel
        BoneName="F_R_Tire"
        WheelRadius=41.0
        SuspensionTravel=30.0
        bPoweredWheel=true
        SteerFactor=1.0
        Side=SIDE_Right
        LongSlipFactor=2.0
        LatSlipFactor=3.0
        HandbrakeLongSlipFactor=0.8
        HandbrakeLatSlipFactor=0.8
        ParkedSlipFactor=10.0
    End Object
    Wheels(3)=FRWheel

    Seats(0)=(CameraOffset=0.0)
    bDriverIsVisible=false
    COMOffset=(X=0.0,Y=0.0,Z=-30.0)
    UprightLiftStrength=280.0
    UprightTorqueStrength=500.0
    UprightTime=1.25
    MaxSpeed=2500.0
    ChaseDistance=520.0
    ChasePivot=(X=176.0,Y=0.0,Z=260.0)
    // The mesh's RotOrigin turns its long axis onto the actor's X: the body runs from X=-127 to X=479 (nose), 263 wide.
    // The actor's own origin is near the rear axle, so Vehicle.FindAutoExit's spots (a pawn's radius from the origin)
    // would all be inside the body: getting out tries these instead, beside the doors, then behind, then in front.
    ExitPositions(0)=(X=200.0,Y=-230.0,Z=60.0)
    ExitPositions(1)=(X=200.0,Y=230.0,Z=60.0)
    ExitPositions(2)=(X=-260.0,Y=0.0,Z=60.0)
    ExitPositions(3)=(X=620.0,Y=0.0,Z=60.0)
    bNoDelete=false
}
