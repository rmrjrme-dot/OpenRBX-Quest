#pragma once

#include <aaudio/AAudio.h>
#include <android/asset_manager.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace quest {

class QuestAudio
{
public:
	QuestAudio() = default;
	~QuestAudio();

	bool initialize(AAssetManager* assetManager);
	void setWalking(bool walking);
	void playJump(float pan);
	void playCollision(float pan);
	void shutdown();

private:
	enum class ClipIndex : std::size_t
	{
		Collision,
		Jump,
		Walk,
		Count,
	};

	struct Clip
	{
		std::vector<std::int16_t> samples;
		int32_t sampleRate = 0;
	};

	struct Voice
	{
		double playbackPosition = 0.0;
		float pan = 0.0f;
		bool playing = false;
	};

	static aaudio_data_callback_result_t dataCallback(
		AAudioStream* stream,
		void* userData,
		void* audioData,
		int32_t numFrames
	);

	bool loadWave(AAssetManager* assetManager, const char* path, Clip& clip);

	AAudioStream* m_stream = nullptr;
	std::array<Clip, static_cast<std::size_t>(ClipIndex::Count)> m_clips;
	std::array<Voice, static_cast<std::size_t>(ClipIndex::Count)> m_voices;
	std::atomic<bool> m_walkingRequested{false};
	std::atomic<bool> m_jumpRequested{false};
	std::atomic<bool> m_collisionRequested{false};
	std::atomic<float> m_jumpPan{0.0f};
	std::atomic<float> m_collisionPan{0.0f};
};

} // namespace quest
