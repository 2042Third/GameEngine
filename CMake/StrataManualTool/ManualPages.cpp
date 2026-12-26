#include "ManualPages.h"

#include "ManualFiles.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

namespace Strata::ManualTool
{

	namespace
	{

		constexpr std::string_view c_GuidesFolder = "Docs/Manual/";
		constexpr std::string_view c_SkillsFolder = ".claude/skills/";
		constexpr std::string_view c_SkillFile = "/SKILL.md";

		bool IsAlnum(char c)
		{
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		}

		// Whether the character can stand beside a word without being part of one. Bytes of other scripts count as letters.
		bool IsWordCharacter(char c)
		{
			return IsAlnum(c) || c == '_' || (static_cast<unsigned char>(c) & 0x80) != 0;
		}

		bool IsBlank(std::string_view line)
		{
			return line.find_first_not_of(" \t\r") == std::string_view::npos;
		}

		size_t CountIndent(std::string_view line)
		{
			const size_t text = line.find_first_not_of(' ');
			return text == std::string_view::npos ? line.size() : text;
		}

		std::string_view Trim(std::string_view text)
		{
			const size_t first = text.find_first_not_of(" \t\r");
			if (first == std::string_view::npos)
				return {};
			return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
		}

		std::vector<std::string> SplitLines(std::string_view text)
		{
			std::vector<std::string> lines;
			size_t start = 0;
			while (start < text.size())
			{
				size_t end = text.find('\n', start);
				if (end == std::string_view::npos)
					end = text.size();
				std::string_view line = text.substr(start, end - start);
				if (!line.empty() && line.back() == '\r')
					line.remove_suffix(1);
				lines.emplace_back(line);
				start = end + 1;
			}
			return lines;
		}

		std::string Escape(std::string_view text)
		{
			std::string escaped;
			escaped.reserve(text.size());
			for (const char c : text)
			{
				switch (c)
				{
					case '&': escaped += "&amp;"; break;
					case '<': escaped += "&lt;"; break;
					case '>': escaped += "&gt;"; break;
					case '"': escaped += "&quot;"; break;
					default: escaped += c; break;
				}
			}
			return escaped;
		}

		void ReplaceAll(std::string& text, std::string_view what, std::string_view with)
		{
			size_t found = text.find(what);
			while (found != std::string::npos)
			{
				text.replace(found, what.size(), with);
				found = text.find(what, found + with.size());
			}
		}

		// The text a reader sees of HTML this file wrote: without tags (an open one at the end too) and entities, whitespace as
		// single spaces.
		std::string GetVisibleText(std::string_view html)
		{
			constexpr std::string_view c_InlineTags[] = { "a", "code", "em", "strong" };
			std::string text;
			size_t index = 0;
			while (index < html.size())
			{
				if (html[index] != '<')
				{
					text += html[index++];
					continue;
				}
				const size_t end = html.find('>', index);
				if (end == std::string_view::npos)
					break;
				// Blocks and cells end a word; "<code>F3</code>," does not.
				std::string_view tag = html.substr(index + 1, end - index - 1);
				if (tag.starts_with('/'))
					tag.remove_prefix(1);
				tag = tag.substr(0, tag.find(' '));
				if (std::find(std::begin(c_InlineTags), std::end(c_InlineTags), tag) == std::end(c_InlineTags))
					text += ' ';
				index = end + 1;
			}
			ReplaceAll(text, "&lt;", "<");
			ReplaceAll(text, "&gt;", ">");
			ReplaceAll(text, "&quot;", "\"");
			ReplaceAll(text, "&amp;", "&");
			std::string spaced;
			for (const char c : text)
			{
				const bool space = c == ' ' || c == '\n' || c == '\t';
				if (space && (spaced.empty() || spaced.back() == ' '))
					continue;
				spaced += space ? ' ' : c;
			}
			if (!spaced.empty() && spaced.back() == ' ')
				spaced.pop_back();
			return spaced;
		}

		size_t CountRun(std::string_view text, size_t start, char c)
		{
			size_t end = start;
			while (end < text.size() && text[end] == c)
				end++;
			return end - start;
		}

		// Where the next run of exactly `length` backticks at or after `from` starts, or npos.
		size_t FindClosingBackticks(std::string_view text, size_t from, size_t length)
		{
			size_t index = from;
			while ((index = text.find('`', index)) != std::string_view::npos)
			{
				const size_t run = CountRun(text, index, '`');
				if (run == length)
					return index;
				index += run;
			}
			return std::string_view::npos;
		}

		bool IsEscapable(char c)
		{
			return std::string_view("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~").find(c) != std::string_view::npos;
		}

		// The index after what starts at `index` when it is an escape or a code span, else index + 1: a scan that steps with it
		// never stops inside code.
		size_t SkipOpaque(std::string_view text, size_t index)
		{
			if (text[index] == '\\' && index + 1 < text.size() && IsEscapable(text[index + 1]))
				return index + 2;
			if (text[index] == '`')
			{
				const size_t run = CountRun(text, index, '`');
				const size_t close = FindClosingBackticks(text, index + run, run);
				return close == std::string_view::npos ? index + run : close + run;
			}
			return index + 1;
		}

		// An inline link "[text](target)" that starts at `open`.
		struct InlineLink
		{
			std::string_view Text;
			std::string_view Target;
			size_t TargetStart = 0;
			size_t End = 0; // After the ')'
		};

		// The ']' of the '[' at `open`, or the text's size.
		size_t FindClosingBracket(std::string_view text, size_t open)
		{
			size_t depth = 0;
			size_t index = open;
			while (index < text.size())
			{
				if (text[index] == '[')
					depth++;
				else if (text[index] == ']' && --depth == 0)
					return index;
				index = SkipOpaque(text, index);
			}
			return text.size();
		}

