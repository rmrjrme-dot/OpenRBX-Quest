#include "quest_audio.h"

#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace quest {
namespace {

constexpr char logTag[] = "OpenRBXQuest";

uint16_t readU16(const uint8_t* bytes)
{
	return static_cast<uint16_t>(bytes[0]) | static_cast<uint16_t>(bytes[1] << 8);
}

uint32_t readU32(const uint8_t* bytes)
{
	return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
		   (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

bool hasFourCc(const uint8_t* bytes, const char* value)
{
	return std::memcmp(bytes, value, 4) == 0;
}

void logAudioError(const char* operation, aaudio_result_t result)
{
	__android_log_print(
		ANDROID_LOG_ERROR,
		logTag,
		"%s failed: %s (%d)",
		operation,
		AAudio_convertResultToText(result),
		result
	);
}

} // namespace

QuestAudio::~QuestAudio()
{
	shutdown();
}

bool QuestAudio::loadWave(AAssetManager* assetManager, const char* path, Clip& clip)
{
	if (!assetManager) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Android asset manager is unavailable for audio");
		return false;
	}

	AAsset* asset = AAssetManager_open(assetManager, path, AASSET_MODE_BUFFER);
	if (!asset) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not open bundled audio: %s", path);
		return false;
	}

	const off64_t assetLength = AAsset_getLength64(asset);
	if (assetLength < 12 || assetLength > std::numeric_limits<int32_t>::max()) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Bundled audio has an invalid size: %s", path);
		AAsset_close(asset);
		return false;
	}

	std::vector<uint8_t> bytes(static_cast<size_t>(assetLength));
	size_t bytesRead = 0;
	while (bytesRead < bytes.size()) {
		const int count = AAsset_read(asset, bytes.data() + bytesRead, bytes.size() - bytesRead);
		if (count <= 0) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not read bundled audio: %s", path);
			AAsset_close(asset);
			return false;
		}
		bytesRead += static_cast<size_t>(count);
	}
	AAsset_close(asset);

	if (!hasFourCc(bytes.data(), "RIFF") || !hasFourCc(bytes.data() + 8, "WAVE")) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Bundled audio is not a RIFF/WAVE file: %s", path);
		return false;
	}

	uint16_t format = 0;
	uint16_t channels = 0;
	uint16_t bitsPerSample = 0;
	size_t dataOffset = 0;
	size_t dataLength = 0;
	size_t offset = 12;
	while (offset + 8 <= bytes.size()) {
		const uint8_t* chunk = bytes.data() + offset;
		const uint32_t chunkLength = readU32(chunk + 4);
		const size_t chunkDataOffset = offset + 8;
		if (chunkLength > bytes.size() - chunkDataOffset) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Bundled WAV contains a truncated chunk: %s", path);
			return false;
		}
		if (hasFourCc(chunk, "fmt ") && chunkLength >= 16) {
			format = readU16(bytes.data() + chunkDataOffset);
			channels = readU16(bytes.data() + chunkDataOffset + 2);
			clip.sampleRate = static_cast<int32_t>(readU32(bytes.data() + chunkDataOffset + 4));
			bitsPerSample = readU16(bytes.data() + chunkDataOffset + 14);
		}
		else if (hasFourCc(chunk, "data")) {
			dataOffset = chunkDataOffset;
			dataLength = chunkLength;
		}
		offset = chunkDataOffset + chunkLength + (chunkLength & 1u);
	}

	const size_t bytesPerSample = bitsPerSample / 8;
	if (format != 1 || channels != 1 || (bitsPerSample != 8 && bitsPerSample != 16) ||
		clip.sampleRate <= 0 || dataLength < bytesPerSample || dataLength % bytesPerSample != 0) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"Bundled WAV must be mono 8-bit or 16-bit PCM (format=%u, channels=%u, bits=%u): %s",
			format,
			channels,
			bitsPerSample,
			path
		);
		return false;
	}

	if (bitsPerSample == 8) {
		clip.samples.resize(dataLength);
		for (size_t i = 0; i < clip.samples.size(); ++i) {
			clip.samples[i] = static_cast<std::int16_t>((static_cast<int>(bytes[dataOffset + i]) - 128) * 256);
		}
	}
	else {
		clip.samples.resize(dataLength / sizeof(std::int16_t));
		for (size_t i = 0; i < clip.samples.size(); ++i) {
			clip.samples[i] =
				static_cast<std::int16_t>(readU16(bytes.data() + dataOffset + i * sizeof(std::int16_t)));
		}
	}
	return true;
}

