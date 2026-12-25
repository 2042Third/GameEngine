#include "Door.h"

#include <algorithm>
#include <cmath>

using namespace Strata;

namespace
{
	// How far from shut (degrees) the door still counts as shut: where a pending lock takes hold.
	constexpr float c_ShutAngle = 2.0f;
	// The parts of OpenAngle from which characters fit through, and below which they no longer do (it was pushed back).
	constexpr float c_PassableFrom = 0.7f;
	constexpr float c_PassableUntil = 0.5f;
}

void Door::OnCreate()
{
	if (OpenSound)
		Assets::RequestLoad(OpenSound);
	if (LockedSound)
		Assets::RequestLoad(LockedSound);
	FindHinge();
	if (!m_HingeEntity.IsValid())
		return;
	ApplyLimits();
	const Joint hinge(m_HingeEntity);
	hinge.SetSpringEnabled(true);
	hinge.SetTarget(IsOpen && !Locked ? OpenAngle : 0.0f);
	ReadNavigation();
}

void Door::OnReload()
{
	FindHinge();
	ReadNavigation();
}

void Door::OnUpdate(float)
{
	if (!m_HingeEntity.IsValid())
		return;
	const Joint hinge(m_HingeEntity);
	Angle = hinge.GetAngle();
	if (LockPending && std::abs(Angle) <= c_ShutAngle)
	{
		LockPending = false;
		Locked = true;
		ApplyLimits();
		Log::Info("FirstPerson: ", GetEntity().GetName(), " is locked");
	}
	UpdateNavigation();
}

void Door::ReadNavigation()
{
	m_Passable = GetEntity().HasComponent("NavDoor") && GetEntity().GetProperty<bool>("NavDoor", "Open").value_or(false);
}

// Agents walk through once the door has swung out of their way, and no longer from the moment it closes.
void Door::UpdateNavigation()
{
	const float needed = std::abs(OpenAngle) * (m_Passable ? c_PassableUntil : c_PassableFrom);
	const bool passable = IsOpen && !IsLocked() && std::abs(Angle) >= needed;
	if (passable == m_Passable)
		return;
	m_Passable = passable;
	if (GetEntity().HasComponent("NavDoor"))
		GetEntity().SetProperty("NavDoor", "Open", passable);
}

std::string Door::GetPrompt() const
{
	if (IsLocked())
		return LockedPrompt.empty() ? std::string("Locked") : LockedPrompt;
	return IsOpen ? "Close the door" : "Open the door";
}

void Door::Use()
{
	Uses++;
	const glm::vec3 position = GetTransform().GetWorldPosition();
	if (IsLocked())
	{
		if (LockedSound)
			Audio::PlayOneShotAt(LockedSound, position);
		Log::Info("FirstPerson: ", GetEntity().GetName(), " is locked");
		return;
	}
	if (!m_HingeEntity.IsValid())
		return;
	IsOpen = !IsOpen;
	Joint(m_HingeEntity).SetTarget(IsOpen ? OpenAngle : 0.0f);
	if (OpenSound)
		Audio::PlayOneShotAt(OpenSound, position);
	Log::Info("FirstPerson: ", GetEntity().GetName(), IsOpen ? " opens" : " closes");
}

void Door::SetLocked(bool locked)
{
	if (!locked)
	{
		const bool wasLocked = IsLocked();
		Locked = false;
		LockPending = false;
		ApplyLimits();
		if (wasLocked)
			Log::Info("FirstPerson: ", GetEntity().GetName(), " is unlocked");
		return;
	}
	if (IsLocked())
		return;
	if (!m_HingeEntity.IsValid())
	{
		Locked = true;
		return;
	}
	// A door that is not shut swings shut first; its limits hold it once it is.
	IsOpen = false;
	Joint(m_HingeEntity).SetTarget(0.0f);
	LockPending = true;
}

void Door::Restore(bool open, bool locked)
{
	Locked = false;
	// Locked once it is shut, which it is at once unless it was saved on its way there.
	LockPending = locked;
	IsOpen = open && !locked;
	ApplyLimits();
	if (m_HingeEntity.IsValid())
		Joint(m_HingeEntity).SetTarget(IsOpen ? OpenAngle : 0.0f);
}

void Door::FindHinge()
{
	m_HingeEntity = Hinge;
	if (m_HingeEntity.IsValid())
		return;
	for (const Entity child : GetEntity().GetChildren())
	{
		if (child.HasComponent("HingeJoint"))
		{
			m_HingeEntity = child;
			return;
		}
	}
	Log::Warn("FirstPerson: ", GetEntity().GetName(), " has no HingeJoint child: set its Hinge field");
}

void Door::ApplyLimits()
{
	if (!m_HingeEntity.IsValid())
		return;
	const Joint hinge(m_HingeEntity);
	hinge.SetLimitsEnabled(true);
	if (Locked)
		hinge.SetLimits(0.0f, 0.0f);
	else
		hinge.SetLimits(std::min(0.0f, OpenAngle) - c_ShutAngle, std::max(0.0f, OpenAngle) + c_ShutAngle);
}

ST_SCRIPT_CLASS(Door)
{
	ST_SCRIPT_FIELD(Hinge);
	ST_SCRIPT_FIELD(OpenAngle);
	ST_SCRIPT_FIELD(Locked);
	ST_SCRIPT_FIELD(LockPending);
	ST_SCRIPT_FIELD(IsOpen);
	ST_SCRIPT_FIELD(LockedPrompt);
	ST_SCRIPT_FIELD(OpenSound);
	ST_SCRIPT_FIELD(LockedSound);
	ST_SCRIPT_FIELD(Angle);
	ST_SCRIPT_FIELD(Uses);
}
