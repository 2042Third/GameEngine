// Scripts of the Scripting.Helpers tests (StrataTests/src/Scripting/ScriptHelperTests.cpp): the SDK's gameplay helpers
// (Random, Timer, KeyRepeat and Motion in StrataScript/Gameplay.h, SaveData in StrataScript/SaveData.h).

#include "TestScripts.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;
using namespace ScriptTests;

// Random and Timer are plain computations: checked in OnCreate.
class HelperChecks : public CheckingScript
{
public:
	void OnCreate() override
	{
		CheckRandom();
		CheckTimer();
	}
private:
	void CheckRandom()
	{
		Random first(42);
		Random second(42);
		Random other(43);
		bool same = true;
		bool different = false;
		for (int index = 0; index < 100; index++)
		{
			const uint32_t value = first.NextUInt();
			same &= value == second.NextUInt();
			different |= value != other.NextUInt();
		}
		Expect(same, "a seed fixes the sequence");
		Expect(different, "other seeds give other sequences");

		// Saved seeds (replays, shared levels) keep their meaning: the sequence of a seed never changes.
		Random pinned(12345);
		Expect(pinned.NextUInt() == 1411482639u && pinned.NextUInt() == 3165192603u && pinned.NextUInt() == 3360792183u, "the sequence of seed 12345");
		first.Seed(42);
		Expect(first.NextUInt() == 3270867926u && first.NextUInt() == 1795671209u, "Seed restarts the sequence of seed 42");
		Random defaulted;
		Random zero(0);
		Expect(defaulted.NextUInt() == zero.NextUInt(), "the default seed is 0");

		Random dice(7);
		std::array<int32_t, 6> counts = {};
		bool inRange = true;
		for (int index = 0; index < 6000; index++)
		{
			const int32_t value = dice.Range(1, 6);
			if (value < 1 || value > 6)
				inRange = false;
			else
				counts[static_cast<size_t>(value - 1)]++;
		}
		bool uniform = true;
		for (const int32_t count : counts)
			uniform &= count > 850 && count < 1150;
		Expect(inRange, "Range(int) includes both bounds and nothing else");
		Expect(uniform, "Range(int) gives every value as often");
		Expect(dice.Range(5, 5) == 5, "a range of one value");
		const int32_t swapped = dice.Range(6, 1);
		Expect(swapped >= 1 && swapped <= 6, "the bounds may come in either order");
		bool negative = false;
		bool positive = false;
		for (int index = 0; index < 64; index++)
		{
			const int32_t value = dice.Range(std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max());
			negative |= value < 0;
			positive |= value > 0;
		}
		Expect(negative && positive, "the full integer range");

		float lowest = 1.0f;
		float highest = 0.0f;
		bool floatsInRange = true;
		for (int index = 0; index < 10000; index++)
		{
			const float value = dice.NextFloat();
			lowest = value < lowest ? value : lowest;
			highest = value > highest ? value : highest;
			const float ranged = dice.Range(-2.0f, 3.0f);
			floatsInRange &= value >= 0.0f && value < 1.0f && ranged >= -2.0f && ranged < 3.0f;
		}
		Expect(floatsInRange, "NextFloat lies in [0, 1), Range(float) in [min, max)");
		Expect(lowest < 0.01f && highest > 0.99f, "NextFloat covers its range");

		// Seed 6789416 starts with the largest draw, where min + (max - min) * unit rounds up to max.
		Random edge(6789416);
		Expect(edge.NextFloat() == 16777215.0f / 16777216.0f, "seed 6789416 starts with the largest NextFloat");
		edge.Seed(6789416);
		const float belowOneAndAHalf = edge.Range(1.0f, 1.5f);
		edge.Seed(6789416);
		const float belowHundred = edge.Range(100.0f, 100.25f);
		Expect(belowOneAndAHalf < 1.5f && belowOneAndAHalf > 1.4999f && belowHundred < 100.25f && belowHundred > 100.2499f,
			"Range(float) never returns max");
		edge.Seed(6789416);
		const float swappedFloat = edge.Range(1.5f, 1.0f);
		Expect(swappedFloat >= 1.0f && swappedFloat < 1.5f, "float bounds may come in either order");
		Expect(dice.Range(2.0f, 2.0f) == 2.0f, "equal float bounds give that value");
		bool finite = true;
		for (int index = 0; index < 64; index++)
			finite &= std::isfinite(dice.Range(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max()));
		Expect(finite, "Range(float) of the extreme bounds stays finite");

		int32_t never = 0;
		int32_t always = 0;
		int32_t quarter = 0;
		for (int index = 0; index < 4000; index++)
		{
			never += dice.Chance(0.0f) ? 1 : 0;
			always += dice.Chance(1.0f) ? 1 : 0;
			quarter += dice.Chance(0.25f) ? 1 : 0;
		}
		Expect(never == 0 && always == 4000 && quarter > 850 && quarter < 1150, "Chance");
	}

