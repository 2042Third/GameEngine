#ifndef STRATA_ROOMS_SLANG
#define STRATA_ROOMS_SLANG

// The scene's rooms (ReflectionProbeComponent::Room, Renderer/RoomList.h; DeveloperGuide "Rooms"): boxes the outdoor haze and
// fog do not enter. This file is the only place that decides which part of a ray is outdoors: what fades with distance through
// outdoor air walks the pieces of its ray outside all rooms (FindRooms, NextOutdoorPiece). The rooms' union counts, since
// fitted neighbors overlap in the wall between them. Layouts mirror RenderData::RoomBuffer (SceneRenderData.h); keep them in sync.

#define ST_MAX_ROOMS 32u

struct RoomData
{
	// A camera-relative point (w 1) times a row: where it lies between the box's two faces along the row's axis, -1 to 1.
	float4 RowX;
	float4 RowY;
	float4 RowZ;
};

struct RoomBuffer
{
	// x: the rooms in the list that the view's rays may cross (0 in a scene with rooms when all of them are out of view), which come first;
	// y: with those that only other rays cross, in frames that have such rays (else the same)
	uint4 RoomCounts;
	float4 ScreenBounds; // UVs of the image the rooms lie in, xy its top-left and zw its bottom-right
	RoomData Rooms[ST_MAX_ROOMS];
};
// Written only in frames whose scene has a room and haze or fog (HasRooms, Include/OutdoorAir.slang).
StructuredBuffer<RoomBuffer> u_Rooms : register(t86);

// Whether a ray from the camera through the image's UV may cross a room.
bool IsInRoomsView(float2 uv)
{
	float4 bounds = u_Rooms[0].ScreenBounds;
	return all(uv >= bounds.xy) && all(uv <= bounds.zw);
}

// Where a ray enters (x, not before its start) and leaves (y) a room, as distances along it; y <= x: it never does.
float2 GetRoomSpan(uint room, float3 start, float3 direction)
{
	RoomData box = u_Rooms[0].Rooms[room];
	float4 from = float4(start, 1.0);
	float3 origin = float3(dot(box.RowX, from), dot(box.RowY, from), dot(box.RowZ, from));
	float3 slope = float3(dot(box.RowX.xyz, direction), dot(box.RowY.xyz, direction), dot(box.RowZ.xyz, direction));
	// Parallel to two faces: far beyond both, without dividing by 0.
	slope = select(abs(slope) < float3(1.0e-12), float3(1.0e-12), slope);
	float3 low = (-1.0 - origin) / slope;
	float3 high = (1.0 - origin) / slope;
	float3 enter = min(low, high);
	float3 leave = max(low, high);
	return float2(max(max(enter.x, max(enter.y, enter.z)), 0.0), min(leave.x, min(leave.y, leave.z)));
}

// A ray being walked through the air outside the rooms, piece by piece until Position reaches End.
struct OutdoorRay
{
	float3 Start;     // Camera-relative
	float3 Direction; // Unit length
	float End;        // Its length (meters)
	float Position;   // How far along it the walk is
	uint Rooms;       // The rooms it crosses that are not behind the walk yet, a bit each
	bool Several;     // It crosses more than one room
	float2 Span;      // Where it enters and leaves the only room it crosses
};

// A ray that crosses no room, until FindRooms has looked.
OutdoorRay MakeOutdoorRay(float3 start, float3 direction, float distance)
{
	OutdoorRay ray;
	ray.Start = start;
	ray.Direction = direction;
	ray.End = distance;
	ray.Position = 0.0;
	ray.Rooms = 0u;
	ray.Several = false;
	ray.Span = float2(0.0);
	return ray;
}

// Finds the rooms a new ray crosses (one whose walk may begin past its start: Position) among the list's first.
void FindRoomsAmong(inout OutdoorRay ray, uint listed)
{
	uint count = min(listed, ST_MAX_ROOMS);
	for (uint room = 0u; room < count; room++)
	{
		float2 span = GetRoomSpan(room, ray.Start, ray.Direction);
		if (span.x <= ray.Position && span.y >= ray.End)
		{
			// All of it that is left to walk lies in this room, as what a camera in a room sees does.
			ray.Position = ray.End;
			return;
		}
		if (span.y > span.x && span.x < ray.End)
		{
			ray.Several = ray.Rooms != 0u;
			ray.Rooms |= 1u << room;
			ray.Span = span;
		}
	}
}

// For a ray from the camera.
void FindRooms(inout OutdoorRay ray)
{
	FindRoomsAmong(ray, u_Rooms[0].RoomCounts.x);
}

// For a ray from anywhere to anywhere.
void FindEveryRoom(inout OutdoorRay ray)
{
	FindRoomsAmong(ray, u_Rooms[0].RoomCounts.y);
}

// The next piece of the ray outside every room, from `from` to `to`; empty (from >= to) when there is none left. The pieces
// change continuously with the ray and the rooms, so nothing jumps where a camera steps into a room or from one into the next.
void NextOutdoorPiece(inout OutdoorRay ray, out float from, out float to)
{
	to = ray.End;
	if (!ray.Several)
	{
		// Most rays: outdoors up to the one room and past it, or all the way when there is none.
		if (ray.Rooms != 0u && ray.Span.x > ray.Position)
			to = ray.Span.x;
		else if (ray.Rooms != 0u)
		{
			ray.Position = max(ray.Position, ray.Span.y);
			ray.Rooms = 0u;
		}
		from = ray.Position;
		ray.Position = to;
		return;
	}
	// On through the rooms that hold the position, each of which may lead into another. Both ways below give the same pieces, bit
	// for bit: the last look at the rooms still ahead is over all of them, in order, from where the walk stands.
#ifdef ST_ROOMS_ONE_LOOP
	// One loop, which begins again with every room it drops, for shaders that would otherwise keep registers in memory
	// (DeveloperGuide, "Rooms").
	uint left = ray.Rooms;
	while (left != 0u)
	{
		uint room = uint(firstbitlow(left));
		left &= left - 1u;
		float2 span = GetRoomSpan(room, ray.Start, ray.Direction);
		if (span.x <= ray.Position)
		{
			ray.Position = max(ray.Position, span.y);
			ray.Rooms &= ~(1u << room);
			left = ray.Rooms;
			to = ray.End;
		}
		else
		{
			to = min(to, span.x);
		}
	}
#else
	// A loop over the rooms in one that goes on while a turn drops any.
	bool inside = true;
	while (inside)
	{
		inside = false;
		to = ray.End;
		for (uint left = ray.Rooms; left != 0u; left &= left - 1u)
		{
			uint room = uint(firstbitlow(left));
			float2 span = GetRoomSpan(room, ray.Start, ray.Direction);
			if (span.x <= ray.Position)
			{
				ray.Position = max(ray.Position, span.y);
				ray.Rooms &= ~(1u << room);
				inside = true;
			}
			else
			{
				to = min(to, span.x);
			}
		}
	}
#endif
	from = ray.Position;
	ray.Position = to;
}

#endif
