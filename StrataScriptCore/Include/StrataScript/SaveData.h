#pragma once

#include "StrataScript/Entity.h"
#include "StrataScript/Game.h"
#include "StrataScript/Scene.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <charconv>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// A game's progress as one save file: keys with values (ints, floats, strings and vectors) and records of entities
// (whether each is active, and its local transform). It runs entirely in the script module over Game::WriteSaveFile and
// Game::ReadSaveText, so it needs no engine support beyond save files.
//
//   SaveData save;
//   save.SetInt("Level", 3);
//   save.SetVector("Checkpoint", player.GetTransform().GetWorldPosition());
//   save.RecordEntities("Coin"); // which coins are left, and where
//   save.Write("Slot 1");
//
//   SaveData loaded;
//   if (loaded.Read("Slot 1"))
//   {
//       level = loaded.GetInt("Level", 1);
//       loaded.RestoreEntities("Coin"); // coins collected before the save are gone again
//   }
//
// Entities are recorded by id: the entities a scene was made with keep their ids in every run (the editor's play mode and
// the exported game), so a record finds its entity again when the scene is loaded anew. Entities spawned while playing get
// new ids every run: record what they stand for as values instead (a count, positions). Floats are written bit-exactly.

namespace Strata
{

	class SaveData
	{
	public:
		// Values by key (any text). Setting a key replaces its value, whatever its type.
		void SetInt(std::string_view key, int64_t value)
		{
			Value& entry = m_Values[std::string(key)];
			entry = Value();
			entry.Type = ValueType::Int;
			entry.Int = value;
		}

		void SetFloat(std::string_view key, float value)
		{
			Value& entry = m_Values[std::string(key)];
			entry = Value();
			entry.Type = ValueType::Float;
			entry.Vector.x = value;
		}

		void SetString(std::string_view key, std::string_view value)
		{
			Value& entry = m_Values[std::string(key)];
			entry = Value();
			entry.Type = ValueType::String;
			entry.Text = std::string(value);
		}

		void SetVector(std::string_view key, const glm::vec3& value)
		{
			Value& entry = m_Values[std::string(key)];
			entry = Value();
			entry.Type = ValueType::Vector;
			entry.Vector = value;
		}

		// A value of the key, or nothing when the key is absent or holds a value of another type.
		std::optional<int64_t> GetInt(std::string_view key) const
		{
			const Value* entry = Find(key, ValueType::Int);
			return entry ? std::optional<int64_t>(entry->Int) : std::nullopt;
		}

		std::optional<float> GetFloat(std::string_view key) const
		{
			const Value* entry = Find(key, ValueType::Float);
			return entry ? std::optional<float>(entry->Vector.x) : std::nullopt;
		}

		std::optional<std::string> GetString(std::string_view key) const
		{
			const Value* entry = Find(key, ValueType::String);
			return entry ? std::optional<std::string>(entry->Text) : std::nullopt;
		}

		std::optional<glm::vec3> GetVector(std::string_view key) const
		{
			const Value* entry = Find(key, ValueType::Vector);
			return entry ? std::optional<glm::vec3>(entry->Vector) : std::nullopt;
		}

		int64_t GetInt(std::string_view key, int64_t fallback) const { return GetInt(key).value_or(fallback); }
		float GetFloat(std::string_view key, float fallback) const { return GetFloat(key).value_or(fallback); }
		std::string GetString(std::string_view key, std::string_view fallback) const { return GetString(key).value_or(std::string(fallback)); }
		glm::vec3 GetVector(std::string_view key, const glm::vec3& fallback) const { return GetVector(key).value_or(fallback); }

		bool Has(std::string_view key) const { return m_Values.find(std::string(key)) != m_Values.end(); }
		// False when there was no such key.
		bool Remove(std::string_view key) { return m_Values.erase(std::string(key)) > 0; }