bool QuestAudio::initialize(AAssetManager* assetManager)
{
	if (m_stream) {
		return true;
	}
	if (!loadWave(assetManager, "quest-content/sounds/collide.wav", m_clips[static_cast<size_t>(ClipIndex::Collision)]) ||
		!loadWave(assetManager, "quest-content/sounds/jump.wav", m_clips[static_cast<size_t>(ClipIndex::Jump)]) ||
		!loadWave(assetManager, "quest-content/sounds/walk.wav", m_clips[static_cast<size_t>(ClipIndex::Walk)])) {
		return false;
	}

	AAudioStreamBuilder* builder = nullptr;
	aaudio_result_t result = AAudio_createStreamBuilder(&builder);
	if (result != AAUDIO_OK) {
		logAudioError("AAudio_createStreamBuilder", result);
		return false;
	}

	AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
	AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
	AAudioStreamBuilder_setChannelCount(builder, 2);
	AAudioStreamBuilder_setSampleRate(builder, 0);
	AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
	AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SONIFICATION);
	AAudioStreamBuilder_setDataCallback(builder, dataCallback, this);
	result = AAudioStreamBuilder_openStream(builder, &m_stream);
	AAudioStreamBuilder_delete(builder);
	if (result != AAUDIO_OK) {
		logAudioError("Opening the Quest audio stream", result);
		m_stream = nullptr;
		return false;
	}
	if (AAudioStream_getFormat(m_stream) != AAUDIO_FORMAT_PCM_I16 ||
		AAudioStream_getChannelCount(m_stream) != 2 || AAudioStream_getSampleRate(m_stream) <= 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Quest collision audio stream has an unsupported format");
		shutdown();
		return false;
	}

	result = AAudioStream_requestStart(m_stream);
	if (result != AAUDIO_OK) {
		logAudioError("Starting the Quest collision audio stream", result);
		shutdown();
		return false;
	}
	return true;
}

void QuestAudio::setWalking(bool walking)
{
	if (m_stream) {
		m_walkingRequested.store(walking, std::memory_order_release);
	}
}

void QuestAudio::playJump(float pan)
{
	if (m_stream) {
		m_jumpPan.store(std::clamp(pan, -1.0f, 1.0f), std::memory_order_relaxed);
		m_jumpRequested.store(true, std::memory_order_release);
	}
}

void QuestAudio::playCollision(float pan)
{
	if (m_stream) {
		m_collisionPan.store(std::clamp(pan, -1.0f, 1.0f), std::memory_order_relaxed);
		m_collisionRequested.store(true, std::memory_order_release);
	}
}

void QuestAudio::shutdown()
{
	if (m_stream) {
		const aaudio_result_t stopResult = AAudioStream_requestStop(m_stream);
		if (stopResult != AAUDIO_OK && stopResult != AAUDIO_ERROR_INVALID_STATE) {
			logAudioError("Stopping the Quest collision audio stream", stopResult);
		}
		const aaudio_result_t closeResult = AAudioStream_close(m_stream);
		if (closeResult != AAUDIO_OK) {
			logAudioError("Closing the Quest collision audio stream", closeResult);
		}
		m_stream = nullptr;
	}
	for (Clip& clip : m_clips) {
		clip.samples.clear();
		clip.sampleRate = 0;
	}
	for (Voice& voice : m_voices) {
		voice = {};
	}
	m_walkingRequested.store(false, std::memory_order_relaxed);
	m_jumpRequested.store(false, std::memory_order_relaxed);
	m_collisionRequested.store(false, std::memory_order_relaxed);
	m_jumpPan.store(0.0f, std::memory_order_relaxed);
	m_collisionPan.store(0.0f, std::memory_order_relaxed);
}

