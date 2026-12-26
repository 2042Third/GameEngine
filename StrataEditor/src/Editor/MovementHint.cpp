#include "Editor/MovementHint.h"

#include "Editor/AnimationGraphMovement.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptEngine.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <optional>
#include <string>

namespace Strata
{

	namespace
	{

		constexpr std::chrono::milliseconds c_LookInterval { 500 };

	}

	void MovementHint::Clear()
	{
		m_Findings.clear();
		m_Notification = 0;
		m_Playing = false;
	}

	void MovementHint::Update(EditorContext& context)
	{
		const uint64_t scriptLoads = context.GetScriptEngine() ? context.GetScriptEngine()->GetLoadCount() : 0;
		if (scriptLoads != m_ScriptLoads)
		{
			m_ScriptLoads = scriptLoads;
			m_Findings.clear();
		}
		if (!context.IsPlaying())
		{
			if (m_Playing && !m_Findings.empty())
				Notify(context);
			m_Playing = false;
			return;
		}
		if (!m_Playing || m_Session != context.GetPlaySession())
		{
			Clear();
			m_Playing = true;
			m_Session = context.GetPlaySession();
		}
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		if (now < m_NextLook)
			return;
		m_NextLook = now + c_LookInterval;
		Look(context);
	}

	void MovementHint::Look(EditorContext& context)
	{
		const AnimationSystem* system = context.GetActiveScene()->GetSystem<AnimationSystem>();
		m_Findings.clear();
		for (const AssetHandle handle : system ? system->FindAlwaysFacing() : std::vector<AssetHandle>())
		{
			const Ref<AnimationController> controller = AssetManager::GetAsset<AnimationController>(handle);
			if (controller && controller->GetGraphData() && AnimationGraphMovement::StepsAside(*controller->GetGraphData()))
				m_Findings.push_back(Finding { handle, controller->GetGraphData() });
		}
		if (!m_Findings.empty() && m_Notification == 0)
			Notify(context);
	}

	void MovementHint::Notify(EditorContext& context)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(m_Findings.front().Controller) : std::nullopt;
		EditorNotification notification;
		notification.Title = "The steps to the side and back never show";
		notification.Message = fmt::format("The character always turns to where it walks, so the graph '{}' never gets to play them. Its script has to move it "
			"without turning it, for example while it aims", metadata ? metadata->Name : m_Findings.front().Controller.ToString());
		notification.Graph = m_Findings.front().Controller;
		m_Notification = m_Notification != 0 ? context.GetNotifications().Replace(m_Notification, std::move(notification)) : context.GetNotifications().Post(std::move(notification));
	}

	bool MovementHint::IsShown(AssetHandle controller, const Ref<const AnimationGraphData>& graph)
	{
		const auto finding = std::find_if(m_Findings.begin(), m_Findings.end(), [controller](const Finding& item) { return item.Controller == controller; });
		if (finding == m_Findings.end() || !graph)
			return false;
		if (finding->Graph != graph)
		{
			// Another object: loaded again, or changed since it played.
			if (!(*finding->Graph == *graph))
			{
				m_Findings.erase(finding);
				return false;
			}
			finding->Graph = graph;
		}
		return true;
	}

}
