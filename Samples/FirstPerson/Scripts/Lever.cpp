#include "Lever.h"

#include "Door.h"

#include <cmath>

using namespace Strata;

void Lever::OnCreate()
{
	if (UseSound)
		Assets::RequestLoad(UseSound);
	FindHinge();
	if (!m_HingeEntity.IsValid())
		return;
	const Joint hinge(m_HingeEntity);
	hinge.SetSpringEnabled(true);
	hinge.SetTarget(Wanted ? OnAngle : OffAngle);
	// The door starts as the lever stands.
	Switch(Wanted, false);
}

void Lever::OnReload()
{
	FindHinge();
}

void Lever::OnUpdate(float)
{
	if (!m_HingeEntity.IsValid())
		return;
	Angle = Joint(m_HingeEntity).GetAngle();
	if (!On && std::abs(Angle - OnAngle) <= ThrowAngle)
		Switch(true, true);
	else if (On && std::abs(Angle - OffAngle) <= ThrowAngle)
		Switch(false, true);
}

std::string Lever::GetPrompt() const
{
	return Wanted ? "Pull the lever back" : "Pull the lever";
}

void Lever::Use()
{
	if (!m_HingeEntity.IsValid())
		return;
	Uses++;
	Wanted = !Wanted;
	Joint(m_HingeEntity).SetTarget(Wanted ? OnAngle : OffAngle);
	if (UseSound)
		Audio::PlayOneShotAt(UseSound, GetTransform().GetWorldPosition());
}

void Lever::Restore(bool on)
{
	Wanted = on;
	if (m_HingeEntity.IsValid())
		Joint(m_HingeEntity).SetTarget(on ? OnAngle : OffAngle);
	Switch(on, false);
}

void Lever::FindHinge()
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

void Lever::Switch(bool on, bool announce)
{
	On = on;
	if (::Door* door = Door.IsValid() ? Door.GetScript<::Door>() : nullptr)
		door->SetLocked(!on);
	if (!announce)
		return;
	// The script sits on the handle; the log names the lever (the handle's parent) when it has one.
	const Entity parent = GetEntity().GetParent();
	Log::Info("FirstPerson: ", parent.IsValid() ? parent.GetName() : GetEntity().GetName(), on ? " is on" : " is off");
}

ST_SCRIPT_CLASS(Lever)
{
	ST_SCRIPT_FIELD(Hinge);
	ST_SCRIPT_FIELD(Door);
	ST_SCRIPT_FIELD(OffAngle);
	ST_SCRIPT_FIELD(OnAngle);
	ST_SCRIPT_FIELD(ThrowAngle);
	ST_SCRIPT_FIELD(On);
	ST_SCRIPT_FIELD(Wanted);
	ST_SCRIPT_FIELD(UseSound);
	ST_SCRIPT_FIELD(Angle);
	ST_SCRIPT_FIELD(Uses);
}
