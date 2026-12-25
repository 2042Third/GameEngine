# Sound

Sounds are clips you import, played by Audio Source components and by scripts. This guide is for people working in the
editor; the Developer Guide's "Audio" section explains how the engine does it, and the [scripting
skill](../../.claude/skills/strata-scripting/SKILL.md) ("Audio") lists every call scripts have.

Sound plays only while the game plays: in the editor the scene is silent, Pause pauses its sound and Stop ends it. Every
sound the game plays pauses and stops with its scene.

## Clips

An audio clip is a sound file in the project: **WAV**, **MP3**, **FLAC** or **Ogg Vorbis**. Drop the file into the
Content Browser (or put it in the `Assets` folder) and it is imported. Select it to see it in the **Asset** tab: its
waveform and length, a **Play** button to listen to it (the preview belongs to no scene, so it plays while you edit),
and its import settings.

The one import setting is **Load Mode**:

- **Decompressed** decodes the whole clip once when it loads, so it starts at once and costs nothing to play. Use it for
  short sounds: footsteps, impacts, clicks, gunshots. It takes memory for every second it lasts (about 350 KB a second
  of CD-quality stereo).
- **Streamed** keeps the file as it is and decodes it while it plays. Use it for music and long ambience: a three-minute
  song takes the size of its file, not 60 MB.

New files larger than 1 MiB start Streamed, smaller ones Decompressed. Change it in the Asset tab; the clip is imported
again. Any sample rate and mono or stereo files work: the engine converts them as they play.

## The Audio Source

An **Audio Source** component (Add Component > Audio) plays a clip from its entity:

- **Clip**: the clip it plays. Drag one from the Content Browser onto the field.
- **Group**: which of the players' volume sliders it follows (below): **Music** for the score, **Effects** for everything
  else.
- **Volume** (1 is the clip as it is, up to 4) and **Pitch** (1 is the clip's own speed; 2 an octave up and twice as
  fast, 0.5 an octave down).
- **Loop**: plays again from the start when it ends (music, an engine's hum, a fire's crackle).
- **Play On Start**: starts when the game starts or the entity appears. Clear it for sounds a script starts.
- **Spatial**: heard from where the entity is (below). Clear it for music and other sounds heard the same everywhere.
- **Min Distance**, **Max Distance** and **Rolloff**: how a spatial sound fades with distance (below).

A source moves with its entity. A clip that is not loaded yet when the source should start begins once it is.

### 3D sound and falloff

A spatial source is heard from its entity's position by the **listener**: the entity with an **Audio Listener**
component (Add Component > Audio), or, when the scene has none, the primary camera. A first-person game needs no
listener of its own; a third-person game may put one on the player, so that what is near the character sounds near. The
listener hears which side a sound comes from, and sounds of moving bodies change pitch as they pass (the Doppler
effect).

Within **Min Distance** (1 m) the sound plays at its full volume. Beyond it the volume falls with distance, as sound
does in the open: at twice the Min Distance it is half as loud, at ten times a tenth (with **Rolloff** 1; 2 makes it
fall twice as fast, 0.5 half as fast, and 0 never). The fall stops at **Max Distance** (50 m): farther away the sound
keeps the volume it had there, a fiftieth with the defaults, so it does not cut out. For a sound that must not be heard
far away, such as a small fountain, lower Max Distance and raise Rolloff; for a loud one, such as a waterfall, raise Min
Distance, so it fills the area around it.

## Sound from scripts

Scripts play their entity's source and fire one-shots:

```cpp
AudioSource music = GetEntity().GetAudioSource();
music.Play();            // Also resumes after Pause
music.Pause();
music.Stop();            // And rewinds
music.Seek(30.0f);       // Seconds into the clip
if (music.IsPlaying()) {}
```

A **one-shot** plays a clip once without an Audio Source: a pickup's chime, a menu's click, a footstep, an impact. Give
the script a field for the clip (its Inspector then takes a clip), and ask for it early, so that it is loaded when it
plays:

```cpp
class Pickup : public Script
{
public:
	AssetHandle Chime;

	void OnCreate() override
	{
		Assets::RequestLoad(Chime);    // A clip that takes longer than a quarter second to load is not played
	}

	void OnTriggerEnter(const Collision& collision) override
	{
		Audio::PlayOneShotAt(Chime, GetTransform().GetWorldPosition()); // Heard from there
		GetEntity().Destroy();
	}
};

ST_SCRIPT_CLASS(Pickup)
{
	ST_SCRIPT_FIELD(Chime);
}
```

`Audio::PlayOneShot(clip, volume, pitch)` plays it the same everywhere (interface sounds); `PlayOneShotAt` from a place,
with the default falloff. Up to 64 one-shots play at once; a 65th cuts the oldest off. Vary the pitch a little (a
`Random` field's `Range(0.9f, 1.1f)`) for sounds that repeat, such as footsteps, so that they do not sound mechanical.
The First Person kit's `ImpactSound` script plays a crate's thud as loud as it hits. A one-shot is an effect; a musical
sting takes `AudioGroup::Music` as its last argument.

The editor's Pause pauses every sound of the game. A pause menu that sets the time scale to 0 does not stop sound: pause
or stop the sources your pause menu should silence.

## The players' volume

Players expect sliders for the whole volume, the music and the effects. Three calls are all they need:

```cpp
Audio::SetMasterVolume(0.8f);                       // Everything the game plays
Audio::SetGroupVolume(AudioGroup::Music, 0.5f);     // The sources whose Group is Music
Audio::SetGroupVolume(AudioGroup::Effects, 1.0f);   // Every other sound
```

1 is unchanged and 0 silent. A sound is heard at its own volume times its group's times the master volume, and the ones
playing change at once. The volumes hold for the rest of the run, through every scene. The engine does not keep them
between runs, so keep them in a save file and set them again when the game starts ([Saving.md](Saving.md)); the First
Person kit's settings menu does exactly this. In the editor, Stop gives the editor back its own volumes.

## Testing sound

Tests and agents hear a game without speakers: `audio.state`, while the game plays in the editor, lists every sound
playing (its clip, entity, group, volume, position and time), the listener, the master volume and the groups' volumes. The [editor automation
skill](../../.claude/skills/strata-editor-automation/SKILL.md) has the details.