		// Where an address that starts at `start` ends: before a character of `ends` or a ')' that closes none of its own.
		size_t FindAddressEnd(std::string_view text, size_t start, std::string_view ends)
		{
			size_t depth = 0;
			size_t index = start;
			for (; index < text.size() && ends.find(text[index]) == std::string_view::npos; index++)
			{
				if (text[index] == '(')
					depth++;
				else if (text[index] == ')' && depth-- == 0)
					break;
			}
			return index;
		}

		std::optional<InlineLink> ReadLink(std::string_view text, size_t open)
		{
			const size_t close = FindClosingBracket(text, open);
			if (close + 1 >= text.size() || text[close + 1] != '(')
				return std::nullopt;
			const size_t start = close + 2;
			const size_t end = FindAddressEnd(text, start, " \t\n");
			if (end >= text.size() || text[end] != ')')
				return std::nullopt;
			return InlineLink { text.substr(open + 1, close - open - 1), text.substr(start, end - start), start, end + 1 };
		}

		// The link of a form ReadLink does not know that starts at `open`, or empty: it would be shown as text, and nobody would
		// hear that it is dead.
		std::string_view FindUnreadLink(std::string_view text, size_t open)
		{
			const size_t close = FindClosingBracket(text, open);
			if (close + 1 >= text.size())
				return {};
			const char next = text[close + 1];
			const bool startsLine = open == 0 || text[open - 1] == '\n';
			if (next != '(' && next != '[' && !(next == ':' && startsLine))
				return {};
			return text.substr(open, std::min(text.find_first_of(next == '[' ? "]" : ")\n", close + 2), text.size() - 1) - open + 1);
		}

		// Where the emphasis that opened with `marker` before `from` closes, or npos: a marker with no space before it, and for
		// '_' no word character after it.
		size_t FindClosingEmphasis(std::string_view text, size_t from, std::string_view marker)
		{
			size_t index = from;
			while (index < text.size())
			{
				if (text[index] == '[')
				{
					if (const std::optional<InlineLink> link = ReadLink(text, index))
					{
						index = link->End;
						continue;
					}
				}
				if (text[index] == marker.front())
				{
					const size_t run = CountRun(text, index, marker.front());
					const char before = text[index - 1];
					const bool closes = index > from && before != ' ' && before != '\n'
						&& (marker.front() != '_' || index + run >= text.size() || !IsWordCharacter(text[index + run]));
					if (closes && (run == marker.size() || run > 2))
						return index + run - marker.size();
					index += run;
					continue;
				}
				index = SkipOpaque(text, index);
			}
			return std::string_view::npos;
		}

		bool IsWebLink(std::string_view target)
		{
			return target.find("://") != std::string_view::npos || target.starts_with("mailto:");
		}

		// Joins a link's path to the folder it is read from and resolves "." and "..": empty when it leaves the root.
		std::string ResolvePath(std::string_view folder, std::string_view path)
		{
			std::vector<std::string_view> parts;
			const auto add = [&parts](std::string_view text)
			{
				size_t start = 0;
				while (start <= text.size())
				{
					size_t end = text.find('/', start);
					if (end == std::string_view::npos)
						end = text.size();
					const std::string_view part = text.substr(start, end - start);
					if (part == "..")
					{
						if (parts.empty())
							return false;
						parts.pop_back();
					}
					else if (!part.empty() && part != ".")
						parts.push_back(part);
					start = end + 1;
				}
				return true;
			};
			if (!add(folder) || !add(path))
				return {};
			std::string joined;
			for (const std::string_view part : parts)
			{
				if (!joined.empty())
					joined += '/';
				joined += part;
			}
			return joined;
		}

		std::string GetFolder(std::string_view path)
		{
			const size_t slash = path.rfind('/');
			return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
		}

		// The link from a file to another below the same root ("Docs/Manual/Audio.md" to "Skills/x/SKILL.md": "../../Skills/x/SKILL.md").
		std::string MakeRelative(std::string_view from, std::string_view to)
		{
			size_t common = 0;
			size_t slash = 0;
			while ((slash = from.find('/', common)) != std::string_view::npos && to.substr(0, slash + 1) == from.substr(0, slash + 1))
				common = slash + 1;
			std::string relative;
			for (size_t index = common; index < from.size(); index++)
			{
				if (from[index] == '/')
					relative += "../";
			}
			relative += to.substr(common);
			return relative;
		}

		struct Heading
		{
			int Level = 0;
			std::string Anchor;
			std::string Html;
		};

		bool IsFence(std::string_view line)
		{
			const std::string_view text = line.substr(std::min(CountIndent(line), line.size()));
			return text.starts_with("```") || text.starts_with("~~~");
		}

		// The level of a "## Heading" line, 0 for any other, with its text.
		int ReadHeading(std::string_view line, std::string_view& text)
		{
			const size_t level = CountRun(line, 0, '#');
			if (level == 0 || level > 6 || level >= line.size() || line[level] != ' ')
				return 0;
			text = Trim(line.substr(level));
			const size_t last = text.find_last_not_of('#');
			if (last == std::string_view::npos)
				text = {};
			else if (last + 1 < text.size() && text[last] == ' ')
				text = Trim(text.substr(0, last));
			return static_cast<int>(level);
		}

		// Counts repeated anchors as GitHub does: "notes", "notes-1", "notes-2".
		std::string MakeUniqueAnchor(std::string_view heading, std::map<std::string, int>& counts)
		{
			std::string anchor = MakeAnchor(heading);
			const int count = counts[anchor]++;
			return count == 0 ? anchor : anchor + "-" + std::to_string(count);
		}

		// The text of a page's first heading.
		std::string GetTitle(std::string_view markdown)
		{
			for (const std::string& line : SplitLines(markdown))
			{
				std::string_view text;
				if (ReadHeading(line, text) != 0)
					return std::string(text);
			}
			return {};
		}