	void CheckTimer()
	{
		Timer idle;
		Expect(!idle.IsRunning() && idle.Update(1.0f) == 0, "a timer that never started");

		Timer once(1.0f);
		Expect(once.IsRunning() && once.GetRemaining() == 1.0f && once.GetProgress() == 0.0f, "a started timer");
		Expect(once.Update(0.5f) == 0 && Near(once.GetProgress(), 0.5f), "half way");
		Expect(once.Update(0.75f) == 1 && !once.IsRunning() && once.GetRemaining() == 0.0f && once.GetProgress() == 1.0f, "a one-shot timer elapses once and stops");
		Expect(once.Update(5.0f) == 0, "a stopped timer does not elapse");

		Timer repeating(0.25f, true);
		Expect(repeating.Update(0.375f) == 1 && repeating.IsRunning() && Near(repeating.GetRemaining(), 0.125f), "a repeating timer keeps the overshoot");
		Expect(repeating.Update(1.0f) == 4 && Near(repeating.GetRemaining(), 0.125f), "every period of a long step elapses");
		Expect(repeating.Update(std::numeric_limits<float>::quiet_NaN()) == 0 && repeating.Update(-1.0f) == 0
			&& repeating.Update(std::numeric_limits<float>::infinity()) == 0 && Near(repeating.GetRemaining(), 0.125f), "invalid steps change nothing");
		repeating.Stop();
		Expect(!repeating.IsRunning() && repeating.Update(1.0f) == 0, "Stop");
		repeating.Start(2.0f);
		Expect(repeating.IsRunning() && repeating.GetRemaining() == 2.0f && repeating.Update(2.0f) == 1 && !repeating.IsRunning(), "Start restarts, as a one-shot timer");

		Timer zero(0.0f, true);
		Timer negative(-1.0f);
		Timer notANumber(std::numeric_limits<float>::quiet_NaN(), true);
		Expect(!zero.IsRunning() && zero.Update(1.0f) == 0 && !negative.IsRunning() && negative.Update(1.0f) == 0 && !notANumber.IsRunning()
			&& notANumber.Update(1.0f) == 0, "timers without a positive duration do not run");
		Timer restarted(1.0f, true);
		restarted.Start(0.0f, true);
		Expect(!restarted.IsRunning() && restarted.Update(5.0f) == 0 && restarted.GetRemaining() == 0.0f, "starting without a duration stops a timer");

		Timer tiny(1e-6f, true);
		const int32_t elapsed = tiny.Update(1.0f);
		Expect(elapsed > 900000 && elapsed < 1100000 && tiny.IsRunning(), "huge counts are computed, not looped");
		Timer endless(std::numeric_limits<float>::infinity());
		Expect(endless.Update(1e30f) == 0 && endless.IsRunning() && endless.GetProgress() == 0.0f, "an infinite timer never elapses");
	}
};

ST_SCRIPT_CLASS(HelperChecks)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
}

