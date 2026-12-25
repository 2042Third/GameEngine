#include "HUD.h"

#include <algorithm>

using namespace Strata;

HUD* HUD::Find(Entity field)
{
	const Entity entity = field.IsValid() ? field : Scene::FindEntityByName("HUD");
	return entity.IsValid() ? entity.GetScript<HUD>() : nullptr;
}

void HUD::OnUpdate(float deltaTime)
{
	if (m_MessageLeft <= 0.0f)
		return;
	m_MessageLeft -= deltaTime;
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
	if (Hint.IsValid())
		Hint.GetUI().SetText(text);
	if (Crosshair.IsValid())
		Crosshair.GetUI().SetColor(usable ? CrosshairUsableColor : CrosshairColor);
}

void HUD::ShowMessage(const std::string& text)
{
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