		// Records whether the entity is active (itself, not its parents) and its local transform, replacing an earlier record of
		// it. False for an entity that does not exist.
		bool RecordEntity(Entity entity)
		{
			if (!entity.IsValid())
				return false;
			EntityRecord record;
			record.Active = entity.IsActive();
			if (!entity.GetTransform().GetLocalTransform(record.Translation, record.Rotation, record.Scale))
				return false;
			m_Entities[entity.GetID()] = record;
			return true;
		}

		// Records every entity with the tag (RecordEntity), and that these were all of them: RestoreEntities(tag) removes the
		// tag's entities the save does not name (a coin collected before the save). Every tagged entity is named, also one whose
		// record could not be made (restoring leaves it as it is), so that restoring never removes an entity that existed.
		// Recording the tag again replaces the list; records of entities that lost the tag since stay (Clear starts over).
		// Returns how many it recorded.
		size_t RecordEntities(std::string_view tag)
		{
			std::vector<uint64_t>& members = m_Tags[std::string(tag)];
			members.clear();
			size_t recorded = 0;
			for (const Entity entity : Scene::FindEntitiesByTag(tag))
			{
				members.push_back(entity.GetID());
				recorded += RecordEntity(entity) ? 1 : 0;
			}
			return recorded;
		}

		// Gives every recorded entity that exists its recorded active state and local transform: every record this SaveData
		// holds, those of entities recorded alone and through every tag. Returns how many it restored.
		size_t RestoreEntities() const
		{
			size_t restored = 0;
			for (const auto& [id, record] : m_Entities)
				restored += Restore(Entity(id), record) ? 1 : 0;
			return restored;
		}

		// Restores the entities recorded with the tag and destroys (at the end of the frame) the entities with the tag that the
		// save does not name. A named entity without a record (RecordEntities could not make it, or text written elsewhere) stays
		// as it is. Nothing happens for a tag the save never recorded. Returns how many it restored.
		size_t RestoreEntities(std::string_view tag) const
		{
			const auto members = m_Tags.find(std::string(tag));
			if (members == m_Tags.end())
				return 0;
			size_t restored = 0;
			for (const Entity entity : Scene::FindEntitiesByTag(tag))
			{
				bool listed = false;
				for (const uint64_t id : members->second)
					listed = listed || id == entity.GetID();
				if (!listed)
				{
					entity.Destroy();
					continue;
				}
				const auto record = m_Entities.find(entity.GetID());
				if (record != m_Entities.end())
					restored += Restore(entity, record->second) ? 1 : 0;
			}
			return restored;
		}

		bool HasEntity(Entity entity) const { return m_Entities.find(entity.GetID()) != m_Entities.end(); }

		void Clear()
		{
			m_Values.clear();
			m_Entities.clear();
			m_Tags.clear();
		}

		// The save as text: a header line, then a line per value, entity record and tag, in a fixed order (the same data
		// always gives the same text).
		std::string ToText() const
		{
			std::string text = c_Header;
			text += '\n';
			for (const auto& [key, value] : m_Values)
			{
				switch (value.Type)
				{
					case ValueType::Int:
						text += "i ";
						AppendEncoded(text, key);
						text += ' ';
						AppendInt(text, value.Int);
						break;
					case ValueType::Float:
						text += "f ";
						AppendEncoded(text, key);
						text += ' ';
						AppendFloat(text, value.Vector.x);
						break;
					case ValueType::String:
						text += "s ";
						AppendEncoded(text, key);
						text += ' ';
						AppendEncoded(text, value.Text);
						break;
					case ValueType::Vector:
						text += "v ";
						AppendEncoded(text, key);
						for (int axis = 0; axis < 3; axis++)
						{
							text += ' ';
							AppendFloat(text, value.Vector[axis]);
						}
						break;
				}
				text += '\n';
			}
			for (const auto& [id, record] : m_Entities)
			{
				text += "e ";
				AppendHex(text, id, 16);
				text += record.Active ? " 1" : " 0";
				const float numbers[] = { record.Translation.x, record.Translation.y, record.Translation.z, record.Rotation.w, record.Rotation.x,
					record.Rotation.y, record.Rotation.z, record.Scale.x, record.Scale.y, record.Scale.z };
				for (const float number : numbers)
				{
					text += ' ';
					AppendFloat(text, number);
				}
				text += '\n';
			}
			for (const auto& [tag, members] : m_Tags)
			{
				text += "t ";
				AppendEncoded(text, tag);
				for (const uint64_t id : members)
				{
					text += ' ';
					AppendHex(text, id, 16);
				}
				text += '\n';
			}
			return text;
		}

