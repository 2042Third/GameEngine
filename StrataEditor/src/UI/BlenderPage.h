#pragma once

#include "UI/EditorPanelRegistry.h"
#include "UI/SettingsPages.h"

#include <Strata/Core/Base.h>

#include <cstdint>
#include <string>

namespace Strata
{

	class EditorContext;

	// The Blender page of the Preferences dialog (the Editor.Blender section): the Blender Strata uses with its version, or why
	// there is none, the ones found on this machine, each a click away, a field for another one with the system's file picker,
	// and whether STRATA_BLENDER overrides them. Opening the page looks for them in the background; every change runs
	// blender.setProgram, which asks the program for its version before it is kept.
	class BlenderPage final : public SettingsPage
	{
	public:
		// `filePicker`: whether Browse may open the system's file picker (FileDialogs, which needs a window).
		BlenderPage(EditorContext& context, bool filePicker);

		void Draw(EditorPanelContext& context, float width) override;
	private:
		void DrawProgram(EditorPanelContext& context, float width);
		void DrawFound(EditorPanelContext& context, float width);
		void SetProgram(EditorPanelContext& context, const std::string& program);
	private:
		// What the last blender.setProgram did: it answers in a later frame, maybe after the page is gone.
		struct Change
		{
			bool Pending = false;
			std::string Error;
		};
		Ref<Change> m_Change = CreateRef<Change>();
		bool m_FilePicker = false;
		bool m_Searched = false; // This page asked for a search
		std::string m_Program;
		uint64_t m_PreferencesVersion = 0; // Of the preferences m_Program was read from (EditorPreferences::GetVersion)
	};

}
