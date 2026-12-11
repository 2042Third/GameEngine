#include "UI/UIInput.h"

#include "Editor/CommandJournal.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"

#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/ImGui/ImGuiPlatform.h>
#include <Strata/Input/InputNames.h>

#include <spdlog/fmt/fmt.h>

#include <array>
#include <cmath>
#include <memory>
#include <string_view>
#include <utility>

namespace Strata::UIInput
{

	namespace
	{

		// The members an event names what it is by; exactly one per event.
		constexpr std::array<const char*, 6> c_EventKinds = { "mouse", "button", "key", "wheel", "text", "wait" };

		// The ImGui modifier of each KeyModifier flag, as ImGuiPlatform queues a modifier key's state.
		struct ModifierKey
		{
			KeyModifier Modifier;
			ImGuiKey Key;
		};
		constexpr std::array<ModifierKey, 4> c_ModifierKeys = { { { KeyModifier::Ctrl, ImGuiMod_Ctrl }, { KeyModifier::Shift, ImGuiMod_Shift },
			{ KeyModifier::Alt, ImGuiMod_Alt }, { KeyModifier::Super, ImGuiMod_Super } } };

		// The key to report so that ImGui sees the one named. With macOS behaviors (ImGui's default on Apple platforms)
		// AddKeyEvent swaps Cmd and Ctrl as a platform backend reports them, so that Cmd acts as ImGui's Ctrl; a chord's
		// Ctrl is ImGui's Ctrl, the shortcut modifier a person gives with Cmd there, so its key is reported as Cmd.
		ImGuiKey ToReportedKey(ImGuiKey key, bool macBehaviors)
		{
			if (!macBehaviors)
				return key;
			switch (key)
			{
				case ImGuiMod_Ctrl: return ImGuiMod_Super;
				case ImGuiMod_Super: return ImGuiMod_Ctrl;
				case ImGuiKey_LeftCtrl: return ImGuiKey_LeftSuper;
				case ImGuiKey_RightCtrl: return ImGuiKey_RightSuper;
				case ImGuiKey_LeftSuper: return ImGuiKey_LeftCtrl;
				case ImGuiKey_RightSuper: return ImGuiKey_RightCtrl;
				default: return key;
			}
		}

		InputEvent MakeKey(ImGuiKey key, bool down)
		{
			InputEvent event;
			event.Type = InputEvent::Kind::Key;
			event.Key = key;
			event.Down = down;
			return event;
		}

		// A pair of finite numbers ([x, y]); nothing for anything else.
		std::optional<glm::vec2> ReadPair(const nlohmann::json& value)
		{
			if (!value.is_array() || value.size() != 2 || !value[0].is_number() || !value[1].is_number())
				return std::nullopt;
			const glm::vec2 pair(value[0].get<float>(), value[1].get<float>());
			if (!std::isfinite(pair.x) || !std::isfinite(pair.y))
				return std::nullopt;
			return pair;
		}

		// The events a key chord's press (down), release (up) or both make: its modifiers go down before it and up after it,
		// as a person presses them.
		void AddKeySteps(const KeyChord& chord, ImGuiKey key, std::optional<bool> down, std::vector<Step>& steps)
		{
			if (!down || *down)
			{
				Step press;
				for (const ModifierKey& modifier : c_ModifierKeys)
				{
					if (HasModifiers(chord.Modifiers, modifier.Modifier))
						press.Events.push_back(MakeKey(modifier.Key, true));
				}
				if (key != ImGuiKey_None)
					press.Events.push_back(MakeKey(key, true));
				steps.push_back(std::move(press));
			}
			if (!down || !*down)
			{
				Step release;
				if (key != ImGuiKey_None)
					release.Events.push_back(MakeKey(key, false));
				for (const ModifierKey& modifier : c_ModifierKeys)
				{
					if (HasModifiers(chord.Modifiers, modifier.Modifier))
						release.Events.push_back(MakeKey(modifier.Key, false));
				}
				steps.push_back(std::move(release));
			}
		}