		std::set<std::string> GetAnchors(std::string_view markdown)
		{
			std::set<std::string> anchors;
			std::map<std::string, int> counts;
			bool inFence = false;
			for (const std::string& line : SplitLines(markdown))
			{
				if (IsFence(line))
					inFence = !inFence;
				std::string_view text;
				if (!inFence && ReadHeading(line, text) != 0)
					anchors.insert(MakeUniqueAnchor(text, counts));
			}
			return anchors;
		}

		// A list item's marker at the start of a line: "- ", "* ", "+ " or "3. ". Width counts up to the item's text.
		struct ListMarker
		{
			bool Ordered = false;
			char Kind = 0;
			int Number = 0;
			size_t Width = 0;
		};

		std::optional<ListMarker> ReadListMarker(std::string_view line)
		{
			const size_t indent = CountIndent(line);
			if (indent > 3 || indent >= line.size())
				return std::nullopt;
			ListMarker marker;
			size_t index = indent;
			if (line[index] == '-' || line[index] == '*' || line[index] == '+')
			{
				marker.Kind = line[index];
				index++;
			}
			else
			{
				while (index < line.size() && line[index] >= '0' && line[index] <= '9' && index - indent < 6)
				{
					marker.Number = marker.Number * 10 + (line[index] - '0');
					index++;
				}
				if (index == indent || index >= line.size() || (line[index] != '.' && line[index] != ')'))
					return std::nullopt;
				marker.Ordered = true;
				marker.Kind = line[index];
				index++;
			}
			if (index >= line.size() || line[index] != ' ')
				return std::nullopt;
			const size_t spaces = CountRun(line, index, ' ');
			marker.Width = index + (spaces > 4 ? 1 : spaces);
			return marker;
		}

		// A line that is a comment: marks for tools, which readers do not see.
		bool IsComment(std::string_view line)
		{
			const std::string_view text = Trim(line);
			return text.starts_with("<!--") && text.ends_with("-->");
		}

		bool IsRule(std::string_view line)
		{
			const std::string_view text = Trim(line);
			return text.size() >= 3 && (text.front() == '-' || text.front() == '*' || text.front() == '_') && CountRun(text, 0, text.front()) == text.size();
		}

		std::vector<std::string> SplitCells(std::string_view row)
		{
			row = Trim(row);
			if (row.starts_with('|'))
				row.remove_prefix(1);
			std::vector<std::string> cells(1);
			for (size_t index = 0; index < row.size(); index++)
			{
				// An escaped bar is a bar in the cell, also inside a code span.
				if (row[index] == '\\' && index + 1 < row.size() && row[index + 1] == '|')
				{
					cells.back() += '|';
					index++;
				}
				else if (row[index] == '|')
					cells.emplace_back();
				else
					cells.back() += row[index];
			}
			if (cells.size() > 1 && IsBlank(cells.back()))
				cells.pop_back();
			for (std::string& cell : cells)
				cell = std::string(Trim(cell));
			return cells;
		}

		bool IsTableDivider(std::string_view line)
		{
			return line.find('-') != std::string_view::npos && line.find('|') != std::string_view::npos
				&& line.find_first_not_of(" \t|:-") == std::string_view::npos;
		}

		// Turns one page's Markdown into HTML.
		class PageWriter
		{
		public:
			using LinkResolver = std::function<std::string(std::string_view target)>;
			// The title (HTML) of the guide or document a link leads to, empty for any other target.
			using TitleFinder = std::function<std::string(std::string_view target)>;

			PageWriter(LinkResolver resolve, TitleFinder findTitle)
				: m_Resolve(std::move(resolve)), m_FindTitle(std::move(findTitle))
			{
			}

			std::string Write(std::string_view markdown)
			{
				std::vector<std::string> lines = SplitLines(markdown);
				// A skill's front matter is for agents' tools, not for readers.
				if (!lines.empty() && lines.front() == "---")
				{
					const auto end = std::find(lines.begin() + 1, lines.end(), "---");
					if (end != lines.end())
						lines.erase(lines.begin(), end + 1);
				}
				return WriteBlocks(lines, false);
			}