// Motion's LookAt and SmoothDamp are plain computations: checked in OnCreate.
class MotionChecks : public CheckingScript
{
public:
	void OnCreate() override
	{
		CheckLookAt();
		CheckSmoothDamp();
	}
private:
	void CheckLookAt()
	{
		const glm::vec3 forward(0.0f, 0.0f, -1.0f);
		const glm::vec3 up(0.0f, 1.0f, 0.0f);
		const glm::quat ahead = Motion::LookAt(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(1.0f, 2.0f, -7.0f));
		Expect(Near(ahead, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)), "looking along -Z is no rotation");
		const glm::quat right = Motion::LookAt(glm::vec3(0.0f), glm::vec3(5.0f, 0.0f, 0.0f));
		Expect(Near(right * forward, glm::vec3(1.0f, 0.0f, 0.0f)) && Near(right * up, up), "LookAt turns -Z towards the target and keeps +Y up");
		const glm::vec3 target = glm::normalize(glm::vec3(2.0f, -1.0f, 3.0f));
		const glm::quat slanted = Motion::LookAt(glm::vec3(0.0f), target * 4.0f);
		Expect(Near(slanted * forward, target) && (slanted * up).y > 0.0f && Near(glm::dot(slanted * glm::vec3(1.0f, 0.0f, 0.0f), up), 0.0f),
			"a slanted target: no roll");
		const glm::quat straightUp = Motion::LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 3.0f, 0.0f));
		Expect(Near(straightUp * forward, up) && Near(glm::length(straightUp), 1.0f), "a target along up");
		Expect(Near(Motion::LookAt(glm::vec3(2.0f), glm::vec3(2.0f)), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)), "the same point: no rotation");
		const glm::quat sideways = Motion::LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		Expect(Near(sideways * up, glm::vec3(1.0f, 0.0f, 0.0f)), "another up rolls the rotation");
	}

	void CheckSmoothDamp()
	{
		constexpr float c_Step = 1.0f / 60.0f;
		float value = 0.0f;
		float velocity = 0.0f;
		bool rising = true;
		bool below = true;
		for (int frame = 0; frame < 120; frame++)
		{
			const float next = Motion::SmoothDamp(value, 10.0f, velocity, 0.3f, c_Step);
			rising &= next >= value;
			below &= next <= 10.0f;
			value = next;
		}
		Expect(rising && below, "SmoothDamp approaches without overshooting");
		Expect(Near(value, 10.0f, 0.01f), "SmoothDamp arrives in a few smooth times");
		Expect(velocity >= 0.0f && velocity < 0.1f, "the velocity settles");

		float limited = 0.0f;
		float limitedVelocity = 0.0f;
		for (int frame = 0; frame < 60; frame++)
			limited = Motion::SmoothDamp(limited, 100.0f, limitedVelocity, 0.5f, c_Step, 2.0f);
		Expect(limited > 0.5f && limited <= 2.0f + 1e-3f, "maxSpeed limits the speed");

		float still = 3.0f;
		float stillVelocity = 1.0f;
		Expect(Motion::SmoothDamp(still, 5.0f, stillVelocity, 0.2f, 0.0f) == 3.0f && stillVelocity == 1.0f, "a zero delta changes nothing");
		float pushed = 9.9f;
		float pushedVelocity = 50.0f;
		pushed = Motion::SmoothDamp(pushed, 10.0f, pushedVelocity, 0.2f, 0.1f);
		Expect(pushed == 10.0f && pushedVelocity == 0.0f, "a spring pushed past the target stops there");

		glm::vec3 position(0.0f);
		glm::vec3 positionVelocity(0.0f);
		const glm::vec3 goal(3.0f, -4.0f, 12.0f);
		bool closer = true;
		for (int frame = 0; frame < 120; frame++)
		{
			const glm::vec3 next = Motion::SmoothDamp(position, goal, positionVelocity, 0.25f, c_Step);
			closer &= glm::length(goal - next) <= glm::length(goal - position) + 1e-5f;
			position = next;
		}
		Expect(closer && Near(position, goal, 0.02f), "SmoothDamp of a vec3");
		glm::vec2 point(10.0f, 0.0f);
		glm::vec2 pointVelocity(0.0f);
		for (int frame = 0; frame < 120; frame++)
			point = Motion::SmoothDamp(point, glm::vec2(0.0f, 5.0f), pointVelocity, 0.25f, c_Step, 1000.0f);
		Expect(Near(point, glm::vec2(0.0f, 5.0f), 0.02f), "SmoothDamp of a vec2");

		float again = 0.0f;
		float againVelocity = 0.0f;
		float repeat = 0.0f;
		float repeatVelocity = 0.0f;
		for (int frame = 0; frame < 30; frame++)
		{
			again = Motion::SmoothDamp(again, 1.0f, againVelocity, 0.3f, c_Step);
			repeat = Motion::SmoothDamp(repeat, 1.0f, repeatVelocity, 0.3f, c_Step);
		}
		Expect(again == repeat && againVelocity == repeatVelocity, "the same steps give the same values");
	}
};

