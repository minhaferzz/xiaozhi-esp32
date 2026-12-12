#pragma once

class AudioCodec;

// Plays a ~20 s sequence of test tones straight to the speaker, to check an enclosure:
//   1. chime                 - is the speaker working at all
//   2. tone steps 100-6400 Hz - which notes are weak, buzz or rattle the case
//   3. sweep 80 Hz -> 12 kHz  - the same, continuously (the log prints the frequency)
//   4. 1 kHz loudness steps   - where it starts to distort
//   5. the stock "success" sound through the normal playback path
//
// The test waits until the robot is idle and nothing is playing (up to two minutes),
// and stops early if a conversation starts. Each part is logged with the tag
// "SpeakerTest", so with a serial monitor open you can match a rattle to a frequency.
namespace SpeakerTest {

// Starts the test on its own task. Returns false if one is already running.
bool Start(AudioCodec* codec);

}  // namespace SpeakerTest