			std::string WriteInline(std::string_view text)
			{
				std::string html;
				size_t index = 0;
				while (index < text.size())
				{
					const char c = text[index];
					if (c == '\\' && index + 1 < text.size() && IsEscapable(text[index + 1]))
					{
						html += Escape(text.substr(index + 1, 1));
						index += 2;
						continue;
					}
					if (c == '`')
					{
						const size_t run = CountRun(text, index, '`');
						const size_t close = FindClosingBackticks(text, index + run, run);
						if (close == std::string_view::npos)
						{
							html.append(run, '`');
							index += run;
							continue;
						}
						std::string code(text.substr(index + run, close - index - run));
						std::replace(code.begin(), code.end(), '\n', ' ');
						if (code.size() > 2 && code.front() == ' ' && code.back() == ' ')
							code = code.substr(1, code.size() - 2);
						html += "<code>" + Escape(code) + "</code>";
						index = close + run;
						continue;
					}
					if (c == '!' && index + 1 < text.size() && text[index + 1] == '[' && ReadLink(text, index + 1))
						Errors.push_back("it has a picture, which the Manual's pages cannot show yet");
					if (c == '[')
					{
						if (const std::optional<InlineLink> link = ReadLink(text, index))
						{
							// "[Settings.md](Settings.md)" names a file, which a reader of the pages never sees: the document's title.
							const std::string title = link->Text.ends_with(".md") ? m_FindTitle(link->Target) : std::string();
							html += WriteLink(m_Resolve(link->Target), title.empty() ? WriteInline(link->Text) : title);
							index = link->End;
							continue;
						}
						if (std::string_view unread = FindUnreadLink(text, index); !unread.empty())
						{
							unread = unread.substr(0, unread.find_last_not_of("\r\n") + 1);
							Errors.push_back("the link '" + std::string(unread) + "' would be shown as text: write [text](target), without a title, a space or a line break");
						}
					}
					if (c == '<' && text.substr(index).starts_with("<!--"))
						Errors.push_back("it has an HTML comment inside a line, which would be shown as text: give it a line of its own");
					if (text.substr(index).starts_with("https://") && (index == 0 || !IsWordCharacter(text[index - 1])))
					{
						size_t end = FindAddressEnd(text, index, " \t\n<>\"");
						while (std::string_view(".,;:!?'").find(text[end - 1]) != std::string_view::npos)
							end--;
						const std::string_view address = text.substr(index, end - index);
						html += WriteLink(std::string(address), Escape(address));
						index = end;
						continue;
					}
					if (c == '*' || c == '_')
					{
						const size_t run = CountRun(text, index, c);
						const size_t length = std::min<size_t>(run, 2);
						const bool opens = index + run < text.size() && text[index + run] != ' ' && text[index + run] != '\n'
							&& (c != '_' || index == 0 || !IsWordCharacter(text[index - 1]));
						const size_t start = index + length;
						const size_t close = opens ? FindClosingEmphasis(text, start, text.substr(index, length)) : std::string_view::npos;
						if (close == std::string_view::npos)
						{
							html.append(run, c);
							index += run;
							continue;
						}
						const char* tag = length == 2 ? "strong" : "em";
						html += std::string("<") + tag + ">" + WriteInline(text.substr(start, close - start)) + "</" + tag + ">";
						index = close + length;
						continue;
					}
					html += Escape(text.substr(index, 1));
					index++;
				}
				return html;
			}
		public:
			std::vector<Heading> Headings;
			std::vector<std::string> Errors;
		private:
			static std::string WriteLink(const std::string& address, const std::string& html)
			{
				// A guide stays in this tab; the web opens beside it.
				const char* target = IsWebLink(address) ? " target=\"_blank\" rel=\"noopener\"" : "";
				return "<a href=\"" + Escape(address) + "\"" + target + ">" + html + "</a>";
			}

			// Whether the line starts a block of its own right after a paragraph's line.
			static bool InterruptsParagraph(const std::vector<std::string>& lines, size_t index)
			{
				const std::string& line = lines[index];
				std::string_view text;
				if (IsBlank(line) || IsComment(line) || IsFence(line) || ReadHeading(line, text) != 0 || IsRule(line) || line.starts_with('>'))
					return true;
				if (index + 1 < lines.size() && line.find('|') != std::string::npos && IsTableDivider(lines[index + 1]))
					return true;
				const std::optional<ListMarker> marker = ReadListMarker(line);
				return marker && (!marker->Ordered || marker->Number == 1);
			}

			std::string WriteBlocks(const std::vector<std::string>& lines, bool tight)
			{
				std::string html;
				size_t index = 0;
				while (index < lines.size())
				{
					const std::string& line = lines[index];
					std::string_view text;
					if (IsBlank(line) || IsComment(line))
						index++;
					else if (IsFence(line))
						index = WriteCode(lines, index, html);
					else if (const int level = ReadHeading(line, text); level != 0)
					{
						Heading heading { level, MakeUniqueAnchor(text, m_AnchorCounts), WriteInline(text) };
						const std::string tag = "h" + std::to_string(level);
						html += "<" + tag + " id=\"" + Escape(heading.Anchor) + "\">" + heading.Html + "</" + tag + ">\n";
						Headings.push_back(std::move(heading));
						index++;
					}
					else if (IsRule(line))
					{
						html += "<hr>\n";
						index++;
					}
					else if (line.starts_with('>'))
					{
						std::vector<std::string> quoted;
						for (; index < lines.size() && lines[index].starts_with('>'); index++)
							quoted.push_back(lines[index].substr(lines[index].starts_with("> ") ? 2 : 1));
						html += "<blockquote>\n" + WriteBlocks(quoted, false) + "</blockquote>\n";
					}
					else if (line.find('|') != std::string::npos && index + 1 < lines.size() && IsTableDivider(lines[index + 1]))
						index = WriteTable(lines, index, html);
					else if (ReadListMarker(line))
						index = WriteList(lines, index, html);
					else
					{
						std::string paragraph(Trim(line));
						index++;
						for (; index < lines.size() && !InterruptsParagraph(lines, index); index++)
							paragraph += "\n" + std::string(Trim(lines[index]));
						const std::string written = WriteInline(paragraph);
						html += tight ? written + "\n" : "<p>" + written + "</p>\n";
					}
				}
				return html;
			}

			static size_t WriteCode(const std::vector<std::string>& lines, size_t index, std::string& html)
			{
				const size_t indent = CountIndent(lines[index]);
				const std::string marker = lines[index].substr(indent, 3);
				const std::string language(Trim(std::string_view(lines[index]).substr(indent + 3)));
				html += language.empty() ? "<pre><code>" : "<pre><code class=\"language-" + Escape(language) + "\">";
				for (index++; index < lines.size(); index++)
				{
					const std::string& line = lines[index];
					const size_t lineIndent = CountIndent(line);
					if (line.compare(lineIndent, 3, marker) == 0)
					{
						index++;
						break;
					}
					html += Escape(std::string_view(line).substr(std::min(lineIndent, indent))) + "\n";
				}
				html += "</code></pre>\n";
				return index;
			}