aaudio_data_callback_result_t QuestAudio::dataCallback(
	AAudioStream* stream,
	void* userData,
	void* audioData,
	int32_t numFrames
)
{
	auto* audio = static_cast<QuestAudio*>(userData);
	auto* output = static_cast<std::int16_t*>(audioData);
	if (!audio || !output || numFrames <= 0) {
		return AAUDIO_CALLBACK_RESULT_CONTINUE;
	}

	const size_t collisionIndex = static_cast<size_t>(ClipIndex::Collision);
	const size_t jumpIndex = static_cast<size_t>(ClipIndex::Jump);
	const size_t walkIndex = static_cast<size_t>(ClipIndex::Walk);
	const auto startVoice = [&audio](size_t index, float pan = 0.0f) {
		audio->m_voices[index].playbackPosition = 0.0;
		audio->m_voices[index].pan = pan;
		audio->m_voices[index].playing = true;
	};
	if (audio->m_collisionRequested.exchange(false, std::memory_order_acquire)) {
		startVoice(collisionIndex, audio->m_collisionPan.load(std::memory_order_relaxed));
	}
	if (audio->m_jumpRequested.exchange(false, std::memory_order_acquire)) {
		startVoice(jumpIndex, audio->m_jumpPan.load(std::memory_order_relaxed));
	}
	if (audio->m_walkingRequested.load(std::memory_order_acquire)) {
		if (!audio->m_voices[walkIndex].playing) {
			startVoice(walkIndex);
		}
	}
	else {
		audio->m_voices[walkIndex] = {};
	}

	const int32_t outputRate = AAudioStream_getSampleRate(stream);
	const auto sampleVoice = [outputRate](Voice& voice, const Clip& clip, bool loop) {
		if (!voice.playing || clip.samples.empty() || outputRate <= 0) {
			return 0.0f;
		}
		const double sampleCount = static_cast<double>(clip.samples.size());
		if (voice.playbackPosition >= sampleCount) {
			if (loop) {
				voice.playbackPosition = std::fmod(voice.playbackPosition, sampleCount);
			}
			else {
				voice.playing = false;
				return 0.0f;
			}
		}
		const size_t sampleIndex = static_cast<size_t>(voice.playbackPosition);
		const size_t nextIndex = std::min(sampleIndex + 1, clip.samples.size() - 1);
		const double fraction = voice.playbackPosition - sampleIndex;
		const double sample =
			clip.samples[sampleIndex] * (1.0 - fraction) + clip.samples[nextIndex] * fraction;
		voice.playbackPosition += static_cast<double>(clip.sampleRate) / outputRate;
		return static_cast<float>(sample / 32768.0);
	};
	const auto leftGain = [](float pan) { return pan > 0.0f ? 1.0f - pan : 1.0f; };
	const auto rightGain = [](float pan) { return pan < 0.0f ? 1.0f + pan : 1.0f; };
	for (int32_t frame = 0; frame < numFrames; ++frame) {
		const float walk = sampleVoice(audio->m_voices[walkIndex], audio->m_clips[walkIndex], true) * 0.4f;
		const Voice& jumpVoice = audio->m_voices[jumpIndex];
		const float jump =
			sampleVoice(audio->m_voices[jumpIndex], audio->m_clips[jumpIndex], false) * 0.85f;
		const Voice& collisionVoice = audio->m_voices[collisionIndex];
		const float collision =
			sampleVoice(audio->m_voices[collisionIndex], audio->m_clips[collisionIndex], false) * 0.6f;
		const float left = walk + jump * leftGain(jumpVoice.pan) + collision * leftGain(collisionVoice.pan);
		const float right = walk + jump * rightGain(jumpVoice.pan) + collision * rightGain(collisionVoice.pan);
		output[frame * 2] = static_cast<std::int16_t>(
			std::clamp(left * 32767.0f, -32768.0f, 32767.0f)
		);
		output[frame * 2 + 1] = static_cast<std::int16_t>(
			std::clamp(right * 32767.0f, -32768.0f, 32767.0f)
		);
	}
	return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

} // namespace quest
