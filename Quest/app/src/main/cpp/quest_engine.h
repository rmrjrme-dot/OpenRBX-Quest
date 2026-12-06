#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "util/KeyCode.h"

struct AAssetManager;

namespace RBX {
class DataModel;
class UserInputBase;
}

namespace quest {

enum class SpecialMeshType : int
{
	None = -1,
	Head = 0,
	Torso = 1,
	Wedge = 2,
	Sphere = 3,
	Cylinder = 4,
	File = 5,
	Brick = 6,
};

struct EnginePart
{
	std::array<float, 16> model{};
	std::array<float, 3> color{};
	float alpha = 1.0f;
	int shape = 1;
	SpecialMeshType specialMeshType = SpecialMeshType::None;
	bool studsSurface = false;
	bool faceDecal = false;
};

struct EngineStatus
{
	std::string dataModelName;
	std::string localPlayerName;
	std::array<float, 3> ambientTop{0.55f, 0.65f, 0.82f};
	std::array<float, 3> ambientBottom{0.32f, 0.43f, 0.27f};
	std::array<float, 3> lightColor{0.95f, 0.92f, 0.82f};
	std::size_t workspacePartCount = 0;
	std::size_t characterPartCount = 0;
	std::uint64_t simulationStep = 0;
	std::array<float, 3> playerHeadPosition{};
	float humanoidHealth = 0.0f;
	float humanoidMaxHealth = 0.0f;
	bool runServiceRunning = false;
	bool localPlayerFound = false;
	bool humanoidCharacterFound = false;
	bool playerHeadFound = false;
	bool playerJumping = false;
	bool humanoidHealthAvailable = false;
};

class QuestEngine
{
public:
	QuestEngine();
	~QuestEngine();

	bool initialize(AAssetManager* assetManager, const char* internalDataPath);
	void shutdown();
	void updateInput(
		float moveX,
		float moveY,
		float turnX,
		float turnY,
		bool primary,
		bool secondary,
		bool jump,
		float deltaSeconds
	);
	std::vector<EnginePart> snapshotParts() const;
	EngineStatus status() const;
	bool cameraPose(float position[3], float& heading) const;

private:
	class Input;

	std::shared_ptr<RBX::DataModel> m_dataModel;
	std::unique_ptr<Input> m_input;
	bool m_primaryPressed = false;
	bool m_secondaryPressed = false;
};

} // namespace quest