			size_t WriteTable(const std::vector<std::string>& lines, size_t index, std::string& html)
			{
				const std::vector<std::string> header = SplitCells(lines[index]);
				std::vector<std::string> alignments;
				for (const std::string& cell : SplitCells(lines[index + 1]))
				{
					const bool right = cell.ends_with(':');
					alignments.push_back(!right ? "" : cell.starts_with(':') ? " class=\"center\"" : " class=\"right\"");
				}
				const auto writeRow = [&](const std::vector<std::string>& cells, const char* tag)
				{
					html += "<tr>";
					for (size_t column = 0; column < header.size(); column++)
					{
						html += std::string("<") + tag + (column < alignments.size() ? alignments[column] : "") + ">";
						html += column < cells.size() ? WriteInline(cells[column]) : std::string();
						html += std::string("</") + tag + ">";
					}
					html += "</tr>\n";
				};
				html += "<div class=\"table\"><table>\n<thead>\n";
				writeRow(header, "th");
				html += "</thead>\n<tbody>\n";
				for (index += 2; index < lines.size() && !IsBlank(lines[index]) && lines[index].find('|') != std::string::npos; index++)
				{
					const std::vector<std::string> cells = SplitCells(lines[index]);
					if (cells.size() > header.size())
						Errors.push_back("a table row has more cells than its header: " + lines[index]);
					writeRow(cells, "td");
				}
				html += "</tbody>\n</table></div>\n";
				return index;
			}

			size_t WriteList(const std::vector<std::string>& lines, size_t index, std::string& html)
			{
				const ListMarker first = *ReadListMarker(lines[index]);
				std::vector<std::vector<std::string>> items;
				bool loose = false;
				while (index < lines.size())
				{
					const std::optional<ListMarker> marker = ReadListMarker(lines[index]);
					if (!marker || marker->Ordered != first.Ordered || marker->Kind != first.Kind)
						break;
					std::vector<std::string>& item = items.emplace_back();
					item.push_back(lines[index].substr(marker->Width));
					index++;
					bool blankBefore = false;
					bool inFence = IsFence(item.back());
					for (; index < lines.size(); index++)
					{
						const std::string& line = lines[index];
						if (IsBlank(line))
						{
							item.emplace_back();
							blankBefore = !inFence;
							continue;
						}
						const bool inside = CountIndent(line) >= marker->Width;
						// A line at the margin goes on with the item's paragraph unless a blank line or another block came between.
						if (!inside && (blankBefore || inFence || InterruptsParagraph(lines, index) || ReadListMarker(line)))
							break;
						loose = loose || (blankBefore && inside);
						item.push_back(inside ? line.substr(marker->Width) : std::string(Trim(line)));
						if (IsFence(item.back()))
							inFence = !inFence;
						blankBefore = false;
					}
					// Another item after a blank line makes the list loose; blank lines after its last one do not.
					if (blankBefore && index < lines.size())
					{
						const std::optional<ListMarker> next = ReadListMarker(lines[index]);
						loose = loose || (next && next->Ordered == first.Ordered && next->Kind == first.Kind);
					}
				}

				const std::string tag = first.Ordered ? "ol" : "ul";
				html += "<" + tag + (first.Ordered && first.Number != 1 ? " start=\"" + std::to_string(first.Number) + "\"" : "") + ">\n";
				for (const std::vector<std::string>& item : items)
					html += "<li>" + WriteBlocks(item, !loose) + "</li>\n";
				html += "</" + tag + ">\n";
				return index;
			}
		private:
			LinkResolver m_Resolve;
			TitleFinder m_FindTitle;
			std::map<std::string, int> m_AnchorCounts;
		};

		// The text with every link's target replaced by what `resolve` makes of it, everything else as it is; code is left alone.
		std::string RewriteLinks(std::string_view markdown, const std::function<std::string(std::string_view)>& resolve)
		{
			std::string rewritten;
			std::string paragraph; // What the pages read as one text: a stray backtick reaches no further
			const auto flush = [&]()
			{
				size_t copied = 0;
				size_t index = 0;
				while (index < paragraph.size())
				{
					const std::optional<InlineLink> link = paragraph[index] == '[' ? ReadLink(paragraph, index) : std::nullopt;
					if (!link)
					{
						index = SkipOpaque(paragraph, index);
						continue;
					}
					rewritten.append(paragraph, copied, link->TargetStart - copied);
					rewritten += resolve(link->Target);
					copied = link->TargetStart + link->Target.size();
					index = link->End;
				}
				rewritten.append(paragraph, copied, std::string::npos);
				paragraph.clear();
			};
			const std::vector<std::string> lines = SplitLines(markdown);
			bool inFence = false;
			bool inTable = false;
			bool inList = false;
			bool inQuote = false;
			for (size_t index = 0; index < lines.size(); index++)
			{
				const std::string& line = lines[index];
				const bool fence = IsFence(line);
				if (fence || inFence || IsBlank(line) || IsComment(line))
				{
					flush();
					rewritten += line + "\n";
					inFence = fence ? !inFence : inFence;
					inTable = false;
					continue;
				}
				const bool hasBar = line.find('|') != std::string::npos;
				inTable = hasBar && (inTable || (index + 1 < lines.size() && IsTableDivider(lines[index + 1])));
				if (inTable)
				{
					// Each cell is a text of its own, its bar with it.
					flush();
					for (size_t at = 0; at < line.size(); at++)
					{
						paragraph += line[at];
						if (line[at] == '\\' && at + 1 < line.size() && line[at + 1] == '|')
							paragraph += line[++at];
						else if (line[at] == '|')
							flush();
					}
					paragraph += "\n";
					flush();
					continue;
				}
				std::string_view content = std::string_view(line).substr(CountIndent(line));
				const bool quote = content.starts_with('>');
				if (quote)
					content.remove_prefix(std::min(content.find_first_not_of("> "), content.size()));
				const std::optional<ListMarker> marker = ReadListMarker(content);
				if (!marker && CountIndent(line) == 0 && paragraph.empty())
					inList = false;
				std::string_view text;
				const bool heading = ReadHeading(content, text) != 0;
				if (heading || quote != inQuote || IsRule(content) || (marker && (!marker->Ordered || marker->Number == 1 || inList)))
					flush();
				inQuote = quote;
				inList = inList || marker.has_value();
				paragraph += line + "\n";
				if (heading)
					flush();
			}
			flush();
			return rewritten;
		}