ST_SCRIPT_CLASS(MotionChecks)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
}

// Records the frames in which KeyRepeat (Space, a delay of 0.125 s, an interval of 0.0625 s) fires, as "<frame>," text.
class KeyRepeatProbe : public Script
{
public:
	std::string Fires;

	void OnUpdate(float deltaTime) override
	{
		if (m_Repeat.Update(deltaTime))
			Fires += std::to_string(Time::GetFrameIndex()) + ",";
	}
private:
	KeyRepeat m_Repeat { Key::Space, 0.125f, 0.0625f };
};

ST_SCRIPT_CLASS(KeyRepeatProbe)
{
	ST_SCRIPT_FIELD(Fires);
}

// SaveData: values round trip through its text bit-exactly, text that is not a save changes nothing (checked in OnCreate);
// over three updates, entities tagged "Coin" are made, recorded and written to a save file, then changed and restored from
// it, and the coin the save did not name is gone. The entity and transform handles it changes are const: their methods
// are.
class SaveDataChecks : public CheckingScript
{
public:
	int32_t Frame = 0;
	bool Done = false;

	void OnCreate() override
	{
		CheckValues();
	}

	void OnUpdate(float) override
	{
		Frame++;
		if (Frame == 1)
		{
			m_Kept = MakeCoin("Kept", glm::vec3(1.0f, 2.0f, 3.0f));
			m_Hidden = MakeCoin("Hidden", glm::vec3(4.0f, 0.0f, 0.0f));
			const Entity taken = MakeCoin("Taken", glm::vec3(5.0f, 0.0f, 0.0f));
			taken.Destroy();
			m_Taken = taken;
		}
		else if (Frame == 2)
		{
			Expect(!m_Taken.IsValid(), "a coin destroyed is gone the next frame");
			const Entity hidden = m_Hidden;
			hidden.SetActive(false);
			SaveData save;
			save.SetInt("Coins", 2);
			Expect(save.RecordEntities("Coin") == 2, "RecordEntities records the tag's two coins");
			Expect(save.HasEntity(m_Kept) && save.HasEntity(m_Hidden), "HasEntity");
			Expect(save.Write("Progress"), "Write");

			// What changes after the save: the kept coin moves and grows, the hidden one shows, and a coin appears where the save
			// had none (as the taken coin is back in a fresh run of the scene).
			const TransformComponent transform = m_Kept.GetTransform();
			transform.SetTranslation(glm::vec3(9.0f));
			transform.SetScale(glm::vec3(2.0f));
			hidden.SetActive(true);
			m_Again = MakeCoin("Again", glm::vec3(5.0f, 0.0f, 0.0f));

			SaveData loaded;
			Expect(loaded.Read("Progress"), "Read");
			Expect(loaded.ToText() == save.ToText(), "the save file holds the save");
			Expect(loaded.GetInt("Coins", 0) == 2, "a value read back");
			Expect(loaded.RestoreEntities("Coin") == 2, "RestoreEntities(tag) restores the two recorded coins");
			Expect(transform.GetTranslation() == glm::vec3(1.0f, 2.0f, 3.0f) && transform.GetScale() == glm::vec3(1.0f), "the kept coin is back as it was");
			Expect(!m_Hidden.IsActive(), "the hidden coin is hidden again");
			Expect(loaded.RestoreEntities() == 2, "RestoreEntities restores every recorded entity that exists");
			Expect(loaded.RestoreEntities("Gem") == 0, "a tag the save never recorded changes nothing");
			Expect(!loaded.RecordEntity(Entity()), "a null entity is not recorded");
			// A tag list naming an entity without its record (text written elsewhere) leaves that entity as it is.
			const Entity lone = Scene::CreateEntity("Lone");
			lone.SetTag("Lone");
			m_Lone = lone;
			SaveData unrecorded;
			std::array<char, 17> hex {};
			const std::to_chars_result written = std::to_chars(hex.data(), hex.data() + 16, lone.GetID(), 16);
			const std::string listOnly = "StrataSaveData 1\nt =Lone " + std::string(hex.data(), written.ptr) + "\n";
			Expect(unrecorded.FromText(listOnly), "a tag list without records is read");
			Expect(unrecorded.RestoreEntities("Lone") == 0, "a named entity without a record is not restored");
			// The component handles' setters are const too, as the entity's are.
			const Component transformValues = m_Kept.GetComponent("Transform");
			Expect(transformValues.Set("Translation", glm::vec3(1.0f, 2.0f, 3.0f)), "a const component handle sets a property");

			Expect(!loaded.Read("Missing") && loaded.GetInt("Coins", 0) == 2, "a missing save file changes nothing");
			Expect(Game::WriteSaveFile("Damaged", std::string_view("StrataSaveData 1\ni =Coins x\n")), "WriteSaveFile(Damaged)");
			Expect(!loaded.Read("Damaged") && loaded.GetInt("Coins", 0) == 2, "a damaged save file changes nothing");
		}
		else if (Frame == 3 && !Done)
		{
			Expect(!m_Again.IsValid(), "the coin the save did not name is destroyed");
			Expect(m_Kept.IsValid() && m_Hidden.IsValid(), "the recorded coins stay");
			Expect(m_Lone.IsValid(), "an entity the save names without a record stays");
			Done = true;
		}
	}
private:
	static Entity MakeCoin(std::string_view name, const glm::vec3& position)
	{
		const Entity coin = Scene::CreateEntity(name);
		coin.SetTag("Coin");
		coin.GetTransform().SetTranslation(position);
		return coin;
	}

