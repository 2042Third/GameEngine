#pragma once

/*
 * Strata script ABI: the C interface between the engine and game script modules.
 *
 * A script module is a shared library built from game code against StrataScriptCore only; it never links the
 * engine. The engine loads it and calls two exported functions:
 *
 *   uint32_t StrataScript_GetABIVersion(void);
 *   uint32_t StrataScript_Load(const StrataScriptHostAPI* host, uint32_t hostABIVersion, StrataScriptModuleAPI* outModule);
 *
 * The host API table gives scripts access to the engine; the module API describes the script classes (outModule->StructSize
 * tells the module how large the host's struct is, see StrataScriptModuleAPI). Everything
 * crossing this boundary is plain data: no C++ types, no exceptions, strings as (pointer, size) in UTF-8, entities and
 * assets as 64-bit ids, math as float arrays (quaternions are x, y, z, w).
 *
 * Compatibility rules:
 *   - ST_SCRIPT_ABI_VERSION changes on every incompatible change (a changed signature, struct layout or meaning,
 *     removed or reordered members). The engine refuses modules built against another version.
 *   - New host functions, module callbacks and descriptor members are only ever appended to the end of their struct,
 *     which keeps the version. Every extensible struct starts with its StructSize, so either side can tell whether
 *     the other one knows a member (see ST_SCRIPT_HAS_MEMBER).
 *   - Calls into the module return a StrataScriptResult. Modules never let C++ exceptions escape: they report the
 *     message through StrataScriptHostAPI::ReportException and return StrataScriptResult_Exception.
 *   - Everything is single-threaded: the engine calls the module on its main thread, and the module calls the host
 *     only from within those calls.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ST_SCRIPT_ABI_VERSION 1u

#if defined(_WIN32)
	#define ST_SCRIPT_EXPORT __declspec(dllexport)
#else
	#define ST_SCRIPT_EXPORT __attribute__((visibility("default")))
#endif

#if defined(__cplusplus)
	#define ST_SCRIPT_EXTERN_C extern "C"
#else
	#define ST_SCRIPT_EXTERN_C
#endif

/* Names of the functions every script module exports. */
#define ST_SCRIPT_GET_ABI_VERSION_SYMBOL "StrataScript_GetABIVersion"
#define ST_SCRIPT_LOAD_SYMBOL "StrataScript_Load"

/*
 * Windows: the structured exception a module raises when its code calls abort() (a failed assert(), std::abort()). The
 * engine reports it as a crash of the current call instead of the C runtime ending the process. Modules built with the
 * SDK raise it from a SIGABRT handler installed in their own, statically linked C runtime (ScriptModuleEntry.cpp).
 */
#define ST_SCRIPT_ABORT_EXCEPTION_CODE 0xE0535441u

/* Layout checks of the ABI's structs, on every compiler that builds the engine or a module. */
#if defined(__cplusplus)
	#define ST_SCRIPT_DETAIL_STATIC_ASSERT(condition, message) static_assert(condition, message)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
	#define ST_SCRIPT_DETAIL_STATIC_ASSERT(condition, message) _Static_assert(condition, message)
#else
	#define ST_SCRIPT_DETAIL_STATIC_ASSERT(condition, message)
#endif

/* True when the struct behind `pointer` (which starts with a StructSize member) is large enough to contain `member`. */
#define ST_SCRIPT_HAS_MEMBER(type, pointer, member) \
	((pointer)->StructSize >= offsetof(type, member) + sizeof(((type*)0)->member))