		std::string QuoteJson(std::string_view text)
		{
			constexpr const char* c_Hex = "0123456789abcdef";
			std::string quoted = "\"";
			for (const char c : text)
			{
				if (c == '"' || c == '\\')
				{
					quoted += '\\';
					quoted += c;
				}
				else if (static_cast<unsigned char>(c) < 0x20)
				{
					quoted += "\\u00";
					quoted += c_Hex[(c >> 4) & 0xF];
					quoted += c_Hex[c & 0xF];
				}
				else
					quoted += c;
			}
			return quoted + "\"";
		}

		struct Page
		{
			std::string Path;
			std::string Name;
			std::string Title; // The first heading's text, HTML
			std::string Body;
			std::set<std::string> Anchors;
			std::vector<Heading> Headings;
			bool IsGuide = false;
		};

		// A group of the pages' list of guides.
		struct GuideGroup
		{
			std::string Title; // HTML
			std::vector<const Page*> Pages;
		};

		// The groups the index page makes: each "### Group" heading with the guides linked under it, each guide once; those it
		// leaves out last.
		std::vector<GuideGroup> MakeGroups(std::string_view indexText, const std::vector<Page>& pages)
		{
			std::vector<GuideGroup> groups;
			std::set<std::string> listed;
			bool inGroup = false;
			const auto addLinks = [&](std::string_view target)
			{
				const std::string path = ResolvePath(c_GuidesFolder, target.substr(0, target.find('#')));
				const auto page = std::find_if(pages.begin(), pages.end(), [&](const Page& candidate) { return candidate.Path == path; });
				if (page != pages.end() && page->IsGuide && path != c_IndexPage && listed.insert(path).second)
					groups.back().Pages.push_back(&*page);
				return std::string();
			};
			std::string block;
			const auto flush = [&]()
			{
				if (inGroup)
					RewriteLinks(block, addLinks);
				block.clear();
			};
			for (const std::string& line : SplitLines(indexText))
			{
				std::string_view text;
				const int level = ReadHeading(line, text);
				if (level == 0)
				{
					block += line + "\n";
					continue;
				}
				flush();
				inGroup = level == 3;
				if (inGroup)
					groups.push_back({ Escape(text), {} });
			}
			flush();
			std::erase_if(groups, [](const GuideGroup& group) { return group.Pages.empty(); });
			GuideGroup rest { "More", {} };
			for (const Page& page : pages)
			{
				if (page.IsGuide && page.Path != c_IndexPage && !listed.contains(page.Path))
					rest.Pages.push_back(&page);
			}
			if (!rest.Pages.empty())
				groups.push_back(std::move(rest));
			return groups;
		}

		std::string WriteDocument(const Page& page, const std::vector<GuideGroup>& groups, const std::string& indexTitle, const std::string& version)
		{
			const bool isIndex = page.Path == c_IndexPage;
			std::string html = "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
				"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<meta name=\"color-scheme\" content=\"dark light\">\n";
			html += "<title>" + Escape(GetVisibleText(page.Title)) + (isIndex ? "" : " - Strata Manual") + "</title>\n";
			html += "<link rel=\"stylesheet\" href=\"Manual.css\">\n<script src=\"ManualIndex.js\" defer></script>\n<script src=\"Manual.js\" defer></script>\n"
				"</head>\n<body>\n";
			html += "<header><a class=\"brand\" href=\"index.html\">Strata <span>Manual</span></a>"
				"<div class=\"search\"><input id=\"search\" type=\"search\" placeholder=\"Search the Manual ( / )\" autocomplete=\"off\" aria-label=\"Search the Manual\">"
				"<div id=\"results\" hidden></div></div><span class=\"version\">" + Escape(version) + "</span></header>\n";
			html += "<div class=\"columns\">\n<nav class=\"guides\" aria-label=\"Guides\">\n";
			html += std::string("<a href=\"index.html\"") + (isIndex ? " class=\"current\"" : "") + ">" + indexTitle + "</a>\n";
			for (const GuideGroup& group : groups)
			{
				html += "<h2>" + group.Title + "</h2>\n";
				for (const Page* guide : group.Pages)
					html += "<a href=\"" + Escape(guide->Name) + "\"" + (guide == &page ? " class=\"current\"" : "") + ">" + guide->Title + "</a>\n";
			}
			html += "</nav>\n<main>\n";
			if (!page.IsGuide)
				html += "<p class=\"note\">This page is written for AI agents that make games with Strata. It lists every call and rule, so it is a good reference for "
					"people too; the guides on the left explain.</p>\n";
			html += page.Body + "</main>\n<nav class=\"contents\" aria-label=\"On this page\">\n";
			const auto shows = [](const Heading& heading) { return heading.Level == 2 || heading.Level == 3; };
			if (std::count_if(page.Headings.begin(), page.Headings.end(), shows) > 1)
			{
				html += "<h2>On this page</h2>\n";
				for (const Heading& heading : page.Headings)
				{
					// Without the heading's own links and code marks: the entry is a link itself.
					if (shows(heading))
						html += "<a class=\"level" + std::to_string(heading.Level) + "\" href=\"#" + Escape(heading.Anchor) + "\">" + Escape(GetVisibleText(heading.Html)) + "</a>\n";
				}
			}
			html += "</nav>\n</div>\n</body>\n</html>\n";
			return html;
		}