	void CheckValues()
	{
		SaveData save;
		save.SetInt("Level", 3);
		save.SetInt("Lowest", std::numeric_limits<int64_t>::min());
		save.SetFloat("Tenth", 0.1f);
		save.SetFloat("Negative zero", -0.0f);
		save.SetFloat("Tiny", std::numeric_limits<float>::denorm_min());
		save.SetString("Name with spaces %", "line one\nline two = 100%");
		save.SetString("Empty", "");
		save.SetVector("Checkpoint", glm::vec3(1.5f, -2.25f, 1e-30f));
		const std::string text = save.ToText();
		Expect(text.rfind("StrataSaveData 1\n", 0) == 0, "the text starts with its header");

		SaveData copy;
		Expect(copy.FromText(text), "FromText reads ToText");
		Expect(copy.ToText() == text, "the same data gives the same text");
		Expect(copy.GetInt("Level") == std::optional<int64_t>(3) && copy.GetInt("Lowest") == std::numeric_limits<int64_t>::min(), "ints read back");
		Expect(copy.GetFloat("Tenth", 0.0f) == 0.1f && copy.GetFloat("Tiny", 0.0f) == std::numeric_limits<float>::denorm_min(), "floats read back exactly");
		Expect(std::signbit(copy.GetFloat("Negative zero", 1.0f)), "negative zero keeps its sign");
		Expect(copy.GetString("Name with spaces %", "") == "line one\nline two = 100%", "keys and strings with spaces, newlines and % read back");
		Expect(copy.GetString("Empty") == std::optional<std::string>(std::string()), "an empty string reads back");
		Expect(copy.GetVector("Checkpoint", glm::vec3(0.0f)) == glm::vec3(1.5f, -2.25f, 1e-30f), "vectors read back");
		Expect(!copy.GetInt("Tenth") && !copy.GetFloat("Level") && !copy.GetString("Checkpoint"), "a key of another type reads as nothing");
		Expect(copy.GetInt("Missing", 7) == 7 && !copy.Has("Missing"), "a missing key gives the fallback");

		save.SetString("Level", "three");
		Expect(!save.GetInt("Level") && save.GetString("Level", "") == "three", "setting a key replaces its type");
		Expect(save.Remove("Level") && !save.Has("Level") && !save.Remove("Level"), "Remove");

		// Text that is not a save (or is cut short) changes nothing.
		bool refused = true;
		for (const char* bad : { "", "hello\n", "StrataSaveData 2\n", "StrataSaveData 1\ni =A 1", "StrataSaveData 1\ni =A x\n", "StrataSaveData 1\nf =A 3f80\n",
				 "StrataSaveData 1\ns A b\n", "StrataSaveData 1\ns =A =%4\n", "StrataSaveData 1\ne 12 1\n", "StrataSaveData 1\nq =A 1\n",
				 "StrataSaveData 1\nt =Coin XYZ\n", "StrataSaveData 1\nv =A 00000000 00000000\n" })
			refused = refused && !copy.FromText(bad) && copy.ToText() == text;
		Expect(refused, "text that is not a save changes nothing");
		Expect(copy.FromText("StrataSaveData 1\n") && copy.ToText() == "StrataSaveData 1\n", "an empty save");
		copy.SetInt("Again", 1);
		copy.Clear();
		Expect(copy.ToText() == "StrataSaveData 1\n", "Clear");
	}