		// One event of the parameters as the steps it makes; false with the reason (without the event's index).
		bool ReadEvent(const nlohmann::json& value, const glm::vec2& windowPixels, std::vector<Step>& steps, std::string& error)
		{
			if (!value.is_object())
			{
				error = "must be an object such as {\"key\": \"G\"} or {\"mouse\": [640, 360]}";
				return false;
			}
			const char* kind = nullptr;
			for (const char* name : c_EventKinds)
			{
				if (!value.contains(name))
					continue;
				if (kind)
				{
					error = fmt::format("names both '{}' and '{}': one event is one of mouse, button, key, wheel, text or wait", kind, name);
					return false;
				}
				kind = name;
			}
			if (!kind)
			{
				error = "names no event: give one of mouse, button, key, wheel, text or wait";
				return false;
			}
			const std::string_view type(kind);
			const nlohmann::json& argument = *JsonUtils::Find(value, kind);
			std::optional<bool> down;
			if (const nlohmann::json* given = JsonUtils::Find(value, "down"))
			{
				if (type != "button" && type != "key")
				{
					error = "has 'down', which only a button or a key takes";
					return false;
				}
				if (!given->is_boolean())
				{
					error = "'down' must be true (press and hold) or false (release)";
					return false;
				}
				down = given->get<bool>();
			}
			for (const auto& member : value.items())
			{
				if (member.key() != kind && member.key() != "down")
				{
					error = fmt::format("has '{}', which no event takes", member.key());
					return false;
				}
			}

			if (type == "mouse")
			{
				const std::optional<glm::vec2> position = ReadPair(argument);
				if (!position)
				{
					error = "'mouse' must be [x, y], the window's pixels from its top-left corner";
					return false;
				}
				if (position->x < 0.0f || position->y < 0.0f || position->x >= windowPixels.x || position->y >= windowPixels.y)
				{
					error = fmt::format("'mouse' [{}, {}] lies outside the window's {} x {} pixels (0 to {} and 0 to {})", position->x, position->y,
						windowPixels.x, windowPixels.y, windowPixels.x - 1.0f, windowPixels.y - 1.0f);
					return false;
				}
				InputEvent event;
				event.Type = InputEvent::Kind::MousePosition;
				event.Position = *position;
				steps.push_back({ { std::move(event) } });
				return true;
			}
			if (type == "button")
			{
				const std::optional<MouseCode> button = argument.is_string() ? InputNames::FindMouseButton(argument.get<std::string>()) : std::nullopt;
				if (!button || *button >= ImGuiMouseButton_COUNT)
				{
					error = "'button' must be Left, Right, Middle, Button3 or Button4";
					return false;
				}
				InputEvent event;
				event.Type = InputEvent::Kind::MouseButton;
				event.Button = static_cast<int>(*button);
				if (!down || *down)
				{
					event.Down = true;
					steps.push_back({ { event } });
				}
				if (!down || !*down)
				{
					event.Down = false;
					steps.push_back({ { event } });
				}
				return true;
			}
			if (type == "key")
			{
				std::string chordError;
				const std::optional<KeyChord> chord = argument.is_string() ? KeyChord::Parse(argument.get<std::string>(), &chordError) : std::nullopt;
				if (!chord || (chord->Kind != KeyChordKind::Key && chord->Kind != KeyChordKind::Modifiers) || chord->AnyModifiers)
				{
					error = fmt::format("'key' must be a key with the modifiers held around it, as editor.shortcuts' keys name them (\"G\", \"Shift+D\", "
						"\"KPEnter\", \"Ctrl\"){}", chordError.empty() ? std::string() : ": " + chordError);
					return false;
				}
				ImGuiKey key = ImGuiKey_None;
				if (chord->Kind == KeyChordKind::Key)
				{
					key = ImGuiPlatform::ToImGuiKey(chord->Key);
					if (key == ImGuiKey_None)
					{
						error = fmt::format("'key' {} is a key the editor's UI never sees", argument.get<std::string>());
						return false;
					}
				}
				AddKeySteps(*chord, key, down, steps);
				return true;
			}
			if (type == "wheel")
			{
				std::optional<glm::vec2> wheel;
				if (argument.is_number())
					wheel = glm::vec2(0.0f, argument.get<float>());
				else
					wheel = ReadPair(argument);
				if (!wheel || !std::isfinite(wheel->x) || !std::isfinite(wheel->y) || std::abs(wheel->x) > c_MaxWheel || std::abs(wheel->y) > c_MaxWheel)
				{
					error = fmt::format("'wheel' must be the vertical steps (positive: away from the person) or [horizontal, vertical], each at most {} "
						"steps either way", c_MaxWheel);
					return false;
				}
				InputEvent event;
				event.Type = InputEvent::Kind::Wheel;
				event.Position = *wheel;
				steps.push_back({ { std::move(event) } });
				return true;
			}
			if (type == "text")
			{
				if (!argument.is_string() || argument.get_ref<const std::string&>().empty())
				{
					error = "'text' must be the characters typed, a string that is not empty";
					return false;
				}
				const std::string& text = argument.get_ref<const std::string&>();
				if (text.size() > c_MaxTextBytes)
				{
					error = fmt::format("'text' holds {} bytes, more than the {} one event types", text.size(), c_MaxTextBytes);
					return false;
				}
				if (StringUtils::MakeValidUTF8(text) != text)
				{
					error = "'text' is not valid UTF-8";
					return false;
				}
				InputEvent event;
				event.Type = InputEvent::Kind::Text;
				event.Text = text;
				steps.push_back({ { std::move(event) } });
				return true;
			}
			// wait
			if (!argument.is_number_integer() || argument.get<int64_t>() < 1 || argument.get<int64_t>() > static_cast<int64_t>(c_MaxWaitFrames))
			{
				error = fmt::format("'wait' must be the frames to wait, 1 to {}", c_MaxWaitFrames);
				return false;
			}
			Step wait;
			wait.WaitFrames = static_cast<uint32_t>(argument.get<int64_t>());
			steps.push_back(std::move(wait));
			return true;
		}

