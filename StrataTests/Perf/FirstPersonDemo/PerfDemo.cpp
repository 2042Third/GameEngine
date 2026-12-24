// Test code: ExportFirstPersonDemo (StrataTests/src/Perf/FirstPersonDemo.cpp) puts this script into a copy of the First
// Person Kit, on an entity of its level, and starts the game in that level. It starts the level's own demo (DemoTour: the
// player walks to the lever, pulls it, opens the door and walks into the room) once the level has run SettleSeconds, and ends
// the game after DemoSeconds of it. StrataRuntime's --seconds is no way to end a measured run: it turns off the
// interpolation between fixed steps, so above 60 frames per second most frames would show nothing new and be cheap.

#include "FirstPerson.h"

using namespace Strata;

class PerfDemo : public Script
{
public:
	float SettleSeconds = 0.0f;
	float DemoSeconds = 0.0f;

	void OnCreate() override
	{
		// As fast as the GPU draws: a paced GPU lowers its clocks.
		Game::SetVSync(false);
	}

	void OnUpdate(float) override
	{
		if (m_Finished)
			return;
		m_Seconds += Time::GetUnscaledDeltaTime();
		if (!m_Started)
		{
			if (m_Seconds < SettleSeconds)
				return;
			FirstPerson::SetDemo(true);
			m_Started = true;
			m_Seconds = 0.0f;
			Log::Info("PerfDemo: the demo starts");
			return;
		}
		// Any input ends the demo (DemoTour), and so does a step it cannot do: the run then measured something else.
		const bool interrupted = !FirstPerson::IsDemo();
		if (!interrupted && m_Seconds < DemoSeconds)
			return;
		m_Finished = true;
		if (interrupted)
			Log::Info("PerfDemo: the demo was interrupted after ", m_Seconds, " s");
		else
			Log::Info("PerfDemo: the demo played ", m_Seconds, " s");
		Game::Quit(0);
	}
private:
	float m_Seconds = 0.0f;
	bool m_Started = false;
	bool m_Finished = false;
};

ST_SCRIPT_CLASS(PerfDemo)
{
	ST_SCRIPT_FIELD(SettleSeconds);
	ST_SCRIPT_FIELD(DemoSeconds);
}