		// Replaces the contents with a save's text (ToText's). False, changing nothing, for text that is not a save (another
		// file, damaged or cut short) or of a newer form.
		bool FromText(std::string_view text)
		{
			std::map<std::string, Value> values;
			std::map<uint64_t, EntityRecord> entities;
			std::map<std::string, std::vector<uint64_t>> tags;
			size_t start = 0;
			bool header = true;
			while (start < text.size())
			{
				size_t end = text.find('\n', start);
				if (end == std::string_view::npos)
					return false; // Every line ends with a newline: a save cut short
				const std::string_view line = text.substr(start, end - start);
				start = end + 1;
				if (header)
				{
					if (line != c_Header)
						return false;
					header = false;
					continue;
				}
				std::vector<std::string_view> words = Split(line);
				if (words.size() < 2 || words[0].size() != 1)
					return false;
				const char kind = words[0][0];
				if (kind == 'e')
				{
					EntityRecord record;
					uint64_t id = 0;
					float numbers[10] = {};
					if (words.size() != 13 || !ParseHex(words[1], id) || (words[2] != "0" && words[2] != "1"))
						return false;
					for (size_t index = 0; index < 10; index++)
					{
						if (!ParseFloat(words[3 + index], numbers[index]))
							return false;
					}
					record.Active = words[2] == "1";
					record.Translation = glm::vec3(numbers[0], numbers[1], numbers[2]);
					record.Rotation = glm::quat(numbers[3], numbers[4], numbers[5], numbers[6]);
					record.Scale = glm::vec3(numbers[7], numbers[8], numbers[9]);
					entities[id] = record;
					continue;
				}
				std::string key;
				if (!Decode(words[1], key))
					return false;
				if (kind == 't')
				{
					std::vector<uint64_t> members;
					for (size_t index = 2; index < words.size(); index++)
					{
						uint64_t id = 0;
						if (!ParseHex(words[index], id))
							return false;
						members.push_back(id);
					}
					tags[key] = std::move(members);
					continue;
				}
				Value value;
				if (kind == 'i' && words.size() == 3)
				{
					value.Type = ValueType::Int;
					const std::from_chars_result result = std::from_chars(words[2].data(), words[2].data() + words[2].size(), value.Int);
					if (result.ec != std::errc() || result.ptr != words[2].data() + words[2].size())
						return false;
				}
				else if (kind == 'f' && words.size() == 3)
				{
					value.Type = ValueType::Float;
					if (!ParseFloat(words[2], value.Vector.x))
						return false;
				}
				else if (kind == 's' && words.size() == 3)
				{
					value.Type = ValueType::String;
					if (!Decode(words[2], value.Text))
						return false;
				}
				else if (kind == 'v' && words.size() == 5)
				{
					value.Type = ValueType::Vector;
					for (int axis = 0; axis < 3; axis++)
					{
						if (!ParseFloat(words[2 + static_cast<size_t>(axis)], value.Vector[axis]))
							return false;
					}
				}
				else
				{
					return false;
				}
				values[key] = std::move(value);
			}
			if (header)
				return false; // Empty text
			m_Values = std::move(values);
			m_Entities = std::move(entities);
			m_Tags = std::move(tags);
			return true;
		}

		// Writes the save file `name` (Game::WriteSaveFile: replaced whole, never half written).
		bool Write(std::string_view name) const { return Game::WriteSaveFile(name, ToText()); }

		// Reads the save file `name`. False, changing nothing, when there is no such file or it holds no save.
		bool Read(std::string_view name)
		{
			const std::optional<std::string> text = Game::ReadSaveText(name);
			return text && FromText(*text);
		}
	private:
		enum class ValueType : uint8_t
		{
			Int = 0,
			Float,
			String,
			Vector
		};

