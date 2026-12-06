#include "quest_engine.h"

#include <android/asset_manager.h>
#include <android/log.h>

#include "network/Player.h"
#include "network/Players.h"
#include "security/SecurityContext.h"
#include "util/NormalId.h"
#include "util/SurfaceType.h"
#include "util/ContentProvider.h"
#include "util/RunStateOwner.h"
#include "util/UIEvent.h"
#include "util/UserInputBase.h"
#include "humanoid/Humanoid.h"
#include "v8datamodel/Camera.h"
#include "v8datamodel/custommesh.h"
#include "v8datamodel/DataModel.h"
#include "v8datamodel/Decal.h"
#include "v8datamodel/Lighting.h"
#include "v8datamodel/ModelInstance.h"
#include "v8datamodel/PartInstance.h"
#include "v8datamodel/UserController.h"
#include "v8datamodel/Workspace.h"
#include "v8tree/Service.h"
#include "v8world/Primitive.h"

#include <G3D/CoordinateFrame.h>
#include <G3D/Vector2.h>
#include <G3D/Vector2int16.h>
#include <G3D/Vector3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace quest {
namespace {

constexpr char logTag[] = "OpenRBXQuest";

bool copyBundledAsset(AAssetManager* assetManager, const std::filesystem::path& destinationRoot, const char* assetPath)
{
	AAsset* asset = AAssetManager_open(assetManager, assetPath, AASSET_MODE_STREAMING);
	if (!asset) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not open required Play Solo asset: %s", assetPath);
		return false;
	}

	constexpr std::string_view assetPrefix = "quest-content/";
	const std::string_view fullAssetPath(assetPath);
	if (!fullAssetPath.starts_with(assetPrefix)) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Unexpected Play Solo asset path: %s", assetPath);
		AAsset_close(asset);
		return false;
	}
	const std::filesystem::path relativePath(fullAssetPath.substr(assetPrefix.size()));
	const std::filesystem::path destination = destinationRoot / relativePath;
	std::error_code error;
	std::filesystem::create_directories(destination.parent_path(), error);
	if (error) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"Could not create runtime asset directory %s: %s",
			destination.parent_path().c_str(),
			error.message().c_str()
		);
		AAsset_close(asset);
		return false;
	}

	std::ofstream output(destination, std::ios::binary | std::ios::trunc);
	if (!output) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"Could not write runtime asset file: %s",
			destination.c_str()
		);
		AAsset_close(asset);
		return false;
	}

	std::array<char, 4096> buffer{};
	for (;;) {
		const int bytesRead = AAsset_read(asset, buffer.data(), buffer.size());
		if (bytesRead < 0) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not read required asset: %s", assetPath);
			AAsset_close(asset);
			return false;
		}
		if (bytesRead == 0) {
			break;
		}
		output.write(buffer.data(), bytesRead);
		if (!output) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not copy required asset: %s", assetPath);
			AAsset_close(asset);
			return false;
		}
	}

	AAsset_close(asset);
	output.close();
	if (!output) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not finish writing required asset: %s", assetPath);
		return false;
	}
	return true;
}

bool stagePlaySoloContent(AAssetManager* assetManager, const char* internalDataPath, std::string& contentPath)
{
	if (!assetManager || !internalDataPath || internalDataPath[0] == '\0') {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Android assets or app data path are unavailable");
		return false;
	}

	const std::filesystem::path root = std::filesystem::path(internalDataPath) / "openrbx-content";
	constexpr const char* playerAssets[] = {
		"quest-content/fonts/character.rbxm",
		"quest-content/fonts/humanoidAnimate.rbxm",
		"quest-content/fonts/humanoidHealth.rbxm",
		"quest-content/fonts/humanoidSound.rbxm",
	};
	for (const char* assetPath : playerAssets) {
		if (!copyBundledAsset(assetManager, root, assetPath)) {
			return false;
		}
	}

	contentPath = root.string();
	return true;
}

} // namespace