		// A call in progress: its steps, given one per poll (one per frame; a wait takes its frames), then the frames after them.
		class Run
		{
		public:
			explicit Run(Script script)
				: m_Script(std::move(script)), m_FramesLeft(m_Script.FramesAfter)
			{
			}

			~Run()
			{
				RestoreCursor();
			}

			Run(const Run&) = delete;
			Run& operator=(const Run&) = delete;

			std::optional<EditorCommandResult> Poll()
			{
				m_Frames++;
				if (!ImGui::GetCurrentContext())
					return EditorCommandResult::Fail("The editor's UI stopped before the input was given");
				if (m_Next < m_Script.Steps.size())
				{
					const Step& step = m_Script.Steps[m_Next];
					if (step.WaitFrames > 0)
					{
						if (++m_Waited >= step.WaitFrames)
						{
							m_Waited = 0;
							m_Next++;
						}
						return std::nullopt;
					}
					TakeCursor();
					Apply(step);
					m_Next++;
					return std::nullopt;
				}
				if (m_FramesLeft > 0)
				{
					m_FramesLeft--;
					return std::nullopt;
				}
				RestoreCursor();
				return EditorCommandResult::Ok({ { "events", m_Script.EventCount }, { "frames", m_Frames } });
			}
		private:
			// The backend moves the system's cursor where ImGui asks (a modal move wrapping it around a view): not while the
			// pointer is an agent's, whose positions are not the cursor's. The platform's backend holds the cursor until the
			// person moves the real mouse, also after the call (a move with G goes on across calls); without it (the tests'
			// harness), the flag is held while the call runs.
			void TakeCursor()
			{
				if (ImGuiPlatform::HoldCursorForSyntheticInput() || m_CursorTaken)
					return;
				ImGuiIO& io = ImGui::GetIO();
				m_HadSetMousePos = (io.BackendFlags & ImGuiBackendFlags_HasSetMousePos) != 0;
				io.BackendFlags &= ~ImGuiBackendFlags_HasSetMousePos;
				m_CursorTaken = true;
			}

			void RestoreCursor()
			{
				if (!m_CursorTaken)
					return;
				m_CursorTaken = false;
				if (m_HadSetMousePos && ImGui::GetCurrentContext())
					ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasSetMousePos;
			}
		private:
			Script m_Script;
			size_t m_Next = 0;
			uint32_t m_Waited = 0;
			uint32_t m_FramesLeft = 0;
			uint32_t m_Frames = 0;
			bool m_CursorTaken = false;
			bool m_HadSetMousePos = false;
		};

	}

