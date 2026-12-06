#pragma once

#include <GLES3/gl3.h>

#include "quest_engine.h"

#include <array>
#include <vector>

struct AAssetManager;

namespace quest {

struct Vector3
{
	float x;
	float y;
	float z;
};

struct ControllerMarker
{
	Vector3 position{};
	Vector3 scale{0.22f, 0.22f, 0.32f};
	bool active = false;
};

class SceneRenderer
{
public:
	bool initialize(AAssetManager* assetManager);
	void shutdown();
	void render(
		const float* viewProjection,
		const float* skyViewProjection,
		int width,
		int height,
		const std::vector<EnginePart>& parts,
		const ControllerMarker* controllers,
		const ControllerMarker* hands,
		const EngineStatus& status
	);

private:
	struct Mesh
	{
		GLuint vertexArray = 0;
		GLuint vertexBuffer = 0;
		GLsizei vertexCount = 0;
	};

	void drawPart(const float* viewProjection, const EnginePart& part, const Mesh& mesh);
	void drawFaceDecal(const float* viewProjection, const EnginePart& part);

	GLuint m_program = 0;
	GLuint m_skyboxProgram = 0;
	std::array<Mesh, 5> m_meshes;
	GLint m_viewProjectionLocation = -1;
	GLint m_modelLocation = -1;
	GLint m_colorLocation = -1;
	GLint m_alphaLocation = -1;
	GLint m_normalLightingLocation = -1;
	GLint m_studsEnabledLocation = -1;
	GLint m_studsTextureLocation = -1;
	GLint m_faceEnabledLocation = -1;
	GLint m_faceTextureLocation = -1;
	GLint m_ambientTopLocation = -1;
	GLint m_ambientBottomLocation = -1;
	GLint m_lightColorLocation = -1;
	GLuint m_overlayVertexArray = 0;
	GLuint m_overlayVertexBuffer = 0;
	GLuint m_skyboxVertexArray = 0;
	GLuint m_skyboxVertexBuffer = 0;
	GLsizei m_skyboxVertexCount = 0;
	GLuint m_skyboxTexture = 0;
	GLuint m_studsTexture = 0;
	GLuint m_faceTexture = 0;
	GLint m_skyboxViewProjectionLocation = -1;
	GLint m_skyboxSamplerLocation = -1;

	void drawEngineOverlay(const EngineStatus& status);
	void drawSkybox(const float* skyViewProjection);
};

} // namespace quest