class QuestEngine::Input final : public RBX::UserInputBase
{
public:
	void setWrapMode(WrapMode mode) override { m_wrapMode = mode; }
	WrapMode getWrapMode() const override { return m_wrapMode; }
	void centerCursor() override {}
	bool keyDown(SDLKey key) const override
	{
		const int index = static_cast<int>(key);
		return index >= SDLK_FIRST && index < SDLK_LAST &&
			   m_keyStates[static_cast<std::size_t>(index)].load();
	}
	void setKeyState(SDLKey key, bool down) override
	{
		const int index = static_cast<int>(key);
		if (index >= SDLK_FIRST && index < SDLK_LAST) {
			m_keyStates[static_cast<std::size_t>(index)].store(down);
		}
	}
	void setMovement(float moveX, float moveY, bool jump)
	{
		setKeyState(SDLK_a, moveX < -0.15f);
		setKeyState(SDLK_d, moveX > 0.15f);
		setKeyState(SDLK_s, moveY < -0.15f);
		setKeyState(SDLK_w, moveY > 0.15f);
		setKeyState(SDLK_SPACE, jump);
	}

protected:
	G3D::Vector2 getCursorPosition() override { return G3D::Vector2(512.0f, 512.0f); }

private:
	WrapMode m_wrapMode = WRAP_AUTO;
	std::array<std::atomic<bool>, SDLK_LAST> m_keyStates{};
};

QuestEngine::QuestEngine() = default;

QuestEngine::~QuestEngine()
{
	shutdown();
}

bool QuestEngine::initialize(AAssetManager* assetManager, const char* internalDataPath)
{
	if (m_dataModel) {
		return true;
	}

	const auto initializationStarted = std::chrono::steady_clock::now();
	const auto contentStagingStarted = initializationStarted;
	std::string contentPath;
	if (!stagePlaySoloContent(assetManager, internalDataPath, contentPath)) {
		return false;
	}
	const auto contentStagingMs = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - contentStagingStarted
	).count();
	__android_log_print(ANDROID_LOG_INFO, logTag, "Play Solo content staging took %lld ms", static_cast<long long>(contentStagingMs));
	RBX::ContentProvider::singleton().setAssetFolder(contentPath.c_str());

	m_dataModel = RBX::DataModel::createDataModel();
	m_input = std::make_unique<Input>();

	{
		RBX::DataModel::Lock lock(m_dataModel);
		__android_log_print(ANDROID_LOG_INFO, logTag, "World Headquarters place load disabled; using lightweight test scene");

		RBX::ControllerService* controller = RBX::ServiceProvider::create<RBX::ControllerService>(m_dataModel.get());
		controller->setHardwareDevice(m_input.get());

		std::shared_ptr<RBX::Instance> testBaseplate =
			RBX::Creatable<RBX::Instance>::create<RBX::PartInstance>();
		RBX::PartInstance* baseplate = static_cast<RBX::PartInstance*>(testBaseplate.get());
		baseplate->setName("QuestTestBaseplate");
		baseplate->setPartSizeUi(G3D::Vector3(64.0f, 1.0f, 64.0f));
		baseplate->setCoordinateFrame(G3D::CoordinateFrame(G3D::Vector3(0.0f, -0.5f, 0.0f)));
		baseplate->setColor3(G3D::Color3(0.24f, 0.38f, 0.28f));
		baseplate->setAnchored(true);
		testBaseplate->setParent(m_dataModel->getWorkspace());

		RBX::Lighting* lighting = RBX::ServiceProvider::find<RBX::Lighting>(m_dataModel.get());
		if (!lighting) {
			lighting = RBX::ServiceProvider::create<RBX::Lighting>(m_dataModel.get());
		}
		if (!lighting) {
			return false;
		}

		RBX::Network::Players* players = RBX::ServiceProvider::create<RBX::Network::Players>(m_dataModel.get());
		if (!players) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not create the Play Solo Players service");
			return false;
		}
		try {
			RBX::Security::Impersonator playSoloContext(RBX::Security::CmdLine);
			std::shared_ptr<RBX::Instance> localPlayerInstance = players->createLocalPlayer(1);
			RBX::Network::Player* player =
				dynamic_cast<RBX::Network::Player*>(localPlayerInstance.get());
			if (!player) {
				__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not create the local Play Solo player");
				return false;
			}
			player->setName("QuestPlayer");
			const auto characterLoadStarted = std::chrono::steady_clock::now();
			player->loadCharacter();
			const auto characterLoadMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - characterLoadStarted
			).count();
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"Play Solo character loading took %lld ms",
				static_cast<long long>(characterLoadMs)
			);
		}
		catch (const std::exception& exception) {
			__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not start Play Solo: %s", exception.what());
			return false;
		}

		RBX::RunService* runService = RBX::ServiceProvider::find<RBX::RunService>(m_dataModel.get());
		if (runService) {
			runService->setPeriod(1.0f / 72.0f);
			const auto runStart = std::chrono::steady_clock::now();
			runService->run();
			const auto runMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - runStart
			).count();
			__android_log_print(ANDROID_LOG_INFO, logTag, "RunService startup took %lld ms", static_cast<long long>(runMs));
		}
		else {
			return false;
		}
	}

	const auto initializationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - initializationStarted
	).count();
	__android_log_print(ANDROID_LOG_INFO, logTag, "OpenRBX engine initialization took %lld ms", static_cast<long long>(initializationMs));
	return true;
}