	std::optional<Script> Parse(const nlohmann::json& parameters, const glm::vec2& windowPixels, std::string& outError)
	{
		const nlohmann::json* events = parameters.is_object() ? JsonUtils::Find(parameters, "events") : nullptr;
		if (!events || !events->is_array())
		{
			outError = "Parameter 'events' must be an array of events";
			return std::nullopt;
		}
		if (events->size() > c_MaxEvents)
		{
			outError = fmt::format("Parameter 'events' holds {} events, more than the {} one call gives", events->size(), c_MaxEvents);
			return std::nullopt;
		}
		Script script;
		script.FramesAfter = c_DefaultFramesAfter;
		if (const nlohmann::json* frames = JsonUtils::Find(parameters, "frames"))
		{
			if (!frames->is_number_integer() || frames->get<int64_t>() < 0 || frames->get<int64_t>() > static_cast<int64_t>(c_MaxFramesAfter))
			{
				outError = fmt::format("Parameter 'frames' must be the frames to wait after the last event, 0 to {}", c_MaxFramesAfter);
				return std::nullopt;
			}
			script.FramesAfter = static_cast<uint32_t>(frames->get<int64_t>());
		}
		for (size_t index = 0; index < events->size(); index++)
		{
			std::string error;
			if (!ReadEvent((*events)[index], windowPixels, script.Steps, error))
			{
				outError = fmt::format("Parameter 'events': event {} {}", index, error);
				return std::nullopt;
			}
		}
		script.EventCount = events->size();
		uint64_t frames = script.FramesAfter + 1;
		for (const Step& step : script.Steps)
			frames += step.WaitFrames > 0 ? step.WaitFrames : 1;
		if (frames > c_MaxCallFrames)
		{
			outError = fmt::format("The events, their waits and the frames after them take {} frames, more than the {} one call takes (a minute "
				"at 60 frames a second): split them into several calls", frames, c_MaxCallFrames);
			return std::nullopt;
		}
		script.TotalFrames = static_cast<uint32_t>(frames);
		return script;
	}

	void Apply(const Step& step)
	{
		ImGuiIO& io = ImGui::GetIO();
		const ImVec2 scale = io.DisplayFramebufferScale;
		for (const InputEvent& event : step.Events)
		{
			switch (event.Type)
			{
				case InputEvent::Kind::MousePosition:
					// The window's pixels in ImGui's units, which are the window's (2 pixels a unit on a Retina display).
					io.AddMousePosEvent(scale.x > 0.0f ? event.Position.x / scale.x : event.Position.x, scale.y > 0.0f ? event.Position.y / scale.y : event.Position.y);
					break;
				case InputEvent::Kind::MouseButton:
					io.AddMouseButtonEvent(event.Button, event.Down);
					break;
				case InputEvent::Kind::Key:
					io.AddKeyEvent(ToReportedKey(event.Key, io.ConfigMacOSXBehaviors), event.Down);
					break;
				case InputEvent::Kind::Wheel:
					io.AddMouseWheelEvent(event.Position.x, event.Position.y);
					break;
				case InputEvent::Kind::Text:
					io.AddInputCharactersUTF8(event.Text.c_str());
					break;
			}
		}
	}

	void RegisterCommand(EditorCommandRegistry& commands, std::function<std::optional<std::string>()> checkWindow)
	{
		using namespace CommandUtils;
		const nlohmann::json pair = { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 2 }, { "maxItems", 2 } };
		nlohmann::json event = ObjectSchema({
			{ "mouse", { { "type", "array" }, { "items", { { "type", "number" }, { "minimum", 0 } } }, { "minItems", 2 }, { "maxItems", 2 },
				{ "description", "Moves the pointer to [x, y], the window's pixels from its top-left corner, 0 to width - 1 and 0 to height - 1 "
					"(editor.screenshot's region gives them)" } } },
			{ "button", StringSchema("Presses and releases a mouse button where the pointer is: Left, Right, Middle, Button3 or Button4 (with down, only "
				"presses or releases it)") },
			{ "key", StringSchema("Presses and releases a key with the modifiers named before it held around it, as editor.shortcuts' keys name them: "
				"\"G\", \"Shift+D\", \"Enter\", \"KPEnter\", \"Escape\", \"D2\" (the 2 key); modifiers alone (\"Ctrl\") are held with down: true. A key "
				"types no text: send text for the characters (a typed amount, a field's text)") },
			{ "down", BoolSchema("With button or key: true presses and holds it, false releases it (default: a press, then a release in the next "
				"frame)") },
			{ "wheel", { { "description", fmt::format("Turns the wheel: the vertical steps (positive: away from the person, which zooms in) or "
				"[horizontal, vertical], each at most {} either way", c_MaxWheel) },
				{ "oneOf", nlohmann::json::array({ { { "type", "number" } }, pair }) } } },
			{ "text", StringSchema(fmt::format("Types these characters (UTF-8, at most {} bytes) into what takes text: a field, a typed amount", c_MaxTextBytes)) },
			{ "wait", IntegerSchema(fmt::format("Frames to wait before the next event (an animation, a popup opening); a call takes at most {} "
				"frames in all", c_MaxCallFrames), 1, c_MaxWaitFrames) } });
		event["description"] = "One event: exactly one of mouse, button, key, wheel, text or wait (down only with button or key)";
		event["minProperties"] = 1;