		struct Value
		{
			ValueType Type = ValueType::Int;
			int64_t Int = 0;
			glm::vec3 Vector = glm::vec3(0.0f); // Floats in x
			std::string Text;
		};

		struct EntityRecord
		{
			bool Active = true;
			glm::vec3 Translation = glm::vec3(0.0f);
			glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 Scale = glm::vec3(1.0f);
		};

		static constexpr const char* c_Header = "StrataSaveData 1";

		const Value* Find(std::string_view key, ValueType type) const
		{
			const auto entry = m_Values.find(std::string(key));
			return entry != m_Values.end() && entry->second.Type == type ? &entry->second : nullptr;
		}

		static bool Restore(Entity entity, const EntityRecord& record)
		{
			if (!entity.IsValid())
				return false;
			entity.SetActive(record.Active);
			return entity.GetTransform().SetLocalTransform(record.Translation, record.Rotation, record.Scale);
		}

		static std::vector<std::string_view> Split(std::string_view line)
		{
			std::vector<std::string_view> words;
			size_t start = 0;
			while (start <= line.size())
			{
				const size_t end = line.find(' ', start);
				words.push_back(line.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
				if (end == std::string_view::npos)
					break;
				start = end + 1;
			}
			return words;
		}

		// Text as a word: "=" and the text, with every byte that is not a letter, digit, '.', '-' or '_' as %XX.
		static void AppendEncoded(std::string& text, std::string_view value)
		{
			constexpr const char* c_Digits = "0123456789ABCDEF";
			text += '=';
			for (const char character : value)
			{
				const unsigned char byte = static_cast<unsigned char>(character);
				const bool plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '.' || byte == '-'
					|| byte == '_';
				if (plain)
				{
					text += character;
					continue;
				}
				text += '%';
				text += c_Digits[byte >> 4];
				text += c_Digits[byte & 15];
			}
		}

		static bool Decode(std::string_view word, std::string& out)
		{
			if (word.empty() || word[0] != '=')
				return false;
			out.clear();
			for (size_t index = 1; index < word.size(); index++)
			{
				if (word[index] != '%')
				{
					out += word[index];
					continue;
				}
				// Two hex digits follow every '%'.
				uint64_t byte = 0;
				if (index + 2 >= word.size() || !ParseHex(word.substr(index + 1, 2), byte))
					return false;
				out += static_cast<char>(byte);
				index += 2;
			}
			return true;
		}

		static void AppendInt(std::string& text, int64_t value)
		{
			char buffer[24];
			const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
			text.append(buffer, result.ptr);
		}

		static void AppendHex(std::string& text, uint64_t value, int digits)
		{
			constexpr const char* c_Digits = "0123456789ABCDEF";
			for (int digit = digits - 1; digit >= 0; digit--)
				text += c_Digits[(value >> (digit * 4)) & 15u];
		}

		// A float as the 8 hex digits of its bits: exact, and the same whatever the locale.
		static void AppendFloat(std::string& text, float value)
		{
			uint32_t bits = 0;
			std::memcpy(&bits, &value, sizeof(bits));
			AppendHex(text, bits, 8);
		}

		static bool ParseHex(std::string_view word, uint64_t& out)
		{
			if (word.empty() || word.size() > 16)
				return false;
			const std::from_chars_result result = std::from_chars(word.data(), word.data() + word.size(), out, 16);
			return result.ec == std::errc() && result.ptr == word.data() + word.size();
		}

		static bool ParseFloat(std::string_view word, float& out)
		{
			uint64_t bits = 0;
			if (word.size() != 8 || !ParseHex(word, bits))
				return false;
			const uint32_t narrow = static_cast<uint32_t>(bits);
			std::memcpy(&out, &narrow, sizeof(out));
			return true;
		}
	private:
		std::map<std::string, Value> m_Values;
		std::map<uint64_t, EntityRecord> m_Entities;
		std::map<std::string, std::vector<uint64_t>> m_Tags;
	};

}
