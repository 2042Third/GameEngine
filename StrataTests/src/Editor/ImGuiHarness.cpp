#include "Editor/ImGuiHarness.h"

#include "UI/EditorFonts.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Core/Layer.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Events/Event.h>
#include <Strata/Renderer/Renderer.h>

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Strata::Tests
{

	void FakeEditorHost::RequestWindowReadback(const glm::uvec4& region, WindowReadbackCallback callback)
	{
		m_State->WindowReadbacks.push_back(region);
		if (!m_State->ReadbackError.empty())
		{
			callback(ReadbackImage(), m_State->ReadbackError);
			return;
		}
		// As TextureReadbackRegion reads: a zero width or height reaches the window's edge.
		ReadbackImage image;
		image.Width = region.z > 0 ? region.z : m_State->WindowPixels.x - std::min(region.x, m_State->WindowPixels.x);
		image.Height = region.w > 0 ? region.w : m_State->WindowPixels.y - std::min(region.y, m_State->WindowPixels.y);
		image.Format = nvrhi::Format::RGBA8_UNORM;
		image.BytesPerPixel = 4;
		image.Pixels.resize(static_cast<size_t>(image.Width) * image.Height * 4);
		for (size_t pixel = 0; pixel < image.Pixels.size(); pixel += 4)
		{
			for (size_t channel = 0; channel < 4; channel++)
				image.Pixels[pixel + channel] = m_State->ReadbackColor[static_cast<glm::length_t>(channel)];
		}
		callback(image, std::string());
	}

	ImGuiHarness::ImGuiHarness(const Specification& specification)
	{
		IMGUI_CHECKVERSION();
		m_Context = ImGui::CreateContext();
		ImGui::SetCurrentContext(m_Context);
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.LogFilename = nullptr;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
		// The harness stands in for a renderer that supports ImGui's texture protocol (see HonorTextureRequests).
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
		io.ConfigDebugHighlightIdConflicts = true;
		ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
		platform.Platform_ClipboardUserData = &m_Clipboard;
		platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
		{
			*static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = text ? text : "";
		};
		platform.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char*
		{
			return static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->c_str();
		};
		io.DisplaySize = specification.DisplaySize;
		io.DeltaTime = c_DeltaTime;

		UI::ItemProbe::Clear();
		m_FontsLoaded = UI::EditorFonts::Load();
		m_ImGuiLayer.SetContentScale(specification.ContentScale);
		m_ImGuiLayer.SetStyleCallback(UI::ApplyTheme);
	}

	ImGuiHarness::~ImGuiHarness()
	{
		UI::ItemProbe::Clear();
		ImGui::DestroyContext(m_Context);
	}

	void ImGuiHarness::Frame(const std::function<void()>& draw, float deltaTime)
	{
		ImGui::GetIO().DeltaTime = deltaTime;
		ImGui::NewFrame();
		draw();
		ImGui::Render();
		HonorTextureRequests();
	}

	void ImGuiHarness::Frame(Layer& layer, float deltaTime)
	{
		layer.OnUpdate(Timestep(deltaTime));
		Frame([&layer]() { layer.OnImGuiRender(); }, deltaTime);
	}

	void ImGuiHarness::DispatchEvent(Event& event, Layer& layer)
	{
		m_ImGuiLayer.OnEvent(event);
		if (!event.Handled)
			layer.OnEvent(event);
	}

	void ImGuiHarness::MoveMouse(const ImVec2& position)
	{
		ImGui::GetIO().AddMousePosEvent(position.x, position.y);
	}

	void ImGuiHarness::SetMouseButton(ImGuiMouseButton button, bool down)
	{
		ImGui::GetIO().AddMouseButtonEvent(button, down);
	}

	void ImGuiHarness::ScrollMouse(float wheel)
	{
		ImGui::GetIO().AddMouseWheelEvent(0.0f, wheel);
	}

	void ImGuiHarness::SetKey(ImGuiKey key, bool down)
	{
		// With macOS behaviors (ImGui's default on Apple platforms) AddKeyEvent swaps Cmd and Ctrl as a platform backend
		// reports them, so that Cmd acts as ImGui's Ctrl. Tests name ImGui's keys, so report the key that becomes the one
		// named: Ctrl+A selects all on every platform.
		if (ImGui::GetIO().ConfigMacOSXBehaviors)
		{
			switch (key)
			{
				case ImGuiMod_Ctrl: key = ImGuiMod_Super; break;
				case ImGuiMod_Super: key = ImGuiMod_Ctrl; break;
				case ImGuiKey_LeftCtrl: key = ImGuiKey_LeftSuper; break;
				case ImGuiKey_RightCtrl: key = ImGuiKey_RightSuper; break;
				case ImGuiKey_LeftSuper: key = ImGuiKey_LeftCtrl; break;
				case ImGuiKey_RightSuper: key = ImGuiKey_RightCtrl; break;
				default: break;
			}
		}
		ImGui::GetIO().AddKeyEvent(key, down);
	}

	void ImGuiHarness::TypeText(std::string_view text)
	{
		ImGui::GetIO().AddInputCharactersUTF8(std::string(text).c_str());
	}

	bool ImGuiHarness::ClickItem(std::string_view probeKey, Layer& layer)
	{
		std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probeKey);
		if (!item || item->Duplicate || !item->Enabled)
			return false;
		// Hover first (ImGui decides what is hovered from the previous frame), then press and release: buttons act on the
		// release. A layout that settles a frame after what changed it (a section that opened widens the label column it
		// shares: PropertyWidgets' FitLabelColumn) moves the item while it is hovered: aim again at where it is drawn now, as a
		// person does, a few times at most.
		for (int attempt = 0; attempt < 3; attempt++)
		{
			const ImVec2 target = item->GetCenter();
			MoveMouse(target);
			Frame(layer);
			item = UI::ItemProbe::Find(probeKey);
			if (!item || item->Duplicate || !item->Enabled)
				return false;
			const ImVec2 now = item->GetCenter();
			if (std::abs(now.x - target.x) < 0.5f && std::abs(now.y - target.y) < 0.5f)
				break;
		}
		SetMouseButton(ImGuiMouseButton_Left, true);
		Frame(layer);
		SetMouseButton(ImGuiMouseButton_Left, false);
		Frame(layer);
		return true;
	}

	int ImGuiHarness::GetHoveredItemIdCount() const
	{
		return GImGui->HoveredIdPreviousFrameItemCount;
	}

	ImGuiID ImGuiHarness::GetPreviouslyHoveredId() const
	{
		return GImGui->HoveredIdPreviousFrame;
	}

	uint32_t ImGuiHarness::CountFallbackGlyphs(ImGuiWindow* window)
	{
		if (!window)
			return 0;
		// The fallback glyph of every size each font was baked at, by its texture coordinates: a glyph quad starts with the
		// top-left corner of its glyph's rectangle in the atlas.
		const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
		if (!atlas->Builder)
			return 0;
		std::vector<ImVec2> fallbacks;
		const ImStableVector<ImFontBaked, 32>& baked = atlas->Builder->BakedPool;
		for (int index = 0; index < baked.Size; index++)
		{
			const ImFontBaked& font = baked[index];
			if (font.FallbackGlyphIndex < 0 || font.FallbackGlyphIndex >= font.Glyphs.Size)
				continue;
			const ImFontGlyph& glyph = font.Glyphs[font.FallbackGlyphIndex];
			if (glyph.Visible)
				fallbacks.emplace_back(glyph.U0, glyph.V0);
		}
		return CountGlyphQuads(window, fallbacks);
	}

	uint32_t ImGuiHarness::CountGlyphs(ImGuiWindow* window, ImWchar character)
	{
		if (!window)
			return 0;
		const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
		if (!atlas->Builder)
			return 0;
		// The character's glyph in every size each font was baked at.
		std::vector<ImVec2> glyphs;
		const ImStableVector<ImFontBaked, 32>& baked = atlas->Builder->BakedPool;
		for (int index = 0; index < baked.Size; index++)
		{
			for (const ImFontGlyph& glyph : baked[index].Glyphs)
			{
				if (glyph.Codepoint == character && glyph.Visible)
					glyphs.emplace_back(glyph.U0, glyph.V0);
			}
		}
		return CountGlyphQuads(window, glyphs);
	}

	uint32_t ImGuiHarness::CountGlyphQuads(ImGuiWindow* window, const std::vector<ImVec2>& glyphCorners)
	{
		uint32_t count = 0;
		for (ImGuiWindow* candidate : GImGui->Windows)
		{
			if (!candidate->WasActive || (candidate != window && !ImGui::IsWindowChildOf(candidate, window, false, false)))
				continue;
			for (const ImDrawVert& vertex : candidate->DrawList->VtxBuffer)
			{
				for (const ImVec2& corner : glyphCorners)
				{
					if (vertex.uv.x == corner.x && vertex.uv.y == corner.y)
						count++;
				}
			}
		}
		return count;
	}

	void ImGuiHarness::HonorTextureRequests()
	{
		// What a renderer does with ImGui's texture list after Render, without the GPU: every texture is ready at once.
		for (ImTextureData* texture : ImGui::GetPlatformIO().Textures)
		{
			if (texture->Status == ImTextureStatus_WantCreate || texture->Status == ImTextureStatus_WantUpdates)
			{
				if (texture->Status == ImTextureStatus_WantCreate)
					texture->SetTexID(static_cast<ImTextureID>(texture->UniqueID) + 1);
				texture->SetStatus(ImTextureStatus_OK);
				m_TextureRequests++;
			}
			else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0)
			{
				texture->SetTexID(ImTextureID_Invalid);
				texture->SetStatus(ImTextureStatus_Destroyed);
			}
		}
	}

}