	Entity m_Kept;
	Entity m_Hidden;
	Entity m_Taken;
	Entity m_Again;
	Entity m_Lone;
};

ST_SCRIPT_CLASS(SaveDataChecks)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Frame);
	ST_SCRIPT_FIELD(Done);
}

// SaveData across runs of one scene (the action audit's finding 11: collected coins stay gone after a restart). The first
// run, without a save file, collects the coin named "Taken", pushes "Pushed" and saves; a fresh run of the scene restores
// the save. The coins were made with the scene, so their ids are the same in both runs. Frame counts the updates.
class SaveAcrossRuns : public CheckingScript
{
public:
	int32_t Frame = 0;
	bool Saved = false;
	bool Restored = false;

	void OnUpdate(float) override
	{
		Frame++;
		if (Frame == 1)
		{
			SaveData loaded;
			if (loaded.Read("AcrossRuns"))
			{
				Expect(loaded.RestoreEntities("Coin") == 2, "the second run restores the two coins the first one saved");
				Restored = true;
				return;
			}
			for (const Entity coin : Scene::FindEntitiesByTag("Coin"))
			{
				if (coin.GetName() == "Taken")
					coin.Destroy();
				else if (coin.GetName() == "Pushed")
					coin.GetTransform().SetTranslation(glm::vec3(7.0f, 8.0f, 9.0f));
			}
		}
		else if (Frame == 2 && !Restored)
		{
			// The collected coin is gone since the end of the last frame.
			SaveData save;
			Expect(save.RecordEntities("Coin") == 2, "the first run records the two coins left");
			Expect(save.Write("AcrossRuns"), "the first run writes its save");
			Saved = true;
		}
	}
};

ST_SCRIPT_CLASS(SaveAcrossRuns)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Frame);
	ST_SCRIPT_FIELD(Saved);
	ST_SCRIPT_FIELD(Restored);
}
