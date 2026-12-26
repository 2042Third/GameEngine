#include "Editor/EditorNotifications.h"

#include "Editor/EditorCommands.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	uint64_t EditorNotifications::Post(EditorNotification notification)
	{
		const auto now = std::chrono::steady_clock::now();
		m_Version++;
		notification.Count = std::max<uint32_t>(notification.Count, 1);
		const auto same = std::find_if(m_Active.begin(), m_Active.end(), [&notification](const EditorNotification& active)
		{
			if (!notification.Group.empty())
				return active.Group == notification.Group;
			return active.Group.empty() && active.Level == notification.Level && active.Title == notification.Title && active.Message == notification.Message;
		});
		if (same != m_Active.end())
		{
			// Again while it shows: counted, kept longer, and pointing at the latest journal entry. One of a group shows the
			// latest of it.
			EditorNotification merged = std::move(*same);
			m_Active.erase(same);
			const uint64_t id = merged.Id;
			const uint32_t count = merged.Count + notification.Count;
			if (!notification.Group.empty())
				merged = std::move(notification);
			else if (notification.JournalEntry != 0)
				merged.JournalEntry = notification.JournalEntry;
			merged.Id = id;
			merged.Count = count;
			merged.Expires = now + GetLifetime(merged.Level);
			m_Active.push_back(std::move(merged));
			return id;
		}
		notification.Id = m_NextId++;
		notification.Expires = now + GetLifetime(notification.Level);
		m_Active.push_back(std::move(notification));
		while (m_Active.size() > c_MaxActive)
			m_Active.pop_front();
		return m_Active.back().Id;
	}

	uint64_t EditorNotifications::Replace(uint64_t id, EditorNotification notification)
	{
		const auto active = std::find_if(m_Active.begin(), m_Active.end(), [id](const EditorNotification& candidate) { return candidate.Id == id; });
		if (id == 0 || active == m_Active.end())
			return Post(std::move(notification));
		notification.Id = id;
		notification.Count = std::max<uint32_t>(notification.Count, 1);
		notification.Expires = std::chrono::steady_clock::now() + GetLifetime(notification.Level);
		*active = std::move(notification);
		m_Version++;
		return id;
	}

	void EditorNotifications::Dismiss(uint64_t id)
	{
		const size_t before = m_Active.size();
		std::erase_if(m_Active, [id](const EditorNotification& notification) { return notification.Id == id; });
		if (m_Active.size() != before)
			m_Version++;
	}

	void EditorNotifications::KeepAlive(uint64_t id, std::chrono::steady_clock::duration extra)
	{
		const auto until = std::chrono::steady_clock::now() + extra;
		for (EditorNotification& notification : m_Active)
		{
			if (notification.Id == id)
				notification.Expires = std::max(notification.Expires, until);
		}
	}

	void EditorNotifications::Expire(std::chrono::steady_clock::time_point now, bool focused)
	{
		if (!focused)
		{
			for (EditorNotification& notification : m_Active)
			{
				if (notification.WaitsForPerson)
					notification.Expires = std::max(notification.Expires, now + GetLifetime(notification.Level));
			}
		}
		const size_t before = m_Active.size();
		std::erase_if(m_Active, [now](const EditorNotification& notification) { return notification.Expires <= now; });
		if (m_Active.size() != before)
			m_Version++;
	}

	void EditorNotifications::Clear()
	{
		if (m_Active.empty())
			return;
		m_Active.clear();
		m_Version++;
	}

	std::chrono::steady_clock::duration EditorNotifications::GetLifetime(NotificationLevel level)
	{
		switch (level)
		{
			case NotificationLevel::Info:
			case NotificationLevel::Success: return c_InfoLifetime;
			case NotificationLevel::Warning: return c_WarningLifetime;
			case NotificationLevel::Error:   return c_ErrorLifetime;
		}
		return c_InfoLifetime;
	}

	void NotifyCommandOutcome(EditorNotifications& notifications, std::string_view command, const EditorCommandResult& result)
	{
		if (result.IsPending())
			return;
		EditorNotification notification;
		notification.JournalEntry = result.JournalId;
		if (!result.Success)
		{
			if (result.ErrorKind == EditorCommandError::Cancelled || result.Announced)
				return;
			notification.Level = NotificationLevel::Error;
			notification.Title = fmt::format("{} failed", command);
			notification.Message = result.Error;
		}
		else if (result.Value.is_object() && result.Value.contains("warning") && result.Value["warning"].is_string())
		{
			notification.Level = NotificationLevel::Warning;
			notification.Title = std::string(command);
			notification.Message = result.Value["warning"].get<std::string>();
		}
		else
		{
			return;
		}
		notification.ShowConsole = true;
		notifications.Post(std::move(notification));
	}

}