		nlohmann::json events = { { "type", "array" }, { "items", std::move(event) }, { "maxItems", c_MaxEvents },
			{ "description", "The events, in order: each is given in a frame of its own (a press and its release in two)" } };

		auto running = std::make_shared<std::weak_ptr<Run>>();
		commands.Register(MayDefer({ "editor.uiInput",
			fmt::format("Gives the editor's own window input as a person at it gives it, to show the person an interaction in progress (a move with G "
			"running, a menu open, a drag) with editor.screenshot, or to try one end to end: pointer moves, mouse buttons, keys with "
			"modifiers, the wheel and typed text, one event per frame, through ImGui's input as the window's events reach it. Positions are "
			"the window's pixels (editor.screenshot's region and its image give them). The Scene view's keys work while the pointer is over "
			"the view: move it there first. The system's cursor and focus are left alone (nothing moves on the person's screen; a move with "
			"G does not wrap the pointer, until the person moves the real mouse over the window), but a person moving the real mouse meanwhile "
			"moves the pointer too. Records no undo by itself: what the input does (a confirmed move, a menu's command) records its own steps, "
			"and the commands the interface runs until the answer appear in the activity journal as yours (your client's name), not the "
			"person's. Answers frames after the last event (default 2), so that a screenshot after it shows the result; one call takes at most "
			"{} frames. Fails, giving nothing, for an invalid event (the error names it), while another editor.uiInput is still giving input, and "
			"in an editor without a window (--headless, --no-gpu). Returns {{events, frames}}.", c_MaxCallFrames),
			ObjectSchema({ { "events", std::move(events) },
				{ "frames", IntegerSchema(fmt::format("Frames to wait after the last event before answering (default {})", c_DefaultFramesAfter), 0,
					c_MaxFramesAfter) } }, { "events" }),
			[running, checkWindow = std::move(checkWindow)](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				if (const std::optional<std::string> reason = checkWindow())
					return EditorCommandResult::Fail(*reason);
				if (!ImGui::GetCurrentContext())
					return EditorCommandResult::Fail("The editor's UI is not running");
				const ImGuiIO& io = ImGui::GetIO();
				const glm::vec2 windowPixels(io.DisplaySize.x * io.DisplayFramebufferScale.x, io.DisplaySize.y * io.DisplayFramebufferScale.y);
				if (!(windowPixels.x >= 1.0f && windowPixels.y >= 1.0f))
					return EditorCommandResult::Fail("The editor's window has no size now (minimized): there is nothing to give input to");
				std::string error;
				std::optional<Script> script = Parse(parameters, windowPixels, error);
				if (!script)
					return EditorCommandResult::InvalidParameters(error);
				if (!running->expired())
					return EditorCommandResult::Fail("Another editor.uiInput is still giving its input: wait for its answer first");
				// What the interface does with the input is the caller's (an agent's, a script's), never the person's: the journal
				// records the interface's commands as theirs until this call answers.
				CommandJournal& journal = context.GetJournal();
				const CommandJournalEntry* caller = journal.Find(journal.GetOutermostRunningId());
				if (caller && (caller->Source == CommandSource::Automation || caller->Source == CommandSource::CommandScript))
					journal.SetInterfaceDriver(journal.GetRunningId(), CommandOrigin { caller->Source, caller->Client });
				auto run = std::make_shared<Run>(std::move(*script));
				*running = run;
				return EditorCommandResult::Defer([run](EditorContext&) { return run->Poll(); });
			}, EditorCommandKind::Session, EditorCommandResults::Session }));
	}

}