void QuestEngine::shutdown()
{
	if (m_dataModel) {
		{
			RBX::DataModel::Lock lock(m_dataModel);
			if (RBX::ControllerService* controller =
					RBX::ServiceProvider::find<RBX::ControllerService>(m_dataModel.get())) {
				controller->setHardwareDevice(nullptr);
			}
		}
		RBX::DataModel::closeDataModel(m_dataModel, true);
		m_dataModel.reset();
	}
	m_input.reset();
	m_primaryPressed = false;
	m_secondaryPressed = false;
}

void QuestEngine::updateInput(
	float moveX,
	float moveY,
	float turnX,
	float turnY,
	bool primary,
	bool secondary,
	bool jump,
	float deltaSeconds
)
{
	if (!m_dataModel || !m_input) {
		return;
	}
	m_input->setMovement(moveX, moveY, jump);

	RBX::DataModel::Lock lock(m_dataModel);
	if (RBX::Camera* camera = m_dataModel->getWorkspace()->getCamera()) {
		const float frameTime = std::clamp(deltaSeconds, 0.0f, 0.05f);
		camera->panRadians(-turnX * 1.8f * frameTime);
		camera->tiltRadians(-turnY * 1.8f * frameTime);
	}

	const G3D::Vector2int16 cursor(512, 512);
	const G3D::Vector2int16 windowSize(1024, 1024);
	if (primary != m_primaryPressed) {
		m_dataModel->processGui(RBX::UIEvent(
			m_input.get(),
			primary ? RBX::UIEvent::MOUSE_LEFT_BUTTON_DOWN : RBX::UIEvent::MOUSE_LEFT_BUTTON_UP,
			cursor,
			windowSize
		));
		m_primaryPressed = primary;
	}
	if (secondary != m_secondaryPressed) {
		m_dataModel->processGui(RBX::UIEvent(
			m_input.get(),
			secondary ? RBX::UIEvent::MOUSE_RIGHT_BUTTON_DOWN : RBX::UIEvent::MOUSE_RIGHT_BUTTON_UP,
			cursor,
			windowSize
		));
		m_secondaryPressed = secondary;
	}
}

std::vector<EnginePart> QuestEngine::snapshotParts() const
{
	std::vector<EnginePart> result;
	if (!m_dataModel) {
		return result;
	}

	RBX::DataModel::Lock lock(m_dataModel);
	std::vector<std::weak_ptr<RBX::PartInstance>> parts;
	RBX::PartInstance::findParts(m_dataModel->getWorkspace(), parts);
	result.reserve(parts.size());
	for (const std::weak_ptr<RBX::PartInstance>& weakPart : parts) {
		const std::shared_ptr<RBX::PartInstance> part = weakPart.lock();
		if (!part) {
			continue;
		}

		const G3D::CoordinateFrame& frame = part->getCoordinateFrame();
		const G3D::Vector3 size = part->getPartSizeUi();
		const G3D::Matrix3& rotation = frame.rotation;
		const float scale[] = {size.x, size.y, size.z};
		EnginePart snapshot;
		for (int column = 0; column < 3; ++column) {
			for (int row = 0; row < 3; ++row) {
				snapshot.model[column * 4 + row] = rotation[row][column] * scale[column];
			}
		}
		if (RBX::SpecialShape* specialShape = part->findFirstChildOfType<RBX::SpecialShape>()) {
			snapshot.specialMeshType = static_cast<SpecialMeshType>(specialShape->getMeshType());
			const G3D::Vector3 meshScale = specialShape->getScale();
			const float meshScaleValues[] = {meshScale.x, meshScale.y, meshScale.z};
			const float headNarrowing =
				snapshot.specialMeshType == SpecialMeshType::Head && size.x > 0.0f && size.y > 0.0f
					? std::min(1.0f, 0.85f * size.y / size.x)
					: 1.0f;
			for (int column = 0; column < 3; ++column) {
				for (int row = 0; row < 3; ++row) {
					const float narrowing = column == 0 ? headNarrowing : 1.0f;
					snapshot.model[column * 4 + row] *= meshScaleValues[column] * narrowing;
				}
			}
		}
		snapshot.model[12] = frame.translation.x;
		snapshot.model[13] = frame.translation.y;
		snapshot.model[14] = frame.translation.z;
		snapshot.model[15] = 1.0f;
		const G3D::Color3 color = part->getColor3();
		snapshot.color = {color.r, color.g, color.b};
		snapshot.alpha = part->alpha();
		snapshot.shape = static_cast<int>(part->getPartType());
		RBX::Primitive* primitive = part->getPrimitive();
		snapshot.studsSurface =
			primitive != nullptr && primitive->getSurfaceType(RBX::NORM_Y) == RBX::STUDS;
		if (RBX::Decal* decal = part->findFirstChildOfType<RBX::Decal>()) {
			std::string texture = decal->getTexture().toString();
			std::replace(texture.begin(), texture.end(), '\\', '/');
			snapshot.faceDecal = decal->getFace() == RBX::NORM_Z_NEG &&
								 texture == "rbxasset://textures/face.png";
		}
		result.push_back(snapshot);
	}
	return result;
}