#if defined(__cplusplus)
extern "C"
{
#endif

	/* Opaque per-scene context handed to scripts; every scene-related host function takes it. */
	typedef struct StrataScriptContext StrataScriptContext;

	/* A script instance created by the module (opaque to the engine). */
	typedef void* StrataScriptInstance;

	/* Entity UUID; 0 is the null entity. */
	typedef uint64_t StrataScriptEntityID;
	/* Asset handle (UUID); 0 is the null asset. */
	typedef uint64_t StrataScriptAssetHandle;

	/* UTF-8 string, not necessarily null-terminated. Data may be null when Size is 0. */
	typedef struct StrataScriptString
	{
		const char* Data;
		uint64_t Size;
	} StrataScriptString;

	/* Result of every call into the module. Stored as uint32_t. */
	typedef enum StrataScriptResult
	{
		StrataScriptResult_Ok = 0,
		StrataScriptResult_Exception = 1,       /* A C++ exception was caught; the message went to ReportException */
		StrataScriptResult_ABIMismatch = 2,     /* StrataScript_Load: the host uses another ABI version */
		StrataScriptResult_InvalidArgument = 3  /* E.g. a field index out of range or a value of the wrong type */
	} StrataScriptResult;

	typedef enum StrataScriptLogLevel
	{
		StrataScriptLogLevel_Trace = 0,
		StrataScriptLogLevel_Info = 1,
		StrataScriptLogLevel_Warn = 2,
		StrataScriptLogLevel_Error = 3
	} StrataScriptLogLevel;

	/* Types of script field and component property values. Stored as uint32_t. */
	typedef enum StrataScriptValueType
	{
		StrataScriptValueType_Empty = 0,
		StrataScriptValueType_Bool,
		StrataScriptValueType_Int,    /* Int; component Int, UInt and Enum properties */
		StrataScriptValueType_Float,
		StrataScriptValueType_Vec2,
		StrataScriptValueType_Vec3,   /* Also component Color3 properties */
		StrataScriptValueType_Vec4,   /* Also component Color4 properties */
		StrataScriptValueType_Quat,   /* x, y, z, w */
		StrataScriptValueType_String,
		StrataScriptValueType_Entity,
		StrataScriptValueType_Asset
	} StrataScriptValueType;

	typedef struct StrataScriptValue
	{
		uint32_t Type; /* StrataScriptValueType */
		uint32_t Padding;
		union
		{
			bool Bool;
			int64_t Int;
			float Float;
			float Vector[4];           /* Vec2/Vec3/Vec4 use the first 2/3/4 elements; Quat is x, y, z, w */
			uint64_t ID;               /* Entity or Asset */
			StrataScriptString String;
		} As;
	} StrataScriptValue;

	/* Local or world transform. Rotation is a unit quaternion (x, y, z, w). */
	typedef struct StrataScriptTransform
	{
		float Translation[3];
		float Rotation[4];
		float Scale[3];
	} StrataScriptTransform;

	/* Parts of a transform written by SetTransform/SetWorldTransform. Combine as a bit mask. */
	typedef enum StrataScriptTransformPart
	{
		StrataScriptTransformPart_Translation = 1,
		StrataScriptTransformPart_Rotation = 2,
		StrataScriptTransformPart_Scale = 4,
		StrataScriptTransformPart_All = 7
	} StrataScriptTransformPart;

	/* A hit of a physics ray: the entity owning the body, the world space point and surface normal, and the distance from
	 * the ray's origin. Its layout is frozen for the ABI version: modules pass arrays of it (RaycastAll) that the engine
	 * fills, and they carry no size, so a member appended later would overrun the buffers of older modules. More data
	 * needs a new struct and function. */
	typedef struct StrataScriptRaycastHit
	{
		StrataScriptEntityID Entity;
		float Point[3];
		float Normal[3];
		float Distance;
		uint32_t Padding;
	} StrataScriptRaycastHit;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptRaycastHit) == 40 && offsetof(StrataScriptRaycastHit, Entity) == 0
		&& offsetof(StrataScriptRaycastHit, Point) == 8 && offsetof(StrataScriptRaycastHit, Normal) == 20
		&& offsetof(StrataScriptRaycastHit, Distance) == 32 && offsetof(StrataScriptRaycastHit, Padding) == 36,
		"StrataScriptRaycastHit's layout is part of the ABI");

	/* A contact passed to the contact callbacks of StrataScriptClassDesc. Engine memory, valid during the call; read members
	 * appended later only when StructSize covers them. Other is the entity on the other side (it may be destroyed already
	 * when the contact ended because of that); Point is in world space (the last known one when a contact ends) and Normal
	 * points from the script's entity towards the other. */
	typedef struct StrataScriptCollision
	{
		uint32_t StructSize; /* sizeof(StrataScriptCollision) as built into the engine */
		uint32_t Padding;
		StrataScriptEntityID Other;
		float Point[3];
		float Normal[3];
	} StrataScriptCollision;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptCollision) == 40 && offsetof(StrataScriptCollision, StructSize) == 0
		&& offsetof(StrataScriptCollision, Other) == 8 && offsetof(StrataScriptCollision, Point) == 16
		&& offsetof(StrataScriptCollision, Normal) == 28, "StrataScriptCollision's layout is part of the ABI");

	/* Where a character controller stands (StrataScriptCharacterState::GroundState). */
	typedef enum StrataScriptGroundState
	{
		StrataScriptGroundState_OnGround = 0,      /* On walkable ground (not steeper than its MaxSlopeDegrees) */
		StrataScriptGroundState_OnSteepGround = 1, /* On ground too steep to walk on: it slides down */
		StrataScriptGroundState_NotSupported = 2,  /* Touching something that does not hold it up (pressed against a wall) */
		StrataScriptGroundState_InAir = 3          /* Touching nothing */
	} StrataScriptGroundState;

	/* A character controller after its last fixed step (CharacterGetState). Its layout is frozen for the ABI version: modules
	 * pass it for the engine to fill without a size, so a member appended later would overrun the structs of older modules.
	 * More data needs a new struct and function. */
	typedef struct StrataScriptCharacterState
	{
		uint32_t GroundState;              /* StrataScriptGroundState */
		uint32_t Padding;
		StrataScriptEntityID GroundEntity; /* The entity owning what it stands on (0 in the air) */
		float GroundNormal[3];             /* The surface normal of what it stands on (zero in the air) */
		float GroundVelocity[3];           /* The velocity of what it stands on (a moving platform) */
		float Velocity[3];                 /* How fast it moved in its last fixed step, after collisions */
		uint32_t Padding2;
	} StrataScriptCharacterState;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptCharacterState) == 56 && offsetof(StrataScriptCharacterState, GroundEntity) == 8
		&& offsetof(StrataScriptCharacterState, GroundNormal) == 16 && offsetof(StrataScriptCharacterState, GroundVelocity) == 28
		&& offsetof(StrataScriptCharacterState, Velocity) == 40 && offsetof(StrataScriptCharacterState, Padding2) == 52,
		"StrataScriptCharacterState's layout is part of the ABI");

	/* The cursor over the game (SetCursorMode). */
	typedef enum StrataScriptCursorMode
	{
		StrataScriptCursorMode_Normal = 0,
		StrataScriptCursorMode_Hidden = 1, /* Hidden over the game's window */
		StrataScriptCursorMode_Locked = 2  /* Hidden and kept in the game's window; mouse deltas keep coming (first-person cameras) */
	} StrataScriptCursorMode;

	/* How the game's window shows (SetWindowMode). */
	typedef enum StrataScriptWindowMode
	{
		StrataScriptWindowMode_Windowed = 0,
		StrataScriptWindowMode_Fullscreen = 1, /* Exclusive: the display switches to the game's resolution */
		StrataScriptWindowMode_Borderless = 2  /* A window covering the display at the desktop's resolution */
	} StrataScriptWindowMode;

	/* The volume groups of sounds (AudioSetGroupVolume, AudioPlayOneShotInGroup); the engine's AudioGroup values. */
	typedef enum StrataScriptAudioGroup
	{
		StrataScriptAudioGroup_Effects = 0, /* Whatever is not music */
		StrataScriptAudioGroup_Music = 1
	} StrataScriptAudioGroup;

	/*
	 * The game UI's actions (UIIsActionPressed, UIIsActionDown); the engine's UIAction values. They are the input actions of
	 * the project's map UI (UI/Submit, UI/Cancel, UI/Up...), whose bindings the project and the players may change.
	 */
	typedef enum StrataScriptUIAction
	{
		StrataScriptUIAction_Submit = 0,
		StrataScriptUIAction_Cancel = 1,
		StrataScriptUIAction_Up = 2,
		StrataScriptUIAction_Down = 3,
		StrataScriptUIAction_Left = 4,
		StrataScriptUIAction_Right = 5
	} StrataScriptUIAction;

	/* The devices a binding capture listens to (InputBeginBindingCapture): bits, combined with |. */
	typedef enum StrataScriptInputDevices
	{
		StrataScriptInputDevices_Keyboard = 1,
		StrataScriptInputDevices_Mouse = 2,
		StrataScriptInputDevices_Gamepad = 4
	} StrataScriptInputDevices;

	/* The kind of value a graphics option takes (StrataScriptGraphicsOptionInfo::Type). */
	typedef enum StrataScriptGraphicsOptionType
	{
		StrataScriptGraphicsOptionType_Bool = 0,
		StrataScriptGraphicsOptionType_Int = 1,   /* A whole number from Min to Max */
		StrataScriptGraphicsOptionType_Float = 2, /* A number from Min to Max */
		StrataScriptGraphicsOptionType_Choice = 3 /* One of ChoiceCount names (GraphicsGetOptionChoice) */
	} StrataScriptGraphicsOptionType;

	/* Where the value in effect of a graphics option comes from (StrataScriptGraphicsOptionInfo::Source). */
	typedef enum StrataScriptGraphicsOptionSource
	{
		StrataScriptGraphicsOptionSource_Project = 0,    /* The project's Graphics Quality settings */
		StrataScriptGraphicsOptionSource_Player = 1,     /* The player's choice: GraphicsSetOption, or saved by an earlier session */
		StrataScriptGraphicsOptionSource_CommandLine = 2, /* The program's command line fixes it for this session */
		StrataScriptGraphicsOptionSource_Recommended = 3 /* Chosen for the player's graphics card: neither project nor player chose
		                                                    a preset (engines since 0.11.0, exported games only) */
	} StrataScriptGraphicsOptionSource;

	/*
	 * A graphics option (GraphicsDescribeOption). The module sets StructSize to the size of the struct it passes; the engine
	 * fills at most that many bytes, at most its own struct's, and sets StructSize to the bytes it filled: read a member
	 * only when ST_SCRIPT_HAS_MEMBER covers it, so modules of a newer SDK (members appended) work with older engines and the
	 * other way round. The engine refuses a StructSize smaller than this first version's. The strings are engine memory,
	 * valid until the engine call into the module that asked returns: copy them.
	 */
	typedef struct StrataScriptGraphicsOptionInfo
	{
		uint32_t StructSize;
		uint32_t Type;                  /* StrataScriptGraphicsOptionType */
		StrataScriptString Name;        /* What GraphicsGetOption and GraphicsSetOption take ("ShadowResolution") */
		StrataScriptString Title;       /* For menus ("Shadow resolution") */
		StrataScriptString Description; /* What it changes and what it costs */
		double Min;                     /* Int and Float: the inclusive range; 0 for the others */
		double Max;
		uint32_t ChoiceCount;           /* Choice: how many choices; 0 for the others */
		uint32_t Source;                /* StrataScriptGraphicsOptionSource of the value in effect when it was described */
	} StrataScriptGraphicsOptionInfo;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(void*) != 8 || (sizeof(StrataScriptGraphicsOptionInfo) == 80
		&& offsetof(StrataScriptGraphicsOptionInfo, Type) == 4 && offsetof(StrataScriptGraphicsOptionInfo, Name) == 8
		&& offsetof(StrataScriptGraphicsOptionInfo, Title) == 24 && offsetof(StrataScriptGraphicsOptionInfo, Description) == 40
		&& offsetof(StrataScriptGraphicsOptionInfo, Min) == 56 && offsetof(StrataScriptGraphicsOptionInfo, Max) == 64
		&& offsetof(StrataScriptGraphicsOptionInfo, ChoiceCount) == 72 && offsetof(StrataScriptGraphicsOptionInfo, Source) == 76),
		"StrataScriptGraphicsOptionInfo's first version is part of the ABI");

	/* The kinds of physics joint (StrataScriptJointState::Type): one joint component each ("FixedJoint", "HingeJoint"...). */
	typedef enum StrataScriptJointType
	{
		StrataScriptJointType_Fixed = 0,    /* Welds body B to body A */
		StrataScriptJointType_Hinge = 1,    /* Turns about the joint's local Y axis */
		StrataScriptJointType_Slider = 2,   /* Slides along the joint's local Y axis */
		StrataScriptJointType_Ball = 3,     /* Turns about the joint's point, within a cone around local Y and a twist about it */
		StrataScriptJointType_Distance = 4, /* Keeps the anchors at a length: a rod, a rope or a spring */
		StrataScriptJointType_Wheel = 5,    /* Spins about local X, with suspension and steering along local Y */
		StrataScriptJointType_Motor = 6     /* Drives body B to the joint's pose and velocities on body A */
	} StrataScriptJointType;

	/* Where a physics joint is in its life (StrataScriptJointState::State). */
	typedef enum StrataScriptJointStatus
	{
		StrataScriptJointStatus_Pending = 0,  /* Not simulated: its bodies are not built yet, or it is set up wrongly (the engine logs why once) */
		StrataScriptJointStatus_Active = 1,   /* Simulated */
		StrataScriptJointStatus_Broken = 2,   /* Broke and stays broken until repaired, reactivated or edited beyond its drives */
		StrataScriptJointStatus_Disabled = 3  /* Its component is not Enabled, or its entity is inactive */
	} StrataScriptJointStatus;

	/* A physics joint as of the last fixed step (JointGetState). Its layout is frozen for the ABI version: modules pass it for
	 * the engine to fill without a size, so a member appended later would overrun the structs of older modules. More data
	 * needs a new struct and function. BodyA is 0 for the world. Value is the joint's coordinate along its main axis: a hinge's
	 * angle and a ball's twist in degrees, a slider's position and a distance joint's length in meters, a wheel's steering
	 * angle in degrees, 0 for fixed and motor joints; Speed how fast it changes per second (a wheel: its spin in degrees per
	 * second). Force (newtons) and Torque (newton-meters) are what the joint holds, in world space. Readings are zero unless
	 * the joint is Active. */
	typedef struct StrataScriptJointState
	{
		uint32_t Type;               /* StrataScriptJointType */
		uint32_t State;              /* StrataScriptJointStatus */
		StrataScriptEntityID BodyA;  /* The entity owning body A as resolved (0: the world, or not resolved yet) */
		StrataScriptEntityID BodyB;  /* The entity owning body B as resolved (0: not resolved yet) */
		float Value;
		float Speed;
		float Force[3];
		float Torque[3];
	} StrataScriptJointState;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptJointState) == 56 && offsetof(StrataScriptJointState, State) == 4
		&& offsetof(StrataScriptJointState, BodyA) == 8 && offsetof(StrataScriptJointState, BodyB) == 16 && offsetof(StrataScriptJointState, Value) == 24
		&& offsetof(StrataScriptJointState, Speed) == 28 && offsetof(StrataScriptJointState, Force) == 32 && offsetof(StrataScriptJointState, Torque) == 44,
		"StrataScriptJointState's layout is part of the ABI");

	/* A physics joint broke, passed to OnJointBreak of StrataScriptClassDesc. Engine memory, valid during the call; read members
	 * appended later only when StructSize covers them. The entities may be destroyed already (their ids still name them);
	 * BodyA is 0 for the world. Force and Torque are what the joint held when it broke, in world space. */
	typedef struct StrataScriptJointBreak
	{
		uint32_t StructSize; /* sizeof(StrataScriptJointBreak) as built into the engine */
		uint32_t Padding;
		StrataScriptEntityID Joint;
		StrataScriptEntityID BodyA;
		StrataScriptEntityID BodyB;
		float Force[3];
		float Torque[3];
	} StrataScriptJointBreak;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptJointBreak) == 56 && offsetof(StrataScriptJointBreak, StructSize) == 0
		&& offsetof(StrataScriptJointBreak, Joint) == 8 && offsetof(StrataScriptJointBreak, BodyA) == 16 && offsetof(StrataScriptJointBreak, BodyB) == 24
		&& offsetof(StrataScriptJointBreak, Force) == 32 && offsetof(StrataScriptJointBreak, Torque) == 44, "StrataScriptJointBreak's layout is part of the ABI");

	/* How a path search on the navigation mesh ended (NavFindPath's result). */
	typedef enum StrataScriptNavPathStatus
	{
		StrataScriptNavPathStatus_Complete = 0, /* The path reaches the goal */
		StrataScriptNavPathStatus_Partial = 1,  /* The goal cannot be reached: the path ends at the reachable point nearest to it */
		StrataScriptNavPathStatus_NoPath = 2,   /* The start or the goal is not on the navigation mesh (within 2 m across, 4 m up or down) */
		StrataScriptNavPathStatus_NotReady = 3, /* No navigation mesh yet: none baked, or it is still loading */
		StrataScriptNavPathStatus_Invalid = 4   /* Bad arguments (reported), or the scene plays without navigation */
	} StrataScriptNavPathStatus;

	/* Where a navigation agent is on its way (StrataScriptNavAgentState::Status). */
	typedef enum StrataScriptNavAgentStatus
	{
		StrataScriptNavAgentStatus_Idle = 0,    /* No destination */
		StrataScriptNavAgentStatus_Pending = 1, /* Planning, or waiting for the navigation mesh (not loaded yet, or the agent is off it) */
		StrataScriptNavAgentStatus_Moving = 2,
		StrataScriptNavAgentStatus_Arrived = 3, /* Within its StoppingDistance of the destination; it holds there */
		StrataScriptNavAgentStatus_NoPath = 4,  /* The destination cannot be reached (it walked as near as it could), or it got stuck */
		StrataScriptNavAgentStatus_Stopped = 5, /* NavAgentStop: it brakes and holds, keeping the destination until NavAgentResume */
		StrataScriptNavAgentStatus_Waiting = 6  /* In front of a shut door that is the only way (NavAgentGetDoor); it walks on by itself once a way opens */
	} StrataScriptNavAgentStatus;

	/* Bits of StrataScriptNavAgentState::Flags. */
	typedef enum StrataScriptNavAgentFlags
	{
		StrataScriptNavAgentFlag_HasDestination = 1 /* It was given a destination (or follows its Target); other bits are 0 */
	} StrataScriptNavAgentFlags;

	/* A navigation agent as of the last fixed step (NavAgentGetState). Its layout is frozen for the ABI version, as
	 * StrataScriptJointState's. Velocity is the velocity the crowd steers it with (m/s, world space; for Character Controller
	 * agents what the controller is asked to walk, which a wall can hold the body back from), DesiredVelocity where its path
	 * leads at its speed before avoidance and acceleration, RemainingDistance the meters along its path to the destination (0 without one
	 * or once arrived). */
	typedef struct StrataScriptNavAgentState
	{
		uint32_t Status; /* StrataScriptNavAgentStatus */
		float Velocity[3];
		float DesiredVelocity[3];
		float RemainingDistance;
		uint32_t Flags;  /* StrataScriptNavAgentFlags */
	} StrataScriptNavAgentState;

	ST_SCRIPT_DETAIL_STATIC_ASSERT(sizeof(StrataScriptNavAgentState) == 36 && offsetof(StrataScriptNavAgentState, Velocity) == 4
		&& offsetof(StrataScriptNavAgentState, DesiredVelocity) == 16 && offsetof(StrataScriptNavAgentState, RemainingDistance) == 28
		&& offsetof(StrataScriptNavAgentState, Flags) == 32, "StrataScriptNavAgentState's layout is part of the ABI");

	/*
	 * Engine services for scripts. Unless noted otherwise, functions taking a context only work while the engine is
	 * calling into the module for that context, on the engine's main thread; otherwise they fail (returning false, 0
	 * or an empty result). Failures are logged by the engine.
	 *
	 * Functions returning text or arrays copy into a caller-provided buffer: they write at most `capacity` elements and
	 * return the total number available, so the caller can retry with a larger buffer. Text is not null-terminated.
	 */
	typedef struct StrataScriptHostAPI
	{
		uint32_t StructSize; /* sizeof(StrataScriptHostAPI) as built into the engine */
		uint32_t ABIVersion;

		/* Diagnostics (callable from any thread). */
		void (*Log)(uint32_t level, StrataScriptString message);
		/* Explains the next StrataScriptResult_Exception returned to the engine. */
		void (*ReportException)(StrataScriptString message);

		/* Time. Delta times are scaled by the time scale; the elapsed time is the scene's simulation time in seconds. */
		float (*GetDeltaTime)(StrataScriptContext* context);
		float (*GetFixedDeltaTime)(StrataScriptContext* context);
		double (*GetElapsedTime)(StrataScriptContext* context);
		uint64_t (*GetFrameIndex)(StrataScriptContext* context);
		float (*GetTimeScale)(StrataScriptContext* context);
		void (*SetTimeScale)(StrataScriptContext* context, float timeScale);

		/* Entities. Destruction is deferred to the end of the frame; the entity stays valid until then. */
		StrataScriptEntityID (*CreateEntity)(StrataScriptContext* context, StrataScriptString name, StrataScriptEntityID parent);
		void (*DestroyEntity)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*IsEntityValid)(StrataScriptContext* context, StrataScriptEntityID entity);
		StrataScriptEntityID (*FindEntityByName)(StrataScriptContext* context, StrataScriptString name);
		uint32_t (*FindEntitiesByTag)(StrataScriptContext* context, StrataScriptString tag, StrataScriptEntityID* outEntities, uint32_t capacity);
		uint64_t (*GetEntityName)(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity);
		bool (*SetEntityName)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString name);
		/* An empty tag removes the Tag component. */
		uint64_t (*GetEntityTag)(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity);
		bool (*SetEntityTag)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString tag);
		bool (*IsEntityActive)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*IsEntityActiveInHierarchy)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*SetEntityActive)(StrataScriptContext* context, StrataScriptEntityID entity, bool active);
		StrataScriptEntityID (*GetParent)(StrataScriptContext* context, StrataScriptEntityID entity);
		/* A null parent makes the entity a root. */
		bool (*SetParent)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptEntityID parent, bool keepWorldTransform);
		uint32_t (*GetChildren)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptEntityID* outChildren, uint32_t capacity);

		/*
		 * Components, by registered component name ("Transform", "Camera", ...) and property name, case-insensitive.
		 * For String properties GetProperty copies the text into stringBuffer (at most stringCapacity bytes) and sets
		 * outValue->As.String to { stringBuffer, full size }.
		 */
		bool (*HasComponent)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component);
		bool (*AddComponent)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component);
		bool (*RemoveComponent)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component);
		bool (*GetProperty)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component, StrataScriptString property,
			StrataScriptValue* outValue, char* stringBuffer, uint64_t stringCapacity);
		bool (*SetProperty)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component, StrataScriptString property,
			const StrataScriptValue* value);

		/* Transform fast paths. `parts` selects what Set* writes (StrataScriptTransformPart mask). */
		bool (*GetTransform)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform);
		bool (*SetTransform)(StrataScriptContext* context, StrataScriptEntityID entity, const StrataScriptTransform* transform, uint32_t parts);
		bool (*GetWorldTransform)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform);
		bool (*SetWorldTransform)(StrataScriptContext* context, StrataScriptEntityID entity, const StrataScriptTransform* transform, uint32_t parts);

		/* Scene queries and prefab/model instantiation. Instantiate returns the root entity of the created hierarchy;
		 * transform (optional) becomes the root's local transform. It never waits for loading: for an asset that is not
		 * loaded yet it starts the load and returns 0 (IsAssetLoaded tells when to try again). */
		StrataScriptEntityID (*GetPrimaryCamera)(StrataScriptContext* context);
		uint32_t (*GetRootEntities)(StrataScriptContext* context, StrataScriptEntityID* outEntities, uint32_t capacity);
		StrataScriptEntityID (*Instantiate)(StrataScriptContext* context, StrataScriptAssetHandle asset, StrataScriptEntityID parent,
			const StrataScriptTransform* transform);

		/* Assets, by path relative to the project's asset directory. RequestAssetLoad starts loading an asset and keeps it
		 * loaded while the scene plays (see ReleaseAsset). */
		StrataScriptAssetHandle (*FindAsset)(StrataScriptContext* context, StrataScriptString path);
		bool (*IsAssetLoaded)(StrataScriptContext* context, StrataScriptAssetHandle asset);
		bool (*RequestAssetLoad)(StrataScriptContext* context, StrataScriptAssetHandle asset);

		/* Scripts on entities, by class name. GetScriptInstance returns an instance created by this module (or null);
		 * AddScript creates the instance immediately, its OnCreate runs before its first update. */
		StrataScriptInstance (*GetScriptInstance)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className);
		bool (*HasScript)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className);
		bool (*AddScript)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className);
		bool (*RemoveScript)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className);

		/* Input. Key and mouse button codes match the engine's (GLFW values). Positions are in viewport pixels. */
		bool (*IsKeyDown)(StrataScriptContext* context, uint32_t key);
		bool (*IsKeyPressed)(StrataScriptContext* context, uint32_t key);
		bool (*IsKeyReleased)(StrataScriptContext* context, uint32_t key);
		bool (*IsMouseButtonDown)(StrataScriptContext* context, uint32_t button);
		bool (*IsMouseButtonPressed)(StrataScriptContext* context, uint32_t button);
		bool (*IsMouseButtonReleased)(StrataScriptContext* context, uint32_t button);
		void (*GetMousePosition)(StrataScriptContext* context, float outPosition[2]);
		void (*GetMouseDelta)(StrataScriptContext* context, float outDelta[2]);
		void (*GetScrollDelta)(StrataScriptContext* context, float outDelta[2]);

		/*
		 * Physics bodies (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). A body is an
		 * active entity with a RigidBody component and colliders; the functions fail for other entities. Vectors are in
		 * world space, angular values in radians. Velocities can be read from any body, but only dynamic bodies accept
		 * velocities, forces and impulses. Forces and torques act during the next fixed step, impulses change the velocity
		 * at once. A transform written through SetTransform/SetWorldTransform moves the body at the next fixed step;
		 * Teleport moves it (and its entity) at once, keeping its velocities, so queries see it there right away.
		 */
		bool (*GetLinearVelocity)(StrataScriptContext* context, StrataScriptEntityID entity, float outVelocity[3]);
		bool (*SetLinearVelocity)(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3]);
		bool (*GetAngularVelocity)(StrataScriptContext* context, StrataScriptEntityID entity, float outVelocity[3]);
		bool (*SetAngularVelocity)(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3]);
		bool (*AddForce)(StrataScriptContext* context, StrataScriptEntityID entity, const float force[3]);
		bool (*AddForceAtPosition)(StrataScriptContext* context, StrataScriptEntityID entity, const float force[3], const float worldPosition[3]);
		bool (*AddImpulse)(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3]);
		bool (*AddImpulseAtPosition)(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3], const float worldPosition[3]);
		bool (*AddTorque)(StrataScriptContext* context, StrataScriptEntityID entity, const float torque[3]);
		bool (*AddAngularImpulse)(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3]);
		/* rotation: x, y, z, w (normalized by the engine). */
		bool (*Teleport)(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3], const float rotation[4]);

		/*
		 * Physics queries, against the bodies as of the last fixed step (or Teleport). layerMask selects RigidBody layers
		 * (bit n: layer n; 0xFFFFFFFF: every layer). Triggers are skipped unless includeTriggers is set. Rays: the direction
		 * need not be normalized, maxDistance must be positive (infinity is clamped to 1e5), ignoreEntity is skipped (0 or
		 * an entity that does not exist: none), and a ray starting inside a convex collider does not hit it. Results name
		 * the entity owning the body (a RigidBody entity, also for colliders on its descendants).
		 */
		/* The closest hit; false if nothing is hit. outHit may be null. */
		bool (*Raycast)(StrataScriptContext* context, const float origin[3], const float direction[3], float maxDistance, uint32_t layerMask,
			StrataScriptEntityID ignoreEntity, bool includeTriggers, StrataScriptRaycastHit* outHit);
		/* The closest hit on every body along the ray, sorted by distance. */
		uint32_t (*RaycastAll)(StrataScriptContext* context, const float origin[3], const float direction[3], float maxDistance, uint32_t layerMask,
			StrataScriptEntityID ignoreEntity, bool includeTriggers, StrataScriptRaycastHit* outHits, uint32_t capacity);
		/* The entities whose bodies overlap a sphere or an oriented box (rotation x, y, z, w), in a deterministic order. */
		uint32_t (*OverlapSphere)(StrataScriptContext* context, const float center[3], float radius, uint32_t layerMask, bool includeTriggers,
			StrataScriptEntityID* outEntities, uint32_t capacity);
		uint32_t (*OverlapBox)(StrataScriptContext* context, const float center[3], const float halfExtents[3], const float rotation[4], uint32_t layerMask,
			bool includeTriggers, StrataScriptEntityID* outEntities, uint32_t capacity);

		/*
		 * Audio (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Sources are entities
		 * with an AudioSource component, which holds the clip, volume, pitch, looping and 3D settings. The functions fail
		 * (false, 0) while the scene plays without audio, for entities without an AudioSource component or inactive ones,
		 * and for clips that are not audio clips. AudioPlay starts the clip or resumes it (a clip that is still loading
		 * starts once it is ready); AudioPause keeps the position, AudioStop rewinds; AudioIsPlaying is also true while the
		 * start waits for the clip or the scene is paused. Positions are in seconds.
		 */
		bool (*AudioPlay)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*AudioPause)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*AudioStop)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*AudioIsPlaying)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*AudioSeek)(StrataScriptContext* context, StrataScriptEntityID entity, float seconds);
		float (*AudioGetPlaybackPosition)(StrataScriptContext* context, StrataScriptEntityID entity);
		/* Sounds that belong to no entity: they pause and stop with the scene. Without spatialization, or at a world position.
		 * volume >= 0 and pitch > 0 (1: the clip's own). A clip that takes longer than a quarter second to load is dropped. */
		bool (*AudioPlayOneShot)(StrataScriptContext* context, StrataScriptAssetHandle clip, float volume, float pitch);
		bool (*AudioPlayOneShotAt)(StrataScriptContext* context, StrataScriptAssetHandle clip, const float position[3], float volume, float pitch);
		/* The engine-wide master volume (1: unchanged; negative values count as 0). It outlives the scene, like a game's
		 * sound option; the editor restores its own when play mode stops. */
		void (*AudioSetMasterVolume)(StrataScriptContext* context, float volume);
		float (*AudioGetMasterVolume)(StrataScriptContext* context);

		/*
		 * Game flow (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Both are requests
		 * honored once the current frame's update is done (scripts keep running until then); quitting wins over loading and
		 * later requests replace earlier ones. QuitGame ends the game with an exit code: an exported game exits with it, the
		 * editor stops play mode. LoadScene replaces the running scene with a scene asset (every entity of the current scene
		 * goes away), or restarts the running scene for the null handle; it fails for assets that are not scenes. The scene
		 * and everything it uses load in the background while the running scene goes on (GetSceneLoadProgress); it replaces
		 * the running scene once all of it is in.
		 */
		void (*QuitGame)(StrataScriptContext* context, int32_t exitCode);
		bool (*LoadScene)(StrataScriptContext* context, StrataScriptAssetHandle scene);

		/*
		 * Asset residency (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). An asset the
		 * playing scene requested with RequestAssetLoad stays loaded (pinned: never evicted to meet memory budgets) until
		 * ReleaseAsset or the end of play; requests do not add up, one release ends the scene's claim. ReleaseAsset returns
		 * false when the scene holds no request for the asset (never requested, or released already).
		 */
		bool (*ReleaseAsset)(StrataScriptContext* context, StrataScriptAssetHandle asset);

		/*
		 * Scene streaming (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use).
		 * LoadSceneAdditive loads a scene asset into the playing scene next to what it holds (a sub-scene) and returns the
		 * sub-scene's ID (0 when it cannot start: not a scene asset). The asset and everything it uses load in the background;
		 * then its entities are created over the following frames (a bounded number per frame), keeping the IDs they have in
		 * the asset (a sub-scene whose IDs the scene has already fails: loading one twice). UnloadSubScene removes a sub-scene:
		 * it cancels its load or destroys its entities with their descendants (at the end of the frame, like DestroyEntity);
		 * false for an unknown ID. IsSubSceneLoaded is true once every entity of the sub-scene exists.
		 */
		uint64_t (*LoadSceneAdditive)(StrataScriptContext* context, StrataScriptAssetHandle scene);
		bool (*UnloadSubScene)(StrataScriptContext* context, uint64_t subScene);
		bool (*IsSubSceneLoaded)(StrataScriptContext* context, uint64_t subScene);
		/* How far the scene LoadScene asked for has loaded, in [0, 1] (a loading bar), or -1 while no switch is under way. */
		float (*GetSceneLoadProgress)(StrataScriptContext* context);
		/* The share of the stored bytes of the asset and everything it uses (its dependency closure) that has loaded, in
		 * [0, 1]: at 1 an instance of a prefab draws complete in its first frame. The first call loads the closure and keeps it
		 * loaded while the scene plays, like RequestAssetLoad (ReleaseAsset ends it). -1 for an asset that does not exist. */
		float (*GetAssetLoadProgress)(StrataScriptContext* context, StrataScriptAssetHandle asset);
		/* Instantiates a prefab or model `count` times, each root placed by a local transform (16 floats per instance, a
		 * column-major 4x4 matrix of a translation, rotation and scale, relative to `parent`, or the world for 0). Writes the
		 * root entities to outEntities (room for `count`) and returns how many it created: `count`, or 0 when it created none
		 * (a degenerate transform, an asset that is not loaded yet - its load starts, as for Instantiate - or a scene too
		 * full). */
		uint32_t (*InstantiateMany)(StrataScriptContext* context, StrataScriptAssetHandle asset, uint32_t count, const float* transforms,
			StrataScriptEntityID parent, StrataScriptEntityID* outEntities);

		/*
		 * Animators (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). An animator is an
		 * entity with an Animator component. The functions fail (false, 0, empty) while the scene plays without animation,
		 * for entities without an Animator component, for states and parameters its controller does not have (or of another
		 * type), and for joints its skeleton does not have. Commands given while the controller still loads apply once it is
		 * loaded. AnimatorPlay jumps to a state, AnimatorCrossFade blends to it over `seconds`; AnimatorPlayClip plays an
		 * animation clip without the controller's transitions until a state is played again. A trigger stays set until a
		 * transition consumes it or AnimatorResetTrigger clears it. The speed is the Animator component's (|speed| <= 100).
		 */
		bool (*AnimatorPlay)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString state);
		bool (*AnimatorPlayClip)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptAssetHandle clip);
		bool (*AnimatorCrossFade)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString state, float seconds);
		bool (*AnimatorSetFloat)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, float value);
		bool (*AnimatorSetBool)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, bool value);
		bool (*AnimatorSetTrigger)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter);
		bool (*AnimatorResetTrigger)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter);
		bool (*AnimatorSetSpeed)(StrataScriptContext* context, StrataScriptEntityID entity, float speed);
		/* The name of the state the animator is in (empty while it plays a clip directly or before it plays), copied like
		 * GetEntityName. */
		uint64_t (*AnimatorGetCurrentState)(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity);
		/* The current state's time over its clip's duration, counting loops. */
		float (*AnimatorGetNormalizedTime)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*AnimatorIsInTransition)(StrataScriptContext* context, StrataScriptEntityID entity);
		/* A joint's world transform in the animator's current pose (false before the animator has a pose). */
		bool (*AnimatorGetJointTransform)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString joint,
			StrataScriptTransform* outTransform);

		/*
		 * Character controllers (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). A
		 * controller is an active entity with an enabled CharacterController component and no RigidBody; the functions fail
		 * for other entities, for non-finite values and while the scene plays without physics. What they set takes effect at
		 * the next fixed step. CharacterMove sets the velocity (meters per second, world space) the character walks with
		 * until the next call: the horizontal part moves it along the ground, the vertical part counts only while its
		 * GravityScale is 0. CharacterJump makes it move up at `speed` meters per second at its next fixed step, on the ground
		 * or not. CharacterTeleport moves it and its entity to a world position at once (its feet: the entity's origin),
		 * keeping its walk velocity and dropping its vertical velocity. CharacterGetState reads it after its last fixed step.
		 */
		bool (*CharacterMove)(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3]);
		bool (*CharacterJump)(StrataScriptContext* context, StrataScriptEntityID entity, float speed);
		bool (*CharacterTeleport)(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3]);
		bool (*CharacterGetState)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptCharacterState* outState);

		/*
		 * Gamepads (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Gamepads are numbered
		 * 0 to 3; buttons (0 to 14) and axes (0 to 5) follow the GLFW gamepad mapping, an Xbox-style layout (the SDK's
		 * GamepadButton and GamepadAxis). Sticks range from -1 to 1 with +X right and +Y up, triggers from 0 (released) to 1;
		 * the values are the device's, without a dead zone (the SDK applies one). Like keys, buttons and axes report nothing
		 * from the device while the game has no input focus (simulated input still comes through).
		 */
		bool (*IsGamepadConnected)(StrataScriptContext* context, uint32_t gamepad);
		bool (*IsGamepadButtonDown)(StrataScriptContext* context, uint32_t gamepad, uint32_t button);
		bool (*IsGamepadButtonPressed)(StrataScriptContext* context, uint32_t gamepad, uint32_t button);
		bool (*IsGamepadButtonReleased)(StrataScriptContext* context, uint32_t gamepad, uint32_t button);
		float (*GetGamepadAxis)(StrataScriptContext* context, uint32_t gamepad, uint32_t axis);

		/*
		 * The cursor (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): a
		 * StrataScriptCursorMode. It applies while the game has the input: in the editor while the game view has the focus
		 * (Shift+F1 frees the cursor, clicking the game view takes it again, stopping play restores Normal).
		 */
		void (*SetCursorMode)(StrataScriptContext* context, uint32_t mode);
		uint32_t (*GetCursorMode)(StrataScriptContext* context);

		/*
		 * The game's window (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Requests are
		 * checked at once and applied after the frame: a shipped game changes its window, the editor's play mode records them
		 * (editor.status, a notice in the game view) without touching the editor's window, a headless game accepts them.
		 * SetWindowMode takes a StrataScriptWindowMode; SetResolution 1 to 16384 pixels per side. GetWindowSize reports the
		 * pixels the game renders into now (the window's framebuffer, the editor's game view).
		 */
		bool (*SetWindowMode)(StrataScriptContext* context, uint32_t mode);
		bool (*SetResolution)(StrataScriptContext* context, uint32_t width, uint32_t height);
		bool (*SetVSync)(StrataScriptContext* context, bool enabled);
		bool (*GetWindowSize)(StrataScriptContext* context, uint32_t outSize[2]);

		/*
		 * Save files (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): named byte blobs
		 * in the game's save directory (a shipped game: <user data>/<Game>/Saves; the editor: <project>/.strata/Saves). Names
		 * are 1 to 64 ASCII letters, digits, spaces, '-', '_' and '.' (not at the start or end), without "..": the engine
		 * refuses others, so no name reaches another directory. Writes replace the file atomically (at most 64 MiB). The calls
		 * read and write the disk before they return: keep saves small. ReadSaveFile copies at most `capacity` bytes and
		 * reports the file's size in outSize (false for a file that does not exist); ListSaveFiles copies the names, sorted
		 * and each followed by '\n', following the text buffer protocol.
		 */
		bool (*WriteSaveFile)(StrataScriptContext* context, StrataScriptString name, const void* data, uint64_t size);
		bool (*ReadSaveFile)(StrataScriptContext* context, StrataScriptString name, void* buffer, uint64_t capacity, uint64_t* outSize);
		bool (*DeleteSaveFile)(StrataScriptContext* context, StrataScriptString name);
		uint64_t (*ListSaveFiles)(StrataScriptContext* context, char* buffer, uint64_t capacity);

		/*
		 * Collision layers (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Bodies and
		 * character controllers are on one of the layers 0 to 31 and collide only when the playing scene's layer matrix (its
		 * copy of the project's collision layers, which the editor's Project Settings edit) lets their layers collide.
		 * PhysicsSetLayersCollide changes the playing scene's matrix (symmetric; a layer may be paired with itself); physics
		 * applies it before its next step and wakes resting bodies. It lasts while the scene plays (the next scene starts with
		 * the project's matrix again) and fails for layers outside 0 to 31. PhysicsGetLayersCollide reads the matrix (false
		 * outside the range). PhysicsGetLayerIndex finds a layer by its name (ignoring case; "Layer <index>" names a layer
		 * without a name of its own): its index, or -1 when the project has no such layer.
		 */
		bool (*PhysicsSetLayersCollide)(StrataScriptContext* context, uint32_t layerA, uint32_t layerB, bool collide);
		bool (*PhysicsGetLayersCollide)(StrataScriptContext* context, uint32_t layerA, uint32_t layerB);
		int32_t (*PhysicsGetLayerIndex)(StrataScriptContext* context, StrataScriptString name);

		/*
		 * The game UI (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). Elements are
		 * entities with UI components; each function fails (false, 0, empty text) for an entity without the component it
		 * needs: text a UIText, the image a UIImage, the color a UIImage (its tint) or else a UIText, interactable a
		 * UISelectable, the value a UISlider (clamped and snapped like input) or a UIToggle (0 or 1; switching one on switches
		 * the others of its group off). Values set here raise no OnUIValueChanged: the callbacks report the player's input.
		 * UIGetText follows the text buffer protocol; colors are display (sRGB) RGBA from 0 to 1. UISetFocus focuses an
		 * interactable selectable shown on a canvas that receives input (0 clears the focus). The pointer and the actions
		 * (StrataScriptUIAction: Submit, Cancel, Up, Down, Left, Right, the input actions of the map UI) are those of the UI's
		 * latest update, which runs before the scripts' OnUpdate.
		 */
		uint64_t (*UIGetText)(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity);
		bool (*UISetText)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString text);
		StrataScriptAssetHandle (*UIGetImage)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*UISetImage)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptAssetHandle texture);
		bool (*UIGetColor)(StrataScriptContext* context, StrataScriptEntityID entity, float outColor[4]);
		bool (*UISetColor)(StrataScriptContext* context, StrataScriptEntityID entity, const float color[4]);
		bool (*UIIsInteractable)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*UISetInteractable)(StrataScriptContext* context, StrataScriptEntityID entity, bool interactable);
		float (*UIGetValue)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*UISetValue)(StrataScriptContext* context, StrataScriptEntityID entity, float value);
		StrataScriptEntityID (*UIGetFocus)(StrataScriptContext* context);
		bool (*UISetFocus)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*UIIsPointerOverUI)(StrataScriptContext* context);
		bool (*UIIsActionPressed)(StrataScriptContext* context, uint32_t action);
		bool (*UIIsActionDown)(StrataScriptContext* context, uint32_t action);
		/*
		 * Unscaled time (same block): GetUnscaledDeltaTime is the frame's duration before the time scale (menus and fades
		 * that go on at time scale 0), GetRealTime the sum of those since the scene started playing, in seconds.
		 * GetTypedText copies the text typed during the frame (UTF-8, at most 1,024 bytes, the text buffer protocol).
		 */
		float (*GetUnscaledDeltaTime)(StrataScriptContext* context);
		double (*GetRealTime)(StrataScriptContext* context);
		uint64_t (*GetTypedText)(StrataScriptContext* context, char* buffer, uint64_t capacity);

		/*
		 * World streaming (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use), in a scene
		 * that is a world's persistent scene (its first active World component names a World asset); in other scenes every
		 * call fails and is reported once. Positions are three floats (x, y, z), radii finite and at least 0.
		 * WorldRequestCellsAround streams the cells within the radius of the position on every enabled layer, before the
		 * sources' cells, until WorldReleaseCells or the scene stops: a request ID, 0 on failure (prefetch before a teleport
		 * or a spawn, then poll WorldIsLoadedAround). WorldIsLoadedAround tells whether every existing cell of every enabled
		 * layer within the radius is loaded. WorldSetLayerEnabled turns a layer on or off by name (a disabled layer's cells
		 * unload; false for a name the world does not have); WorldIsLayerEnabled answers 1, 0, or -1 for an unknown layer.
		 */
		uint64_t (*WorldRequestCellsAround)(StrataScriptContext* context, const float* position, float radius);
		bool (*WorldReleaseCells)(StrataScriptContext* context, uint64_t request);
		bool (*WorldIsLoadedAround)(StrataScriptContext* context, const float* position, float radius);
		bool (*WorldSetLayerEnabled)(StrataScriptContext* context, StrataScriptString layer, bool enabled);
		int32_t (*WorldIsLayerEnabled)(StrataScriptContext* context, StrataScriptString layer);

		/*
		 * Input actions (added after the initial set of ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): the project's
		 * named controls, which the players may rebind. An action is named "<Map>/<Action>", or by its bare name when no other
		 * map has an action of that name (ignoring case); unknown and ambiguous names fail and are reported. The state is that
		 * of the current input frame: Down, Pressed (down from this frame on) and Released (up from this frame on).
		 * InputGetActionValue writes (x, y): a Button's x is 1 while down, an Axis' x is its value (-1 to 1), a Vector2 is the
		 * vector (+Y up); zeros on failure. A disabled map's actions read as up from the next input frame, which reports the
		 * release of those held when it was disabled; InputIsActionMapEnabled answers 1, 0, or -1 for an unknown map.
		 * InputGetActionBindings copies the bindings the action uses (the players' when they replaced the
		 * project's), each followed by '\n' (the text buffer protocol); InputSetActionBindings replaces them for the players
		 * from the next input frame on, given as bindings each followed by '\n' (the last one's may be left out; empty text
		 * unbinds the action), and refuses the whole list, changing nothing, when one is no binding, one the action's kind
		 * cannot use, or there are more than 8. InputResetActionBindings restores the project's bindings of an action, or of
		 * every action for an empty name. InputSaveBindings writes the players' bindings into the game's save directory (the
		 * engine's file, outside the save files), from which the program running the game reads them when the game starts.
		 */
		bool (*InputIsActionDown)(StrataScriptContext* context, StrataScriptString action);
		bool (*InputIsActionPressed)(StrataScriptContext* context, StrataScriptString action);
		bool (*InputIsActionReleased)(StrataScriptContext* context, StrataScriptString action);
		bool (*InputGetActionValue)(StrataScriptContext* context, StrataScriptString action, float outValue[2]);
		bool (*InputSetActionMapEnabled)(StrataScriptContext* context, StrataScriptString map, bool enabled);
		int32_t (*InputIsActionMapEnabled)(StrataScriptContext* context, StrataScriptString map);
		uint64_t (*InputGetActionBindings)(StrataScriptContext* context, StrataScriptString action, char* buffer, uint64_t capacity);
		bool (*InputSetActionBindings)(StrataScriptContext* context, StrataScriptString action, StrataScriptString bindings);
		bool (*InputResetActionBindings)(StrataScriptContext* context, StrataScriptString action);
		bool (*InputSaveBindings)(StrataScriptContext* context);

		/*
		 * Binding capture (added after InputSaveBindings, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use), a rebinding
		 * menu's "press a control". InputBeginBindingCapture listens for the next control the player presses on the devices
		 * given (StrataScriptInputDevices bits; none, or bits it does not know, fail and are reported): a key, a mouse button,
		 * a gamepad button, or a stick or trigger pushed beyond half its range. While it listens every action reads as up, and
		 * the control captured reads as up for actions until it is let go, so the press triggers no action (and a left mouse
		 * button captured presses no UI widget; the device reads report it as any press). There is one
		 * capture: a later one (the scripts' or the editor's) replaces it. InputPollBindingCapture copies the captured
		 * binding's text (the text buffer protocol), after which the capture is over: 0 while it listens, after it was
		 * cancelled or replaced, or when none runs; a buffer too small for it gets nothing and keeps it for the next call.
		 * InputCancelBindingCapture ends the scripts' capture (false when it was not listening). Play stopping cancels it.
		 */
		bool (*InputBeginBindingCapture)(StrataScriptContext* context, uint32_t devices);
		uint64_t (*InputPollBindingCapture)(StrataScriptContext* context, char* buffer, uint64_t capacity);
		bool (*InputCancelBindingCapture)(StrataScriptContext* context);

		/*
		 * Graphics options (added after InputCancelBindingCapture, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): the
		 * players' choice of rendering quality, a game's options menu. The options are the fields of the project's Graphics
		 * Quality settings (the section Renderer.Quality) by name, ignoring case: "Preset" (Low, Medium, High, Ultra,
		 * Custom) first, then a row per costly setting, so options a later engine adds reach scripts without new
		 * functions. The value in effect is the project's (since 0.11.0, in an exported game whose project leaves the preset
		 * at its default: the one recommended for the player's graphics card), the player's choices over it, and over both the
		 * preset the program's command line fixes for the session (StrataRuntime --quality); renderers follow it from the next frame
		 * (a change of shadow resolution rebuilds the shadow maps once). Setting a row that follows the preset while Preset
		 * is not Custom switches it to Custom, starting from the look in effect; the players' own rows, which every preset
		 * leaves alone (AntiAliasing, MotionBlur, DepthOfField, FilmGrain, ChromaticAberration in 0.7.0; a later engine may
		 * add others), keep the preset. The player's choices last for the session:
		 * GraphicsSaveOptions writes them into the game's save directory (the engine's file, outside the save files), from
		 * which the program running the game reads them when the game starts. Options are numbered 0 to
		 * GraphicsGetOptionCount - 1 in a fixed order for the engine's run (not across engine versions: use names).
		 * GraphicsDescribeOption fills an info struct (see StrataScriptGraphicsOptionInfo); GraphicsGetOptionChoice copies
		 * the name of a Choice option's choice (the text buffer protocol; 0 for anything else). GraphicsGetOption reads
		 * the value in effect: Bool, Int, Float, or for a Choice a String with the choice's name, copied into stringBuffer
		 * (at most stringCapacity bytes) with outValue->As.String set to { stringBuffer, full size }. GraphicsSetOption
		 * takes Bool for Bool, Int for Int, Float or Int for Float, and String (a choice's name, ignoring case) for a
		 * Choice, never a number (choices are named; their order may change between engine versions, and "2048" is a
		 * name); it refuses, changing nothing, other types and values out of range. GraphicsResetOptions
		 * removes the player's choice of an option, or of every option for an empty name (Preset: the project's or the
		 * recommended quality applies again). Every function fails (0, false) when the program running the game has no graphics options.
		 */
		uint32_t (*GraphicsGetOptionCount)(StrataScriptContext* context);
		bool (*GraphicsDescribeOption)(StrataScriptContext* context, uint32_t index, StrataScriptGraphicsOptionInfo* outInfo);
		bool (*GraphicsGetOption)(StrataScriptContext* context, StrataScriptString option, StrataScriptValue* outValue, char* stringBuffer,
			uint64_t stringCapacity);
		bool (*GraphicsSetOption)(StrataScriptContext* context, StrataScriptString option, const StrataScriptValue* value);
		uint64_t (*GraphicsGetOptionChoice)(StrataScriptContext* context, uint32_t index, uint32_t choice, char* buffer, uint64_t capacity);
		bool (*GraphicsResetOptions)(StrataScriptContext* context, StrataScriptString option);
		bool (*GraphicsSaveOptions)(StrataScriptContext* context);

		/*
		 * Interpolation (added after GraphicsSaveOptions, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). While the
		 * scene interpolates (the project's Scene.Timing Interpolation, in exported games and the editor's Play and Simulate),
		 * what the fixed steps move is drawn between its pose before the latest stepping frame's steps and its pose after them,
		 * a constant one fixed step behind the scene's clock. GetStepAlpha is the fraction of the way this frame draws, from 0
		 * to 1 (1 while the scene does not interpolate, is paused or is stepped), final after the frame's fixed steps
		 * (OnLateUpdate; OnUpdate reads the previous frame's). GetDrawnTransform writes the entity's world transform as it is
		 * drawn this frame (its world transform when nothing interpolates it): cameras and effects that follow a moving body
		 * read it in OnLateUpdate. ResetInterpolation draws the entity and its descendants where they are until the next fixed
		 * step moves them again: call it after moving an entity far by setting its transform in OnFixedUpdate (Teleport and
		 * CharacterTeleport do it themselves). It fails only for an entity that does not exist.
		 */
		float (*GetStepAlpha)(StrataScriptContext* context);
		bool (*GetDrawnTransform)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform);
		bool (*ResetInterpolation)(StrataScriptContext* context, StrataScriptEntityID entity);

		/*
		 * Animator parameters of the types only animation graphs (version 2 controllers) have (added after ResetInterpolation,
		 * ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). They fail as the animator functions above do, also for version
		 * 1 controllers (values given while the controller loads wait for it) and for values that are not finite.
		 * AnimatorSetVector sets a Vector parameter; AnimatorSetID an ID parameter by its name (empty: no id).
		 * AnimatorSetTarget sets a Target parameter to a position and a rotation (x, y, z, w, normalized; null: the identity) in the
		 * space the node reading it takes (TwoBoneIK's TargetSpace: Character or World); a null position unsets the target.
		 * AnimatorSetJointTarget sets it to a joint of the animator's skeleton (one the skeleton lacks fails once the skeleton
		 * is loaded) moved by an offset in the joint's space (a null position or rotation: none).
		 */
		bool (*AnimatorSetVector)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, const float value[3]);
		bool (*AnimatorSetID)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, StrataScriptString id);
		bool (*AnimatorSetTarget)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, const float position[3],
			const float rotation[4]);
		bool (*AnimatorSetJointTarget)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, StrataScriptString joint,
			const float offsetPosition[3], const float offsetRotation[4]);

		/*
		 * Physics joints (added after AnimatorSetJointTarget, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): entities with
		 * one of the joint components ("FixedJoint", "HingeJoint", "SliderJoint", "BallJoint", "DistanceJoint", "WheelJoint",
		 * "MotorJoint"), whose fields scripts change through SetProperty (a script may drive a motor every frame: drive fields
		 * are applied in place). They fail and are reported for an entity that is no joint, and while the scene plays without
		 * physics. JointGetState fills a state struct (see StrataScriptJointState). JointBreak breaks an Active joint as if its
		 * threshold had been passed (OnJointBreak follows after the next physics update); false for a joint that is not Active.
		 * JointRepair makes a Broken joint again where its entity is now; false for a joint that is not Broken. A broken joint
		 * also comes back when it is reactivated or its component is edited beyond its drives (motor switches, speeds and
		 * forces, targets, steering, a motor joint's velocities, a distance joint's length leave it broken).
		 */
		bool (*JointGetState)(StrataScriptContext* context, StrataScriptEntityID joint, StrataScriptJointState* outState);
		bool (*JointBreak)(StrataScriptContext* context, StrataScriptEntityID joint);
		bool (*JointRepair)(StrataScriptContext* context, StrataScriptEntityID joint);

		/*
		 * Grabs (added after JointRepair, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): a dynamic body pulled by a point
		 * towards a target with a spring of 7.5 Hz, critically damped, as a mouse drags it in an editor. PhysicsGrab holds the body
		 * of `entity` (or the body a collider child stands for) by the world point (three floats), with at most maxForce
		 * newtons (0: a hundred times the body's weight; negative or not finite fails); with holdRotation the body also turns
		 * with the target's rotation. It returns the grab, or 0: for an entity that owns no dynamic body in the simulation without a
		 * report (an answer: a wall, the floor), for a bad point or force with one.
		 * PhysicsMoveGrab moves the target for the next steps: the grabbed point's place (three floats) and, with holdRotation,
		 * the body's rotation (x, y, z, w; null keeps the one given last). It returns false, without a report, once the grab
		 * ended. PhysicsReleaseGrab lets go (false when the grab had ended). A grab ends when it is released, when its body is
		 * destroyed, leaves the simulation or stops being dynamic, when play stops, and when the module is reloaded or unloaded
		 * (the instances that held it are made anew).
		 */
		uint64_t (*PhysicsGrab)(StrataScriptContext* context, StrataScriptEntityID entity, const float point[3], float maxForce, bool holdRotation);
		bool (*PhysicsMoveGrab)(StrataScriptContext* context, uint64_t grab, const float position[3], const float rotation[4]);
		bool (*PhysicsReleaseGrab)(StrataScriptContext* context, uint64_t grab);

		/*
		 * Particle effects (added after PhysicsReleaseGrab, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). The
		 * Particle* functions act on an entity's ParticleSystem component and fail and are reported for an entity
		 * without one, one whose component plays no effect (ParticleIsPlaying and ParticleIsAlive answer false for it
		 * without a report), and while the scene plays without effects; after play ended (OnDestroy when play stops)
		 * and on an entity being destroyed they fail without a report. What they change takes effect at the next fixed
		 * step. Whether an effect plays and lives is answered from the CPU's timings (durations, the longest
		 * lifetimes), so it is exact without a GPU too. ParticlePlay starts the effect, or resumes it after
		 * ParticlePause (one whose asset still loads starts once it is in); ParticleStop stops spawning, and with
		 * `clear` removes its particles at once; ParticleRestart clears it and plays from the start. ParticleEmit
		 * spawns `count` particles from the emitter of that index (-1: every one that spawns by itself), playing or
		 * not; it fails while the effect's asset loads, for an emitter the effect lacks, and while the effect is paused
		 * or its entity inactive. ParticleIsPlaying: spawning or about to (its start delay or asset load);
		 * ParticleIsAlive: also while particles live. ParticleSetParameter sets a user parameter of the effect's asset
		 * by name (four floats: a Float reads x, a Vector3 xyz, a Color rgba; a name the asset lacks fails once it is
		 * in). ParticleSetSimulationSpeed multiplies the effect's time (and its component's SimulationSpeed): at least
		 * 0, and clamped to at most 100 (the product with the component's too). EffectPlayAt plays a ParticleSystem
		 * asset once at a world position and rotation (x, y, z, w; null: the identity), scaled, without an entity:
		 * impacts, muzzle flashes. It returns the effect, or 0 (reported) for an asset that is no particle system, a
		 * bad pose or scale, or the scene's limit of effects (0 without a report after play ended); the effect ends by
		 * itself once nothing of it lives (a looping one when it is stopped) and when play stops. Effects open along
		 * +Y: a rotation from +Y to a surface's normal sprays an impact out of it. EffectStop stops it as ParticleStop
		 * does; it and EffectIsAlive return false, without a report, once the effect has ended.
		 */
		bool (*ParticlePlay)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*ParticleStop)(StrataScriptContext* context, StrataScriptEntityID entity, bool clear);
		bool (*ParticlePause)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*ParticleRestart)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*ParticleEmit)(StrataScriptContext* context, StrataScriptEntityID entity, uint32_t count, int32_t emitter);
		bool (*ParticleIsPlaying)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*ParticleIsAlive)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*ParticleSetParameter)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString name, const float value[4]);
		bool (*ParticleSetSimulationSpeed)(StrataScriptContext* context, StrataScriptEntityID entity, float speed);
		uint64_t (*EffectPlayAt)(StrataScriptContext* context, StrataScriptAssetHandle effect, const float position[3], const float rotation[4], float scale);
		bool (*EffectStop)(StrataScriptContext* context, uint64_t effect, bool clear);
		bool (*EffectIsAlive)(StrataScriptContext* context, uint64_t effect);

		/*
		 * Navigation queries (added after EffectIsAlive, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use) on the scene's
		 * navigation mesh: its NavMesh Surface's baked asset. Points are three floats in the world. They fail and are reported
		 * for null or non-finite points and while the scene plays without navigation (the engine has no navigation module);
		 * while the mesh is missing or loading they answer without a report as if nothing were walkable (NavFindPath answers
		 * NotReady, NavRaycast a hit at `from`, the others false; NavIsReadyAround says when the mesh is there).
		 * NavFindPath writes the corners of the shortest path from `from` to `to` along the mesh (both ends included, snapped to
		 * the mesh; at most 256: a longer path is cut there and is Partial), three floats each, into outPoints (at most `capacity` corners; null with capacity 0 to ask
		 * the count) and their full count into outCount, and returns a StrataScriptNavPathStatus. areaMask: bit i lets the path
		 * cross area i (all: 0xFFFFFFFF). NavFindClosestPoint writes the point of the mesh nearest `position` if it is within
		 * maxDistance of it (straight-line distance; any distance is cheap); false when there is none. NavRaycast walks the mesh in a straight line from `from` (snapped to it)
		 * toward `to`: true when it met the mesh's edge (or `from` is off the mesh: a hit there), writing where and the edge's
		 * horizontal normal (null pointers skip them); false when it got there. NavGetRandomPoint writes a random point of the mesh reachable from `center` and
		 * within `radius` of it across (the same seed gives the same point). NavIsReadyAround: whether the mesh is loaded with
		 * the tiles within `radius` of `position`.
		 */
		int32_t (*NavFindPath)(StrataScriptContext* context, const float from[3], const float to[3], uint32_t areaMask, float* outPoints, uint32_t capacity,
			uint32_t* outCount);
		bool (*NavFindClosestPoint)(StrataScriptContext* context, const float position[3], float maxDistance, float outPoint[3]);
		bool (*NavRaycast)(StrataScriptContext* context, const float from[3], const float to[3], float outPoint[3], float outNormal[3]);
		bool (*NavGetRandomPoint)(StrataScriptContext* context, const float center[3], float radius, uint32_t seed, float outPoint[3]);
		bool (*NavIsReadyAround)(StrataScriptContext* context, const float position[3], float radius);

		/*
		 * Navigation agents (added after NavIsReadyAround, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): active entities
		 * with an enabled "NavAgent" component, which the engine steers along the navigation mesh in its fixed steps. They fail and
		 * are reported for an entity that is no agent, for null or non-finite points and while the scene plays without
		 * navigation. NavAgentSetDestination sends the agent to a world point (snapped to the mesh when it is planned, within the
		 * next fixed step); its Target, when it has one, takes over again once the target moves. NavAgentStop brakes and holds it,
		 * keeping the destination; NavAgentResume walks on. NavAgentWarp moves it and its entity at once to the point of the mesh
		 * nearest `position` (false, without a report, when no mesh is near). NavAgentGetState fills a state struct.
		 * NavAgentGetPath writes the corners of the path ahead (from the agent to the destination, or as far as it is planned),
		 * three floats each, as NavFindPath does, and their full count into outCount.
		 */
		bool (*NavAgentSetDestination)(StrataScriptContext* context, StrataScriptEntityID entity, const float destination[3]);
		bool (*NavAgentStop)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*NavAgentResume)(StrataScriptContext* context, StrataScriptEntityID entity);
		bool (*NavAgentWarp)(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3]);
		bool (*NavAgentGetState)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptNavAgentState* outState);
		bool (*NavAgentGetPath)(StrataScriptContext* context, StrataScriptEntityID entity, float* outPoints, uint32_t capacity, uint32_t* outCount);

		/*
		 * What the scene runs in (added after NavAgentGetPath, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use).
		 * GetGameTitle: the game's title as its window shows it, following the buffer protocol of GetEntityName (0 when the
		 * program running the game names none). GetRunningScene: the scene asset the running scene was loaded from, which
		 * LoadScene takes to come back to it; 0 for a scene that is no asset (one the editor has not saved yet).
		 */
		uint64_t (*GetGameTitle)(StrataScriptContext* context, char* buffer, uint64_t capacity);
		StrataScriptAssetHandle (*GetRunningScene)(StrataScriptContext* context);

		/*
		 * Navigation and doors (added after GetRunningScene, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use): while the
		 * "Open" property of a "NavDoor" component is off, paths and agents go round its doorway. NavFindPathAndDoor is
		 * NavFindPath that also writes which shut door is in the way into outDoor (null to not ask): when nothing but doors keeps
		 * the path from the goal, it is Partial, ends in front of the first one and outDoor receives that entity; 0 otherwise.
		 * NavAgentGetDoor returns the shut door the agent walks up to or waits at, 0 without one; it fails as the other agent
		 * functions do.
		 */
		int32_t (*NavFindPathAndDoor)(StrataScriptContext* context, const float from[3], const float to[3], uint32_t areaMask, float* outPoints, uint32_t capacity,
			uint32_t* outCount, StrataScriptEntityID* outDoor);
		StrataScriptEntityID (*NavAgentGetDoor)(StrataScriptContext* context, StrataScriptEntityID entity);

		/*
		 * Volume groups (added after NavAgentGetDoor, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use). `group` is a
		 * StrataScriptAudioGroup; others are reported. AudioSetGroupVolume and AudioGetGroupVolume: the engine-wide volume of
		 * every sound of the group, besides the master volume and with its rules (1: unchanged; negative values count as 0).
		 * AudioPlayOneShotInGroup: AudioPlayOneShot (`position` null) or AudioPlayOneShotAt in a group; theirs is Effects.
		 */
		void (*AudioSetGroupVolume)(StrataScriptContext* context, uint32_t group, float volume);
		float (*AudioGetGroupVolume)(StrataScriptContext* context, uint32_t group);
		bool (*AudioPlayOneShotInGroup)(StrataScriptContext* context, StrataScriptAssetHandle clip, const float position[3], float volume, float pitch, uint32_t group);

		/*
		 * The game's window (added after AudioPlayOneShotInGroup, ABI version 1: check ST_SCRIPT_HAS_MEMBER before use).
		 * IsGameFocused: whether the window the game runs in has the system's focus; true for a game without a window.
		 */
		bool (*IsGameFocused)(StrataScriptContext* context);

		/* New functions are appended here (see the compatibility rules above). */
	} StrataScriptHostAPI;

	typedef struct StrataScriptFieldDesc
	{
		uint32_t StructSize;
		uint32_t Type; /* StrataScriptValueType */
		StrataScriptString Name;
		StrataScriptValue DefaultValue;
	} StrataScriptFieldDesc;

	/*
	 * A script class. Lifetime of an instance: Create, SetField for every serialized override, OnCreate, then the
	 * update callbacks every frame, OnDestroy, Destroy. Callbacks the class does not implement are null.
	 * On hot reload the engine destroys instances without OnDestroy and recreates them in the new module without
	 * OnCreate: fields are restored, then OnReload is called.
	 */
	typedef struct StrataScriptClassDesc
	{
		uint32_t StructSize;
		uint32_t FieldCount;
		StrataScriptString Name;                     /* Unique within the module */
		const StrataScriptFieldDesc* const* Fields;  /* FieldCount pointers */

		uint32_t (*Create)(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptInstance* outInstance);
		uint32_t (*Destroy)(StrataScriptInstance instance);
		/* String values returned by GetField stay valid until the next call into the module. */
		uint32_t (*GetField)(StrataScriptInstance instance, uint32_t fieldIndex, StrataScriptValue* outValue);
		uint32_t (*SetField)(StrataScriptInstance instance, uint32_t fieldIndex, const StrataScriptValue* value);

		uint32_t (*OnCreate)(StrataScriptInstance instance);
		uint32_t (*OnUpdate)(StrataScriptInstance instance, float deltaTime);
		uint32_t (*OnFixedUpdate)(StrataScriptInstance instance, float fixedDeltaTime);
		uint32_t (*OnLateUpdate)(StrataScriptInstance instance, float deltaTime);
		uint32_t (*OnDestroy)(StrataScriptInstance instance);
		uint32_t (*OnReload)(StrataScriptInstance instance);

		/*
		 * Contacts of the entity's physics body (added after the initial set of ABI version 1: the engine reads them only when
		 * StructSize covers them). They reach the scripts on the entities owning the two bodies (RigidBody entities, or
		 * colliders without one), after the fixed step that found the change: Enter when the bodies start touching, Exit when
		 * they part or one of them leaves the simulation. The trigger callbacks report contacts where either body is a
		 * trigger, the collision callbacks the others. Contacts begin only for scripts on active entities; every instance
		 * that got an Enter gets its Exit, also when its entity was deactivated meanwhile (deactivation ends its contacts).
		 */
		uint32_t (*OnCollisionEnter)(StrataScriptInstance instance, const StrataScriptCollision* collision);
		uint32_t (*OnCollisionExit)(StrataScriptInstance instance, const StrataScriptCollision* collision);
		uint32_t (*OnTriggerEnter)(StrataScriptInstance instance, const StrataScriptCollision* collision);
		uint32_t (*OnTriggerExit)(StrataScriptInstance instance, const StrataScriptCollision* collision);

		/*
		 * Events of the entity's animator (added after the initial set of ABI version 1: the engine reads it only when
		 * StructSize covers it): the playhead of the animation controller's current state passed an event, named as in the
		 * controller. Called after the animators were evaluated, in the order the events happened; the name is valid during
		 * the call.
		 */
		uint32_t (*OnAnimationEvent)(StrataScriptInstance instance, StrataScriptString name);

		/*
		 * Events of the game UI's widgets (added after the initial set of ABI version 1: the engine reads them only when
		 * StructSize covers them), from the player's input: a button clicked, a slider's or toggle's value changed (the new
		 * value; a toggle's is 0 or 1), a selectable gained or lost the focus. Each reaches the scripts on the widget's entity,
		 * then those on its event target (when it names another entity), once per instance, before the scripts' OnUpdate of
		 * the frame and in the order the inputs happened.
		 */
		uint32_t (*OnUIClick)(StrataScriptInstance instance, StrataScriptEntityID widget);
		uint32_t (*OnUIValueChanged)(StrataScriptInstance instance, StrataScriptEntityID widget, float value);
		uint32_t (*OnUIFocusChanged)(StrataScriptInstance instance, StrataScriptEntityID widget, bool focused);

		/*
		 * An input field's text was submitted (Enter, or a gamepad's Submit, while it was being edited); added after
		 * OnUIFocusChanged and read only when StructSize covers it. It reaches the scripts like the widget events above.
		 */
		uint32_t (*OnUISubmit)(StrataScriptInstance instance, StrataScriptEntityID widget);

		/*
		 * A physics joint broke (added after OnUISubmit and read only when StructSize covers it): its reaction went past its
		 * BreakForce or BreakTorque, or JointBreak broke it. It reaches the scripts of the joint's entity and of the entities
		 * owning its two bodies, once each and only on active entities, after the physics update that broke it (in joint entity
		 * order when several broke).
		 */
		uint32_t (*OnJointBreak)(StrataScriptInstance instance, const StrataScriptJointBreak* jointBreak);

		/* New callbacks are appended here. */
	} StrataScriptClassDesc;

	/*
	 * Filled by StrataScript_Load. The host sets StructSize to the size of its StrataScriptModuleAPI (the capacity of the
	 * struct it passes) and zeroes the rest. The module writes at most that many bytes and sets StructSize to the size of
	 * the struct it was built with, so a module built against a newer SDK (same ABI version, members appended) never
	 * writes past the host's struct; either side reads a member only if both sizes cover it. A module refuses a capacity
	 * that cannot hold the members of its ABI version (StrataScriptResult_ABIMismatch). The pointed-to data stays valid
	 * until Unload is called.
	 */
	typedef struct StrataScriptModuleAPI
	{
		uint32_t StructSize;
		uint32_t ABIVersion;
		StrataScriptString Name;
		uint32_t ClassCount;
		uint32_t Padding;
		const StrataScriptClassDesc* const* Classes; /* ClassCount pointers */
		/* Called once before the engine unloads the module, after every instance was destroyed. */
		uint32_t (*Unload)(void);
	} StrataScriptModuleAPI;

	typedef uint32_t (*StrataScriptGetABIVersionFunction)(void);
	typedef uint32_t (*StrataScriptLoadFunction)(const StrataScriptHostAPI* host, uint32_t hostABIVersion, StrataScriptModuleAPI* outModule);

#if defined(__cplusplus)
}
#endif
