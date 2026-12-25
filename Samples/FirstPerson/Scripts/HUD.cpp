#include "HUD.h"

#include <algorithm>

using namespace Strata;

HUD* HUD::Find(Entity field)
{
	const Entity entity = field.IsValid() ? field : Scene::FindEntityByName("HUD");
	return entity.IsValid() ? entity.GetScript<HUD>() : nullptr;
}

void HUD::OnCreate()
{
	ClearSamples();
}

void HUD::OnReload()
{
	// The reload forgot how long the message still shows.
	if (Message.IsValid())
		Message.GetUI().SetText("");
	m_Cleared = true;
}

void HUD::ClearSamples()
{
	if (m_Cleared)
		return;
	m_Cleared = true;
	if (Hint.IsValid())
		Hint.GetUI().SetText("");
	if (Message.IsValid())
		Message.GetUI().SetText("");
}

void HUD::OnUpdate(float)
{
	if (m_MessageLeft <= 0.0f)
		return;
	// In real time: a message goes away behind the pause menu too.
	m_MessageLeft -= Time::GetUnscaledDeltaTime();
	if (m_MessageLeft <= 0.0f)
	{
		if (Message.IsValid())
			Message.GetUI().SetText("");
		return;
	}
	SetMessageAlpha(FadeSeconds > 0.0f ? std::min(1.0f, m_MessageLeft / FadeSeconds) : 1.0f);
}

void HUD::SetPrompt(const std::string& text, bool usable)
{
	ClearSamples();
	if (Hint.IsValid())
		Hint.GetUI().SetText(text);
	if (Crosshair.IsValid())
		Crosshair.GetUI().SetColor(usable ? CrosshairUsableColor : CrosshairColor);
}

void HUD::ShowMessage(const std::string& text)
{
	ClearSamples();
	LastMessage = text;
	m_MessageLeft = MessageSeconds;
	if (!Message.IsValid())
		return;
	Message.GetUI().SetText(text);
	SetMessageAlpha(1.0f);
}

void HUD::SetMessageAlpha(float alpha)
{
	if (!Message.IsValid())
		return;
	glm::vec4 color = Message.GetUI().GetColor();
	color.a = alpha;
	Message.GetUI().SetColor(color);
}

ST_SCRIPT_CLASS(HUD)
{
	ST_SCRIPT_FIELD(Crosshair);
	ST_SCRIPT_FIELD(Hint);
	ST_SCRIPT_FIELD(Message);
	ST_SCRIPT_FIELD(CrosshairColor);
	ST_SCRIPT_FIELD(CrosshairUsableColor);
	ST_SCRIPT_FIELD(MessageSeconds);
	ST_SCRIPT_FIELD(FadeSeconds);
	ST_SCRIPT_FIELD(LastMessage);
}