EngineStatus QuestEngine::status() const
{
	EngineStatus result;
	if (!m_dataModel) {
		return result;
	}

	RBX::DataModel::Lock lock(m_dataModel);
	result.dataModelName = m_dataModel->getName();
	if (RBX::Network::Player* player = RBX::Network::Players::findLocalPlayer(m_dataModel.get())) {
		result.localPlayerFound = true;
		result.localPlayerName = player->getName();
		if (RBX::ModelInstance* character = player->getCharacter()) {
			if (RBX::Humanoid* humanoid = RBX::Humanoid::modelIsCharacter(character)) {
				result.humanoidCharacterFound = true;
				result.playerJumping = humanoid->isJumping();
				result.humanoidHealth = humanoid->getHealth();
				result.humanoidMaxHealth = humanoid->getMaxHealth();
				result.humanoidHealthAvailable = result.humanoidMaxHealth > 0.0f;
				if (RBX::PartInstance* head = humanoid->getHead()) {
					const G3D::Vector3 position = head->getCoordinateFrame().translation;
					result.playerHeadPosition = {position.x, position.y, position.z};
					result.playerHeadFound = true;
				}
			}
			std::vector<std::weak_ptr<RBX::PartInstance>> characterParts;
			RBX::PartInstance::findParts(character, characterParts);
			for (const std::weak_ptr<RBX::PartInstance>& weakPart : characterParts) {
				if (weakPart.lock()) {
					++result.characterPartCount;
				}
			}
		}
	}
	if (RBX::Lighting* lighting = RBX::ServiceProvider::find<RBX::Lighting>(m_dataModel.get())) {
		const G3D::Color3 ambientTop = lighting->getAmbientTop();
		const G3D::Color3 ambientBottom = lighting->getAmbientBottom();
		const G3D::Color3 lightColor = lighting->getLightColor();
		result.ambientTop = {ambientTop.r, ambientTop.g, ambientTop.b};
		result.ambientBottom = {ambientBottom.r, ambientBottom.g, ambientBottom.b};
		result.lightColor = {lightColor.r, lightColor.g, lightColor.b};
	}
	if (RBX::RunService* runService = RBX::ServiceProvider::find<RBX::RunService>(m_dataModel.get())) {
		result.runServiceRunning = runService->getRunState() == RBX::RS_RUNNING;
		result.simulationStep = static_cast<std::uint64_t>(runService->getStepCount());
	}

	std::vector<std::weak_ptr<RBX::PartInstance>> parts;
	RBX::PartInstance::findParts(m_dataModel->getWorkspace(), parts);
	for (const std::weak_ptr<RBX::PartInstance>& weakPart : parts) {
		const std::shared_ptr<RBX::PartInstance> part = weakPart.lock();
		if (!part) {
			continue;
		}
		++result.workspacePartCount;
	}
	return result;
}

bool QuestEngine::cameraPose(float position[3], float& heading) const
{
	if (!m_dataModel) {
		return false;
	}

	RBX::DataModel::Lock lock(m_dataModel);
	RBX::Camera* camera = m_dataModel->getWorkspace()->getCamera();
	if (!camera) {
		return false;
	}

	const G3D::CoordinateFrame frame = camera->getCameraCoordinateFrame();
	const G3D::Vector3 look = frame.lookVector();
	position[0] = frame.translation.x;
	position[1] = frame.translation.y;
	position[2] = frame.translation.z;
	heading = std::atan2(-look.x, -look.z);
	return true;
}

} // namespace quest