		// The search's data: a script, because a page opened from disk may not fetch a file. An entry per heading with the text up to
		// the next one.
		std::string WriteSearchIndex(const std::vector<Page>& pages)
		{
			std::string script = "window.StrataManualIndex = [\n";
			for (const Page& page : pages)
			{
				if (!page.IsGuide)
					continue;
				size_t position = 0;
				for (size_t index = 0; index < page.Headings.size(); index++)
				{
					const Heading& heading = page.Headings[index];
					const std::string start = " id=\"" + Escape(heading.Anchor) + "\">" + heading.Html;
					position = page.Body.find(start, position);
					if (position == std::string::npos)
						break;
					position += start.size();
					size_t end = page.Body.size();
					if (index + 1 < page.Headings.size())
						end = std::min(end, page.Body.find(" id=\"" + Escape(page.Headings[index + 1].Anchor) + "\">", position));
					// The next heading's "<h2" stays an open tag, which GetVisibleText leaves out.
					script += "{\"page\":" + QuoteJson(page.Name) + ",\"title\":" + QuoteJson(GetVisibleText(page.Title)) + ",\"heading\":"
						+ QuoteJson(GetVisibleText(heading.Html)) + ",\"anchor\":" + QuoteJson(heading.Anchor) + ",\"text\":"
						+ QuoteJson(GetVisibleText(std::string_view(page.Body).substr(position, end - position))) + "},\n";
				}
			}
			return script + "];\n";
		}

		// The quoted values of an attribute in HTML this file wrote.
		std::vector<std::string> GetAttributes(std::string_view html, std::string_view name)
		{
			const std::string start = " " + std::string(name) + "=\"";
			std::vector<std::string> values;
			size_t found = html.find(start);
			while (found != std::string_view::npos)
			{
				const size_t begin = found + start.size();
				const size_t end = html.find('"', begin);
				if (end == std::string_view::npos)
					break;
				std::string value(html.substr(begin, end - begin));
				ReplaceAll(value, "&amp;", "&");
				values.push_back(std::move(value));
				found = html.find(start, end);
			}
			return values;
		}

	}

	std::string MakeAnchor(std::string_view heading)
	{
		std::string anchor;
		size_t index = 0;
		while (index < heading.size())
		{
			const unsigned char lead = static_cast<unsigned char>(heading[index]);
			if (lead >= 0x80)
			{
				// A code point: letters of other scripts stay, punctuation and symbols are left out as GitHub leaves them.
				const size_t length = std::min<size_t>(lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2, heading.size() - index);
				uint32_t codePoint = lead & (length == 4 ? 0x07u : length == 3 ? 0x0Fu : 0x1Fu);
				for (size_t next = 1; next < length; next++)
					codePoint = (codePoint << 6) | (static_cast<unsigned char>(heading[index + next]) & 0x3Fu);
				const bool leftOut = (codePoint >= 0xA0 && codePoint <= 0xBF) || codePoint == 0xD7 || codePoint == 0xF7
					|| (codePoint >= 0x2000 && codePoint <= 0x2BFF) || (codePoint >= 0x3000 && codePoint <= 0x303F);
				if (!leftOut)
					anchor += heading.substr(index, length);
				index += length;
				continue;
			}
			const char c = heading[index++];
			if (c == ' ')
				anchor += '-';
			else if (c >= 'A' && c <= 'Z')
				anchor += static_cast<char>(c - 'A' + 'a');
			else if (IsAlnum(c) || c == '-' || c == '_')
				anchor += c;
		}
		return anchor;
	}

	std::string GetPageName(std::string_view path)
	{
		if (path == c_IndexPage)
			return "index.html";
		if (path.starts_with(c_SkillsFolder) && path.ends_with(c_SkillFile))
			return std::string(path.substr(c_SkillsFolder.size(), path.size() - c_SkillsFolder.size() - c_SkillFile.size())) + ".html";
		const std::string_view name = path.substr(path.rfind('/') + 1);
		return std::string(name.substr(0, name.rfind('.'))) + ".html";
	}

	std::string GetPackagePath(std::string_view path)
	{
		if (path.starts_with(c_SkillsFolder))
			return "Skills/" + std::string(path.substr(c_SkillsFolder.size()));
		return std::string(path);
	}

	ConvertResult Convert(const std::vector<SourcePage>& sources, const ConvertOptions& options)
	{
		ConvertResult result;
		std::vector<Page> pages;
		std::set<std::string> names;
		for (const SourcePage& source : sources)
		{
			Page page;
			page.Path = source.Path;
			page.Name = GetPageName(source.Path);
			page.IsGuide = source.Path.starts_with(c_GuidesFolder);
			page.Anchors = GetAnchors(source.Text);
			page.Title = Escape(GetTitle(source.Text));
			if (page.Title.empty())
				result.Errors.push_back(source.Path + ": it has no heading to be listed by");
			if (!names.insert(page.Name).second)
				result.Errors.push_back(source.Path + ": another page is already called " + page.Name);
			pages.push_back(std::move(page));
		}
		const auto index = std::find_if(pages.begin(), pages.end(), [](const Page& page) { return page.Path == c_IndexPage; });
		if (index == pages.end())
		{
			result.Errors.push_back("the Manual has no " + std::string(c_IndexPage));
			return result;
		}

		// The other documents links lead to, read once each: nothing for a file that is none.
		struct Document
		{
			std::string Title; // HTML
			std::set<std::string> Anchors;
		};
		std::map<std::string, std::optional<Document>> documents;
		const auto findDocument = [&](const std::string& path) -> const std::optional<Document>&
		{
			const auto [entry, added] = documents.try_emplace(path);
			if (added && path.ends_with(".md") && options.ReadDocument)
			{
				if (const std::optional<std::string> text = options.ReadDocument(path))
					entry->second = Document { Escape(GetTitle(*text)), GetAnchors(*text) };
			}
			return entry->second;
		};

		// What a page's link becomes: the page's address (HTML), or where the file is in a release (Markdown).
		const auto resolve = [&](const Page& page, std::string_view target, bool package) -> std::string
		{
			if (IsWebLink(target))
				return std::string(target);
			const size_t hash = target.find('#');
			const std::string_view path = target.substr(0, hash);
			const std::string_view fragment = hash == std::string_view::npos ? std::string_view() : target.substr(hash + 1);
			const std::string suffix = hash == std::string_view::npos ? std::string() : std::string(target.substr(hash));
			// Each link is resolved twice; its problem is reported once.
			const auto fail = [&](const std::string& problem)
			{
				if (!package)
					result.Errors.push_back(page.Path + ": the link '" + std::string(target) + "' " + problem);
				return std::string(target);
			};
			const std::string linked = path.empty() ? page.Path : ResolvePath(GetFolder(page.Path), path);
			if (linked.empty())
				return fail("leaves the repository");
			const auto found = std::find_if(pages.begin(), pages.end(), [&](const Page& candidate) { return candidate.Path == linked; });
			if (found != pages.end())
			{
				if (!fragment.empty() && !found->Anchors.contains(std::string(fragment)))
					return fail("names no heading of " + linked);
				if (path.empty())
					return suffix;
				return (package ? MakeRelative(GetPackagePath(page.Path), GetPackagePath(linked)) : found->Name) + suffix;
			}
			if (!options.RepositoryHas || !options.RepositoryHas(linked))
				return fail("names a file that does not exist");
			if (const std::optional<Document>& document = findDocument(linked); document && !fragment.empty() && !document->Anchors.contains(std::string(fragment)))
				return fail("names no heading of " + linked);
			return options.RepositoryURL + linked + suffix;
		};

		std::string indexText;
		for (size_t number = 0; number < sources.size(); number++)
		{
			const SourcePage& source = sources[number];
			Page& page = pages[number];
			std::vector<std::string> shown; // The links, as the page has them
			PageWriter writer([&](std::string_view target)
			{
				shown.emplace_back(target);
				return resolve(page, target, false);
			}, [&](std::string_view target)
			{
				if (IsWebLink(target))
					return std::string();
				const std::string linked = ResolvePath(GetFolder(page.Path), target.substr(0, target.find('#')));
				const auto found = std::find_if(pages.begin(), pages.end(), [&](const Page& candidate) { return candidate.Path == linked; });
				if (found != pages.end())
					return found->IsGuide ? found->Title : std::string();
				const std::optional<Document>& document = findDocument(linked);
				return document ? document->Title : std::string();
			});
			page.Body = writer.Write(source.Text);
			page.Headings = std::move(writer.Headings);
			for (const std::string& error : writer.Errors)
				result.Errors.push_back(source.Path + ": " + error);
			std::vector<std::string> rewritten;
			std::string markdown = RewriteLinks(source.Text, [&](std::string_view target)
			{
				rewritten.emplace_back(target);
				return resolve(page, target, true);
			});
			// Two readers of one text: a link only one of them sees would ship as it is in the repository, unchecked.
			if (shown != rewritten)
			{
				const auto [inPage, inMarkdown] = std::mismatch(shown.begin(), shown.end(), rewritten.begin(), rewritten.end());
				result.Errors.push_back(source.Path + ": the page and the release's Markdown read different links from '" + (inPage != shown.end() ? *inPage : *inMarkdown)
					+ "' on: look for a backtick or a bracket without its partner before it");
			}
			if (page.IsGuide)
				result.Package.push_back({ GetPackagePath(source.Path), std::move(markdown) });
			if (source.Path == c_IndexPage)
				indexText = source.Text;
		}

		const std::vector<GuideGroup> groups = MakeGroups(indexText, pages);
		result.Pages.push_back({ index->Name, WriteDocument(*index, groups, index->Title, options.Version) });
		for (const Page& page : pages)
		{
			if (page.Path != c_IndexPage)
				result.Pages.push_back({ page.Name, WriteDocument(page, groups, index->Title, options.Version) });
		}
		result.Pages.push_back({ "ManualIndex.js", WriteSearchIndex(pages) });
		return result;
	}

	std::vector<std::string> CheckLinks(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& files, size_t* outLinks)
	{
		std::vector<std::string> problems;
		std::map<std::string, std::set<std::string>> anchors; // Of each file read, by its path below the folder
		const auto findAnchors = [&](const std::string& path) -> const std::set<std::string>&
		{
			const auto [entry, added] = anchors.try_emplace(path);
			if (added)
			{
				const std::string text = ReadFile(folder / MakePath(path)).value_or(std::string());
				if (path.ends_with(".html"))
				{
					for (std::string& id : GetAttributes(text, "id"))
						entry->second.insert(std::move(id));
				}
				else
					entry->second = GetAnchors(text);
			}
			return entry->second;
		};

		size_t links = 0;
		for (const std::filesystem::path& file : files)
		{
			const std::string name = ToText(file);
			const std::optional<std::string> text = ReadFile(folder / file);
			if (!text)
			{
				problems.push_back(name + ": it cannot be read");
				continue;
			}
			std::vector<std::string> targets;
			if (name.ends_with(".html"))
			{
				targets = GetAttributes(*text, "href");
				const std::vector<std::string> sources = GetAttributes(*text, "src");
				targets.insert(targets.end(), sources.begin(), sources.end());
			}
			else
			{
				RewriteLinks(*text, [&](std::string_view target)
				{
					targets.emplace_back(target);
					return std::string();
				});
			}
			for (const std::string& target : targets)
			{
				if (IsWebLink(target))
					continue;
				links++;
				const size_t hash = target.find('#');
				const std::string path = target.substr(0, hash);
				const std::string linked = path.empty() ? name : ResolvePath(GetFolder(name), path);
				std::error_code error;
				if (linked.empty() || !std::filesystem::exists(folder / MakePath(linked), error))
					problems.push_back(name + ": the link '" + target + "' names a file that is not there");
				else if (hash != std::string::npos && !findAnchors(linked).contains(target.substr(hash + 1)))
					problems.push_back(name + ": the link '" + target + "' names no heading of " + linked);
			}
		}
		if (outLinks)
			*outLinks = links;
		return problems;
	}

}
