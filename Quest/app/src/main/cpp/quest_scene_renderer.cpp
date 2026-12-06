#include "quest_scene_renderer.h"

#include <android/asset_manager.h>
#include <android/imagedecoder.h>
#include <android/log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace quest {
namespace {

constexpr char logTag[] = "OpenRBXQuest";

struct Vertex
{
	float position[3];
	float shade;
	float normal[3];
	float texCoord[2];
};

constexpr float pi = 3.14159265358979323846f;

constexpr char vertexShaderSource[] = R"(#version 300 es
layout(location = 0) in vec3 aPosition;
layout(location = 1) in float aShade;
layout(location = 2) in vec3 aNormal;
layout(location = 3) in vec2 aTexCoord;
uniform mat4 uViewProjection;
uniform mat4 uModel;
uniform highp int uFaceEnabled;
out float vShade;
out vec3 vNormal;
out vec2 vTexCoord;
void main() {
    gl_Position = uViewProjection * uModel * vec4(aPosition, 1.0);
    vShade = aShade;
    vec3 scale = vec3(length(uModel[0].xyz), length(uModel[1].xyz), length(uModel[2].xyz));
    mat3 rotation = mat3(uModel);
    rotation[0] /= max(scale.x, 0.0001);
    rotation[1] /= max(scale.y, 0.0001);
    rotation[2] /= max(scale.z, 0.0001);
    vNormal = rotation * aNormal;
    vTexCoord = uFaceEnabled != 0 ? aTexCoord : aTexCoord * vec2(scale.x / 2.0, scale.z / 2.0);
}
)";

constexpr char fragmentShaderSource[] = R"(#version 300 es
precision mediump float;
uniform vec3 uColor;
uniform float uAlpha;
uniform int uLightingEnabled;
uniform int uStudsEnabled;
uniform highp int uFaceEnabled;
uniform sampler2D uStudsTexture;
uniform sampler2D uFaceTexture;
uniform vec3 uAmbientTop;
uniform vec3 uAmbientBottom;
uniform vec3 uLightColor;
in float vShade;
in vec3 vNormal;
in vec2 vTexCoord;
out vec4 outColor;
void main() {
    if (uFaceEnabled != 0) {
        vec4 face = texture(uFaceTexture, vTexCoord);
        if (face.a < 0.01) {
            discard;
        }
        outColor = vec4(face.rgb, uAlpha * face.a);
        return;
    }
    vec3 color = uColor * vShade;
    if (uLightingEnabled != 0) {
        vec3 normal = normalize(vNormal);
        vec3 ambient = mix(uAmbientBottom, uAmbientTop, clamp(normal.y * 0.5 + 0.5, 0.0, 1.0));
        float diffuse = max(dot(normal, normalize(vec3(-0.4, 0.85, 0.3))), 0.0);
        color = uColor * (ambient + uLightColor * diffuse) * vShade;
    }
    if (uStudsEnabled != 0 && vTexCoord.x >= 0.0) {
        color *= texture(uStudsTexture, vTexCoord).rgb * 2.0;
    }
    outColor = vec4(color, uAlpha);
}
)";

constexpr char skyboxVertexShaderSource[] = R"(#version 300 es
layout(location = 0) in vec3 aPosition;
uniform mat4 uViewProjection;
out vec3 vDirection;
void main() {
    vDirection = aPosition;
    vec4 clip = uViewProjection * vec4(aPosition, 1.0);
    gl_Position = clip.xyww;
}
)";

constexpr char skyboxFragmentShaderSource[] = R"(#version 300 es
precision mediump float;
uniform samplerCube uSkybox;
in vec3 vDirection;
out vec4 outColor;
void main() {
    outColor = vec4(texture(uSkybox, vDirection).rgb, 1.0);
}
)";
GLuint compileShader(GLenum type, const char* source)
{
	const GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, nullptr);
	glCompileShader(shader);

	GLint compiled = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
	if (compiled == GL_TRUE) {
		return shader;
	}

	std::array<char, 1024> message{};
	glGetShaderInfoLog(shader, static_cast<GLsizei>(message.size()), nullptr, message.data());
	__android_log_print(ANDROID_LOG_ERROR, logTag, "GLES shader compilation failed: %s", message.data());
	glDeleteShader(shader);
	return 0;
}

GLuint createProgram(const char* vertexSource, const char* fragmentSource)
{
	const GLuint vertexShader = compileShader(GL_VERTEX_SHADER, vertexSource);
	const GLuint fragmentShader = compileShader(GL_FRAGMENT_SHADER, fragmentSource);
	if (vertexShader == 0 || fragmentShader == 0) {
		if (vertexShader != 0) {
			glDeleteShader(vertexShader);
		}
		if (fragmentShader != 0) {
			glDeleteShader(fragmentShader);
		}
		return 0;
	}

	const GLuint program = glCreateProgram();
	glAttachShader(program, vertexShader);
	glAttachShader(program, fragmentShader);
	glLinkProgram(program);
	glDeleteShader(vertexShader);
	glDeleteShader(fragmentShader);

	GLint linked = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (linked == GL_TRUE) {
		return program;
	}

	std::array<char, 1024> message{};
	glGetProgramInfoLog(program, static_cast<GLsizei>(message.size()), nullptr, message.data());
	__android_log_print(ANDROID_LOG_ERROR, logTag, "GLES program link failed: %s", message.data());
	glDeleteProgram(program);
	return 0;
}

bool decodeAssetImage(
	AAssetManager* assetManager,
	const char* path,
	bool flipVertically,
	std::vector<uint8_t>& pixels,
	int& width,
	int& height
)
{
	if (!assetManager) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Android asset manager is unavailable");
		return false;
	}

	AAsset* asset = AAssetManager_open(assetManager, path, AASSET_MODE_BUFFER);
	if (!asset) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not open bundled image: %s", path);
		return false;
	}

	AImageDecoder* decoder = nullptr;
	const int createResult = AImageDecoder_createFromAAsset(asset, &decoder);
	if (createResult != ANDROID_IMAGE_DECODER_SUCCESS) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"Could not create decoder for %s (result %d)",
			path,
			createResult
		);
		AAsset_close(asset);
		return false;
	}

	const AImageDecoderHeaderInfo* header = AImageDecoder_getHeaderInfo(decoder);
	width = AImageDecoderHeaderInfo_getWidth(header);
	height = AImageDecoderHeaderInfo_getHeight(header);
	if (width <= 0 || height <= 0 ||
		AImageDecoder_setAndroidBitmapFormat(decoder, ANDROID_BITMAP_FORMAT_RGBA_8888) !=
			ANDROID_IMAGE_DECODER_SUCCESS) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Bundled image has invalid dimensions or format: %s", path);
		AImageDecoder_delete(decoder);
		AAsset_close(asset);
		return false;
	}

	const size_t stride = AImageDecoder_getMinimumStride(decoder);
	const size_t rowBytes = static_cast<size_t>(width) * 4;
	if (stride < rowBytes || static_cast<size_t>(height) > std::numeric_limits<size_t>::max() / stride) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Bundled image has an invalid row stride: %s", path);
		AImageDecoder_delete(decoder);
		AAsset_close(asset);
		return false;
	}

	std::vector<uint8_t> decoded(stride * static_cast<size_t>(height));
	const int decodeResult =
		AImageDecoder_decodeImage(decoder, decoded.data(), stride, decoded.size());
	AImageDecoder_delete(decoder);
	AAsset_close(asset);
	if (decodeResult != ANDROID_IMAGE_DECODER_SUCCESS) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"Could not decode bundled image %s (result %d)",
			path,
			decodeResult
		);
		return false;
	}

	pixels.resize(rowBytes * static_cast<size_t>(height));
	for (int row = 0; row < height; ++row) {
		const int sourceRow = flipVertically ? height - 1 - row : row;
		std::copy_n(
			decoded.data() + static_cast<size_t>(sourceRow) * stride,
			rowBytes,
			pixels.data() + static_cast<size_t>(row) * rowBytes
		);
	}
	return true;
}

bool loadSkyboxTexture(AAssetManager* assetManager, GLuint& texture)
{
	struct Face
	{
		GLenum target;
		const char* path;
	};
	constexpr Face faces[] = {
		{GL_TEXTURE_CUBE_MAP_POSITIVE_X, "quest-content/sky/right.jpg"},
		{GL_TEXTURE_CUBE_MAP_NEGATIVE_X, "quest-content/sky/left.jpg"},
		{GL_TEXTURE_CUBE_MAP_POSITIVE_Y, "quest-content/sky/up.jpg"},
		{GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, "quest-content/sky/down.jpg"},
		{GL_TEXTURE_CUBE_MAP_POSITIVE_Z, "quest-content/sky/back.jpg"},
		{GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, "quest-content/sky/front.jpg"},
	};

	glGenTextures(1, &texture);
	if (texture == 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not allocate the skybox texture");
		return false;
	}
	glBindTexture(GL_TEXTURE_CUBE_MAP, texture);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	int faceSize = 0;
	for (const Face& face : faces) {
		std::vector<uint8_t> pixels;
		int width = 0;
		int height = 0;
		if (!decodeAssetImage(assetManager, face.path, true, pixels, width, height)) {
			glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
			glDeleteTextures(1, &texture);
			texture = 0;
			return false;
		}
		if (width != height || (faceSize != 0 && width != faceSize)) {
			__android_log_print(
				ANDROID_LOG_ERROR,
				logTag,
				"Skybox face %s must be square and match the other faces, got %dx%d",
				face.path,
				width,
				height
			);
			glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
			glDeleteTextures(1, &texture);
			texture = 0;
			return false;
		}
		faceSize = width;
		glTexImage2D(face.target, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	}
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
	return true;
}

bool loadStudsTexture(AAssetManager* assetManager, GLuint& texture)
{
	std::vector<uint8_t> strip;
	int width = 0;
	int height = 0;
	if (!decodeAssetImage(
			assetManager,
			"quest-content/textures/SurfacesStrip.png",
			false,
			strip,
			width,
			height
		)) {
		return false;
	}
	const int studsBandHeight = height == 256 ? 64 : height == 384 ? 128 : 0;
	if (width != 64 || studsBandHeight == 0) {
		__android_log_print(
			ANDROID_LOG_ERROR,
			logTag,
			"SurfacesStrip.png must be 64x256 or 64x384, got %dx%d",
			width,
			height
		);
		return false;
	}

	constexpr size_t rowSize = 64 * 4;
	std::vector<uint8_t> studs(strip.begin(), strip.begin() + rowSize * studsBandHeight);
	glGenTextures(1, &texture);
	if (texture == 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not allocate the studs texture");
		return false;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, studsBandHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, studs.data());
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glGenerateMipmap(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, 0);
	return true;
}

bool loadFaceTexture(AAssetManager* assetManager, GLuint& texture)
{
	std::vector<uint8_t> pixels;
	int width = 0;
	int height = 0;
	if (!decodeAssetImage(assetManager, "quest-content/textures/face.png", true, pixels, width, height)) {
		return false;
	}

	glGenTextures(1, &texture);
	if (texture == 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not allocate the face texture");
		return false;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);
	return true;
}

std::vector<Vertex> makeBoxVertices()
{
	constexpr float corners[][3] = {
		{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f},
		{-0.5f, -0.5f, 0.5f},  {0.5f, -0.5f, 0.5f},  {0.5f, 0.5f, 0.5f},  {-0.5f, 0.5f, 0.5f},
	};
	constexpr int faces[][4] = {
		{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3},
		{1, 2, 6, 5}, {0, 1, 5, 4}, {3, 7, 6, 2},
	};
	constexpr int triangles[] = {0, 1, 2, 0, 2, 3};
	constexpr float shades[] = {0.78f, 0.68f, 0.62f, 0.9f, 0.5f, 1.0f};
	constexpr float normals[][3] = {
		{0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f},
		{1.0f, 0.0f, 0.0f},  {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
	};

	std::vector<Vertex> vertices;
	vertices.reserve(36);
	for (size_t face = 0; face < std::size(faces); ++face) {
		for (int corner : triangles) {
			const int cornerIndex = faces[face][corner];
			const float* position = corners[cornerIndex];
			const bool isTop = face == 5;
			vertices.push_back({
				{position[0], position[1], position[2]},
				shades[face],
				{normals[face][0], normals[face][1], normals[face][2]},
				{isTop ? position[0] + 0.5f : -1.0f, isTop ? position[2] + 0.5f : -1.0f},
			});
		}
	}
	return vertices;
}

std::vector<Vertex> makeSphereVertices()
{
	constexpr int stacks = 12;
	constexpr int slices = 24;
	std::vector<Vertex> vertices;
	vertices.reserve(stacks * slices * 6);

	for (int stack = 0; stack < stacks; ++stack) {
		const float top = static_cast<float>(stack) / stacks * pi;
		const float bottom = static_cast<float>(stack + 1) / stacks * pi;
		for (int slice = 0; slice < slices; ++slice) {
			const float left = static_cast<float>(slice) / slices * 2.0f * pi;
			const float right = static_cast<float>(slice + 1) / slices * 2.0f * pi;
			const auto point = [](float latitude, float longitude) {
				const float y = std::cos(latitude) * 0.5f;
				const float radius = std::sin(latitude) * 0.5f;
				return std::array<float, 3>{radius * std::cos(longitude), y, radius * std::sin(longitude)};
			};
			const auto a = point(top, left);
			const auto b = point(bottom, left);
			const auto c = point(bottom, right);
			const auto d = point(top, right);
			const auto addVertex = [&vertices](const std::array<float, 3>& p) {
				vertices.push_back({
					{p[0], p[1], p[2]},
					0.8f + 0.2f * std::max(p[1] * 2.0f, 0.0f),
					{p[0] * 2.0f, p[1] * 2.0f, p[2] * 2.0f},
					{0.0f, 0.0f},
				});
			};
			addVertex(a);
			addVertex(b);
			addVertex(c);
			addVertex(a);
			addVertex(c);
			addVertex(d);
		}
	}
	return vertices;
}

std::vector<Vertex> makeHeadVertices()
{
	struct Ring
	{
		float y;
		float radius;
		float normalY;
		float normalRadius;
	};
	constexpr int capStacks = 6;
	constexpr int sideStacks = 4;
	constexpr int slices = 32;
	std::vector<Ring> rings;
	rings.reserve(capStacks * 2 + sideStacks + 1);
	rings.push_back({-0.5f, 0.0f, -1.0f, 0.0f});
	for (int stack = 1; stack <= capStacks; ++stack) {
		const float angle = -pi * 0.5f + static_cast<float>(stack) / capStacks * pi * 0.5f;
		const float normalRadius = 0.25f * std::cos(angle);
		const float normalY = 0.5f * std::sin(angle);
		const float normalLength = std::hypot(normalRadius, normalY);
		rings.push_back({
			-0.25f + 0.25f * std::sin(angle),
			0.5f * std::cos(angle),
			normalY / normalLength,
			normalRadius / normalLength,
		});
	}
	for (int stack = 1; stack <= sideStacks; ++stack) {
		rings.push_back({
			-0.25f + 0.5f * static_cast<float>(stack) / sideStacks,
			0.5f,
			0.0f,
			1.0f,
		});
	}
	for (int stack = 1; stack <= capStacks; ++stack) {
		const float angle = static_cast<float>(stack) / capStacks * pi * 0.5f;
		const float normalRadius = 0.25f * std::cos(angle);
		const float normalY = 0.5f * std::sin(angle);
		const float normalLength = std::hypot(normalRadius, normalY);
		rings.push_back({
			0.25f + 0.25f * std::sin(angle),
			0.5f * std::cos(angle),
			normalY / normalLength,
			normalRadius / normalLength,
		});
	}

	std::vector<Vertex> vertices;
	vertices.reserve((rings.size() - 1) * slices * 6);
	for (size_t stack = 0; stack + 1 < rings.size(); ++stack) {
		for (int slice = 0; slice < slices; ++slice) {
			const float left = static_cast<float>(slice) / slices * 2.0f * pi;
			const float right = static_cast<float>(slice + 1) / slices * 2.0f * pi;
			const auto makeVertex = [](const Ring& ring, float angle) {
				const float cosine = std::cos(angle);
				const float sine = std::sin(angle);
				return Vertex{
					{ring.radius * cosine, ring.y, ring.radius * sine},
					0.9f,
					{ring.normalRadius * cosine, ring.normalY, ring.normalRadius * sine},
					{0.0f, 0.0f},
				};
			};
			const Vertex topLeft = makeVertex(rings[stack + 1], left);
			const Vertex bottomLeft = makeVertex(rings[stack], left);
			const Vertex bottomRight = makeVertex(rings[stack], right);
			const Vertex topRight = makeVertex(rings[stack + 1], right);
			vertices.insert(vertices.end(), {topLeft, bottomLeft, bottomRight, topLeft, bottomRight, topRight});
		}
	}
	return vertices;
}

std::vector<Vertex> makeCylinderVertices()
{
	constexpr int slices = 32;
	std::vector<Vertex> vertices;
	vertices.reserve(slices * 12);
	for (int slice = 0; slice < slices; ++slice) {
		const float left = static_cast<float>(slice) / slices * 2.0f * pi;
		const float right = static_cast<float>(slice + 1) / slices * 2.0f * pi;
		const float x1 = std::cos(left) * 0.5f;
		const float z1 = std::sin(left) * 0.5f;
		const float x2 = std::cos(right) * 0.5f;
		const float z2 = std::sin(right) * 0.5f;
		const float sideShade = 0.7f + 0.2f * std::max(std::cos((left + right) * 0.5f), 0.0f);
		const float normalX = std::cos((left + right) * 0.5f);
		const float normalZ = std::sin((left + right) * 0.5f);
		vertices.push_back({{x1, -0.5f, z1}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});
		vertices.push_back({{x2, -0.5f, z2}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});
		vertices.push_back({{x2, 0.5f, z2}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});
		vertices.push_back({{x1, -0.5f, z1}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});
		vertices.push_back({{x2, 0.5f, z2}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});
		vertices.push_back({{x1, 0.5f, z1}, sideShade, {normalX, 0.0f, normalZ}, {0.0f, 0.0f}});

		vertices.push_back({{0.0f, 0.5f, 0.0f}, 1.0f, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}});
		vertices.push_back({{x1, 0.5f, z1}, 1.0f, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}});
		vertices.push_back({{x2, 0.5f, z2}, 1.0f, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}});
		vertices.push_back({{0.0f, -0.5f, 0.0f}, 0.55f, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}});
		vertices.push_back({{x2, -0.5f, z2}, 0.55f, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}});
		vertices.push_back({{x1, -0.5f, z1}, 0.55f, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}});
	}
	return vertices;
}

std::array<uint8_t, 7> glyphRows(char character)
{
	switch (character) {
	case 'A': return {14, 17, 17, 31, 17, 17, 17};
	case 'B': return {30, 17, 17, 30, 17, 17, 30};
	case 'C': return {14, 17, 16, 16, 16, 17, 14};
	case 'D': return {30, 17, 17, 17, 17, 17, 30};
	case 'E': return {31, 16, 16, 30, 16, 16, 31};
	case 'F': return {31, 16, 16, 30, 16, 16, 16};
	case 'G': return {14, 17, 16, 23, 17, 17, 15};
	case 'H': return {17, 17, 17, 31, 17, 17, 17};
	case 'I': return {14, 4, 4, 4, 4, 4, 14};
	case 'K': return {17, 18, 20, 24, 20, 18, 17};
	case 'L': return {16, 16, 16, 16, 16, 16, 31};
	case 'M': return {17, 27, 21, 21, 17, 17, 17};
	case 'N': return {17, 25, 21, 19, 17, 17, 17};
	case 'O': return {14, 17, 17, 17, 17, 17, 14};
	case 'P': return {30, 17, 17, 30, 16, 16, 16};
	case 'R': return {30, 17, 17, 30, 20, 18, 17};
	case 'S': return {15, 16, 16, 14, 1, 1, 30};
	case 'T': return {31, 4, 4, 4, 4, 4, 4};
	case 'U': return {17, 17, 17, 17, 17, 17, 14};
	case 'V': return {17, 17, 17, 17, 17, 10, 4};
	case 'W': return {17, 17, 17, 21, 21, 21, 10};
	case 'X': return {17, 17, 10, 4, 10, 17, 17};
	case 'Y': return {17, 17, 10, 4, 4, 4, 4};
	case '0': return {14, 17, 19, 21, 25, 17, 14};
	case '1': return {4, 12, 4, 4, 4, 4, 14};
	case '2': return {14, 17, 1, 2, 4, 8, 31};
	case '3': return {30, 1, 1, 14, 1, 1, 30};
	case '4': return {2, 6, 10, 18, 31, 2, 2};
	case '5': return {31, 16, 16, 30, 1, 1, 30};
	case '6': return {14, 16, 16, 30, 17, 17, 14};
	case '7': return {31, 1, 2, 4, 8, 8, 8};
	case '8': return {14, 17, 17, 14, 17, 17, 14};
	case '9': return {14, 17, 17, 15, 1, 1, 14};
	case '+': return {0, 4, 4, 31, 4, 4, 0};
	case '-': return {0, 0, 0, 31, 0, 0, 0};
	case '.': return {0, 0, 0, 0, 0, 12, 12};
	default: return {};
	}
}

void appendRect(std::vector<Vertex>& vertices, float left, float top, float width, float height)
{
	const Vertex topLeft{{left, top, 0.0f}, 1.0f, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}};
	const Vertex topRight{{left + width, top, 0.0f}, 1.0f, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}};
	const Vertex bottomRight{{left + width, top - height, 0.0f}, 1.0f, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}};
	const Vertex bottomLeft{{left, top - height, 0.0f}, 1.0f, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}};
	vertices.insert(vertices.end(), {topLeft, bottomLeft, bottomRight, topLeft, bottomRight, topRight});
}

std::vector<Vertex> makeFaceDecalVertices()
{
	constexpr float z = -0.51f;
	constexpr float extent = 0.32f;
	const Vertex topLeft{{-extent, extent, z}, 1.0f, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}};
	const Vertex topRight{{extent, extent, z}, 1.0f, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}};
	const Vertex bottomRight{{extent, -extent, z}, 1.0f, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}};
	const Vertex bottomLeft{{-extent, -extent, z}, 1.0f, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}};
	return {topLeft, bottomLeft, bottomRight, topLeft, bottomRight, topRight};
}

std::string uppercaseAscii(std::string value)
{
	for (char& character : value) {
		if (character >= 'a' && character <= 'z') {
			character = static_cast<char>(character - 'a' + 'A');
		}
	}
	return value;
}

size_t partMeshIndex(const EnginePart& part)
{
	switch (part.specialMeshType) {
	case SpecialMeshType::Head:
		return 3;
	case SpecialMeshType::Sphere:
		return 0;
	case SpecialMeshType::Cylinder:
		return 2;
	default:
		return static_cast<size_t>(std::clamp(part.shape, 0, 2));
	}
}

bool createMesh(const std::vector<Vertex>& vertices, GLuint& vertexArray, GLuint& vertexBuffer, GLsizei& vertexCount)
{
	vertexCount = static_cast<GLsizei>(vertices.size());
	glGenVertexArrays(1, &vertexArray);
	glBindVertexArray(vertexArray);
	glGenBuffers(1, &vertexBuffer);
	glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
	glBufferData(
		GL_ARRAY_BUFFER,
		static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
		vertices.data(),
		GL_STATIC_DRAW
	);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(
		1,
		1,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, shade))
	);
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(
		2,
		3,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, normal))
	);
	glEnableVertexAttribArray(3);
	glVertexAttribPointer(
		3,
		2,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, texCoord))
	);
	glBindVertexArray(0);
	return vertexArray != 0 && vertexBuffer != 0;
}

bool createSkyboxMesh(GLuint& vertexArray, GLuint& vertexBuffer, GLsizei& vertexCount)
{
	const std::vector<Vertex> vertices = makeBoxVertices();
	vertexCount = static_cast<GLsizei>(vertices.size());
	glGenVertexArrays(1, &vertexArray);
	glBindVertexArray(vertexArray);
	glGenBuffers(1, &vertexBuffer);
	glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
	glBufferData(
		GL_ARRAY_BUFFER,
		static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
		vertices.data(),
		GL_STATIC_DRAW
	);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
	glBindVertexArray(0);
	return vertexArray != 0 && vertexBuffer != 0;
}

} // namespace

bool SceneRenderer::initialize(AAssetManager* assetManager)
{
	m_program = createProgram(vertexShaderSource, fragmentShaderSource);
	if (m_program == 0) {
		shutdown();
		return false;
	}

	m_viewProjectionLocation = glGetUniformLocation(m_program, "uViewProjection");
	m_modelLocation = glGetUniformLocation(m_program, "uModel");
	m_colorLocation = glGetUniformLocation(m_program, "uColor");
	m_alphaLocation = glGetUniformLocation(m_program, "uAlpha");
	m_normalLightingLocation = glGetUniformLocation(m_program, "uLightingEnabled");
	m_studsEnabledLocation = glGetUniformLocation(m_program, "uStudsEnabled");
	m_studsTextureLocation = glGetUniformLocation(m_program, "uStudsTexture");
	m_faceEnabledLocation = glGetUniformLocation(m_program, "uFaceEnabled");
	m_faceTextureLocation = glGetUniformLocation(m_program, "uFaceTexture");
	m_ambientTopLocation = glGetUniformLocation(m_program, "uAmbientTop");
	m_ambientBottomLocation = glGetUniformLocation(m_program, "uAmbientBottom");
	m_lightColorLocation = glGetUniformLocation(m_program, "uLightColor");
	if (m_viewProjectionLocation < 0 || m_modelLocation < 0 || m_colorLocation < 0 || m_alphaLocation < 0 ||
		m_normalLightingLocation < 0 || m_studsEnabledLocation < 0 || m_studsTextureLocation < 0 ||
		m_faceEnabledLocation < 0 || m_faceTextureLocation < 0 ||
		m_ambientTopLocation < 0 || m_ambientBottomLocation < 0 || m_lightColorLocation < 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "GLES shader is missing a required uniform");
		shutdown();
		return false;
	}

	m_skyboxProgram = createProgram(skyboxVertexShaderSource, skyboxFragmentShaderSource);
	if (m_skyboxProgram == 0) {
		shutdown();
		return false;
	}
	m_skyboxViewProjectionLocation = glGetUniformLocation(m_skyboxProgram, "uViewProjection");
	m_skyboxSamplerLocation = glGetUniformLocation(m_skyboxProgram, "uSkybox");
	if (m_skyboxViewProjectionLocation < 0 || m_skyboxSamplerLocation < 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Skybox shader is missing a required uniform");
		shutdown();
		return false;
	}

	if (!createMesh(
			makeSphereVertices(),
			m_meshes[0].vertexArray,
			m_meshes[0].vertexBuffer,
			m_meshes[0].vertexCount
		) ||
		!createMesh(
			makeBoxVertices(),
			m_meshes[1].vertexArray,
			m_meshes[1].vertexBuffer,
			m_meshes[1].vertexCount
		) ||
		!createMesh(
			makeCylinderVertices(),
			m_meshes[2].vertexArray,
			m_meshes[2].vertexBuffer,
			m_meshes[2].vertexCount
		) ||
		!createMesh(
			makeHeadVertices(),
			m_meshes[3].vertexArray,
			m_meshes[3].vertexBuffer,
			m_meshes[3].vertexCount
		) ||
		!createMesh(
			makeFaceDecalVertices(),
			m_meshes[4].vertexArray,
			m_meshes[4].vertexBuffer,
			m_meshes[4].vertexCount
		)) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not create GLES part meshes");
		shutdown();
		return false;
	}
	if (!loadSkyboxTexture(assetManager, m_skyboxTexture) ||
		!loadStudsTexture(assetManager, m_studsTexture) ||
		!loadFaceTexture(assetManager, m_faceTexture) ||
		!createSkyboxMesh(m_skyboxVertexArray, m_skyboxVertexBuffer, m_skyboxVertexCount)) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not load Quest skybox and studs content");
		shutdown();
		return false;
	}

	glUseProgram(m_program);
	glUniform1i(m_studsTextureLocation, 0);
	glUniform1i(m_faceTextureLocation, 1);
	glUseProgram(m_skyboxProgram);
	glUniform1i(m_skyboxSamplerLocation, 0);
	glUseProgram(0);

	glGenVertexArrays(1, &m_overlayVertexArray);
	glBindVertexArray(m_overlayVertexArray);
	glGenBuffers(1, &m_overlayVertexBuffer);
	glBindBuffer(GL_ARRAY_BUFFER, m_overlayVertexBuffer);
	glBufferData(GL_ARRAY_BUFFER, 0, nullptr, GL_DYNAMIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(
		1,
		1,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, shade))
	);
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(
		2,
		3,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, normal))
	);
	glEnableVertexAttribArray(3);
	glVertexAttribPointer(
		3,
		2,
		GL_FLOAT,
		GL_FALSE,
		sizeof(Vertex),
		reinterpret_cast<const void*>(offsetof(Vertex, texCoord))
	);
	glBindVertexArray(0);
	if (m_overlayVertexArray == 0 || m_overlayVertexBuffer == 0) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "Could not create the engine status overlay");
		shutdown();
		return false;
	}
	return true;
}

void SceneRenderer::shutdown()
{
	for (Mesh& mesh : m_meshes) {
		if (mesh.vertexBuffer != 0) {
			glDeleteBuffers(1, &mesh.vertexBuffer);
			mesh.vertexBuffer = 0;
		}
		if (mesh.vertexArray != 0) {
			glDeleteVertexArrays(1, &mesh.vertexArray);
			mesh.vertexArray = 0;
		}
		mesh.vertexCount = 0;
	}
	if (m_overlayVertexBuffer != 0) {
		glDeleteBuffers(1, &m_overlayVertexBuffer);
		m_overlayVertexBuffer = 0;
	}
	if (m_overlayVertexArray != 0) {
		glDeleteVertexArrays(1, &m_overlayVertexArray);
		m_overlayVertexArray = 0;
	}
	if (m_skyboxVertexBuffer != 0) {
		glDeleteBuffers(1, &m_skyboxVertexBuffer);
		m_skyboxVertexBuffer = 0;
	}
	if (m_skyboxVertexArray != 0) {
		glDeleteVertexArrays(1, &m_skyboxVertexArray);
		m_skyboxVertexArray = 0;
	}
	m_skyboxVertexCount = 0;
	if (m_skyboxTexture != 0) {
		glDeleteTextures(1, &m_skyboxTexture);
		m_skyboxTexture = 0;
	}
	if (m_studsTexture != 0) {
		glDeleteTextures(1, &m_studsTexture);
		m_studsTexture = 0;
	}
	if (m_faceTexture != 0) {
		glDeleteTextures(1, &m_faceTexture);
		m_faceTexture = 0;
	}
	if (m_skyboxProgram != 0) {
		glDeleteProgram(m_skyboxProgram);
		m_skyboxProgram = 0;
	}
	if (m_program != 0) {
		glDeleteProgram(m_program);
		m_program = 0;
	}
}

void SceneRenderer::drawEngineOverlay(const EngineStatus& status)
{
	std::array<char, 32> partCount{};
	std::array<char, 32> characterPartCount{};
	std::array<char, 32> stepCount{};
	std::snprintf(partCount.data(), partCount.size(), "%02zu", status.workspacePartCount);
	std::snprintf(characterPartCount.data(), characterPartCount.size(), "%02zu", status.characterPartCount);
	std::snprintf(
		stepCount.data(),
		stepCount.size(),
		"%05llu",
		static_cast<unsigned long long>(status.simulationStep % 100000)
	);
	const std::array<std::string, 8> lines = {
		"OPENRBX ENGINE",
		"DATAMODEL " + uppercaseAscii(status.dataModelName),
		std::string("RUNSERVICE ") + (status.runServiceRunning ? "RUNNING" : "STOPPED"),
		std::string("PLAY SOLO ") + (status.localPlayerFound ? "ON" : "OFF"),
		std::string("HUMANOID ") + (status.humanoidCharacterFound ? "READY" : "MISSING"),
		std::string("CHARACTER PARTS ") + characterPartCount.data(),
		std::string("WORKSPACE PARTS ") + partCount.data(),
		std::string("PHYSICS STEP ") + stepCount.data(),
	};

	constexpr float pixel = 0.0058f;
	constexpr float left = -0.97f;
	constexpr float top = 0.95f;
	constexpr float padding = pixel * 2.0f;
	constexpr float maxCharacters = 18.0f;
	constexpr float panelWidth = maxCharacters * pixel * 6.0f + padding * 2.0f;
	constexpr float panelHeight = 8.0f * pixel * 8.0f + padding * 2.0f;
	const std::array<float, 16> identity = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f,
	};

	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUniformMatrix4fv(m_viewProjectionLocation, 1, GL_FALSE, identity.data());
	glUniformMatrix4fv(m_modelLocation, 1, GL_FALSE, identity.data());
	glUniform1f(m_alphaLocation, 0.88f);
	glUniform1i(m_normalLightingLocation, 0);
	glUniform1i(m_studsEnabledLocation, 0);
	glUniform1i(m_faceEnabledLocation, 0);
	glBindVertexArray(m_overlayVertexArray);
	glBindBuffer(GL_ARRAY_BUFFER, m_overlayVertexBuffer);

	std::vector<Vertex> vertices;
	vertices.reserve(6 + lines.size() * maxCharacters * 5 * 7 * 6);
	appendRect(vertices, left, top, panelWidth, panelHeight);
	glBufferData(
		GL_ARRAY_BUFFER,
		static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
		vertices.data(),
		GL_DYNAMIC_DRAW
	);
	glUniform3f(m_colorLocation, 0.035f, 0.055f, 0.09f);
	glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));

	for (size_t lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
		vertices.clear();
		for (size_t characterIndex = 0; characterIndex < lines[lineIndex].size(); ++characterIndex) {
			const std::array<uint8_t, 7> rows = glyphRows(lines[lineIndex][characterIndex]);
			for (size_t row = 0; row < rows.size(); ++row) {
				for (int column = 0; column < 5; ++column) {
					if ((rows[row] & (1u << (4 - column))) == 0) {
						continue;
					}
					const float x = left + padding + characterIndex * pixel * 6.0f + column * pixel;
					const float y = top - padding - lineIndex * pixel * 8.0f - row * pixel;
					appendRect(vertices, x, y, pixel * 0.82f, pixel * 0.82f);
				}
			}
		}
		glBufferData(
			GL_ARRAY_BUFFER,
			static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
			vertices.data(),
			GL_DYNAMIC_DRAW
		);
		if (lineIndex == 0) {
			glUniform3f(m_colorLocation, 0.2f, 0.9f, 1.0f);
		}
		else if ((lineIndex == 2 && status.runServiceRunning) || (lineIndex == 3 && status.localPlayerFound) ||
				 (lineIndex == 4 && status.humanoidCharacterFound)) {
			glUniform3f(m_colorLocation, 0.3f, 1.0f, 0.45f);
		}
		else if (lineIndex == 8) {
			glUniform3f(m_colorLocation, 1.0f, 0.58f, 0.22f);
		}
		else {
			glUniform3f(m_colorLocation, 0.92f, 0.95f, 1.0f);
		}
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));
	}

	if (status.humanoidHealthAvailable) {
		constexpr float healthPixel = 0.0058f;
		constexpr float healthLeft = -0.97f;
		constexpr float healthTop = -0.70f;
		constexpr float healthWidth = 0.36f;
		constexpr float barLeft = healthLeft + 0.012f;
		constexpr float barTop = healthTop - 0.074f;
		constexpr float barWidth = healthWidth - 0.024f;
		constexpr float barHeight = 0.035f;
		const float healthRatio = std::clamp(
			status.humanoidHealth / status.humanoidMaxHealth,
			0.0f,
			1.0f
		);
		std::array<char, 32> healthLabel{};
		std::snprintf(
			healthLabel.data(),
			healthLabel.size(),
			"HEALTH %03.0f",
			std::clamp(status.humanoidHealth, 0.0f, 999.0f)
		);

		vertices.clear();
		appendRect(vertices, healthLeft, healthTop, healthWidth, 0.14f);
		glBufferData(
			GL_ARRAY_BUFFER,
			static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
			vertices.data(),
			GL_DYNAMIC_DRAW
		);
		glUniform3f(m_colorLocation, 0.035f, 0.055f, 0.09f);
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));

		vertices.clear();
		for (size_t characterIndex = 0; characterIndex < std::strlen(healthLabel.data()); ++characterIndex) {
			const std::array<uint8_t, 7> rows = glyphRows(healthLabel[characterIndex]);
			for (size_t row = 0; row < rows.size(); ++row) {
				for (int column = 0; column < 5; ++column) {
					if ((rows[row] & (1u << (4 - column))) == 0) {
						continue;
					}
					const float x = healthLeft + 0.012f + characterIndex * healthPixel * 6.0f + column * healthPixel;
					const float y = healthTop - 0.012f - row * healthPixel;
					appendRect(vertices, x, y, healthPixel * 0.82f, healthPixel * 0.82f);
				}
			}
		}
		glBufferData(
			GL_ARRAY_BUFFER,
			static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
			vertices.data(),
			GL_DYNAMIC_DRAW
		);
		glUniform3f(m_colorLocation, 0.92f, 0.95f, 1.0f);
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));

		vertices.clear();
		appendRect(vertices, barLeft, barTop, barWidth, barHeight);
		glBufferData(
			GL_ARRAY_BUFFER,
			static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
			vertices.data(),
			GL_DYNAMIC_DRAW
		);
		glUniform3f(m_colorLocation, 0.18f, 0.22f, 0.27f);
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));

		if (healthRatio > 0.0f) {
			vertices.clear();
			appendRect(vertices, barLeft, barTop, barWidth * healthRatio, barHeight);
			glBufferData(
				GL_ARRAY_BUFFER,
				static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
				vertices.data(),
				GL_DYNAMIC_DRAW
			);
			if (healthRatio > 0.5f) {
				glUniform3f(m_colorLocation, 0.25f, 0.88f, 0.38f);
			}
			else if (healthRatio > 0.25f) {
				glUniform3f(m_colorLocation, 0.95f, 0.72f, 0.18f);
			}
			else {
				glUniform3f(m_colorLocation, 0.92f, 0.2f, 0.18f);
			}
			glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices.size()));
		}
	}

	glBindVertexArray(0);
	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
}

void SceneRenderer::drawPart(const float* viewProjection, const EnginePart& part, const Mesh& mesh)
{
	glUniformMatrix4fv(m_viewProjectionLocation, 1, GL_FALSE, viewProjection);
	glUniformMatrix4fv(m_modelLocation, 1, GL_FALSE, part.model.data());
	glUniform3f(m_colorLocation, part.color[0], part.color[1], part.color[2]);
	glUniform1f(m_alphaLocation, part.alpha);
	glUniform1i(m_normalLightingLocation, 1);
	glUniform1i(m_studsEnabledLocation, part.studsSurface ? 1 : 0);
	glUniform1i(m_faceEnabledLocation, 0);
	glActiveTexture(GL_TEXTURE0);
	if (part.studsSurface) {
		glBindTexture(GL_TEXTURE_2D, m_studsTexture);
	}
	glBindVertexArray(mesh.vertexArray);
	glDrawArrays(GL_TRIANGLES, 0, mesh.vertexCount);
}

void SceneRenderer::drawFaceDecal(const float* viewProjection, const EnginePart& part)
{
	glUniformMatrix4fv(m_viewProjectionLocation, 1, GL_FALSE, viewProjection);
	glUniformMatrix4fv(m_modelLocation, 1, GL_FALSE, part.model.data());
	glUniform1f(m_alphaLocation, part.alpha);
	glUniform1i(m_normalLightingLocation, 0);
	glUniform1i(m_studsEnabledLocation, 0);
	glUniform1i(m_faceEnabledLocation, 1);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, m_faceTexture);
	glBindVertexArray(m_meshes[4].vertexArray);
	glDrawArrays(GL_TRIANGLES, 0, m_meshes[4].vertexCount);
	glActiveTexture(GL_TEXTURE0);
}

void SceneRenderer::drawSkybox(const float* skyViewProjection)
{
	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glUseProgram(m_skyboxProgram);
	glUniformMatrix4fv(m_skyboxViewProjectionLocation, 1, GL_FALSE, skyViewProjection);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_CUBE_MAP, m_skyboxTexture);
	glBindVertexArray(m_skyboxVertexArray);
	glDrawArrays(GL_TRIANGLES, 0, m_skyboxVertexCount);
	glBindVertexArray(0);
	glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
	glUseProgram(0);
	glDepthMask(GL_TRUE);
	glEnable(GL_DEPTH_TEST);
}

void SceneRenderer::render(
	const float* viewProjection,
	const float* skyViewProjection,
	int width,
	int height,
	const std::vector<EnginePart>& parts,
	const ControllerMarker* controllers,
	const ControllerMarker* hands,
	const EngineStatus& status
)
{
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_CULL_FACE);
	glViewport(0, 0, width, height);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_TRUE);
	glClearColor(0.35f, 0.45f, 0.55f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	drawSkybox(skyViewProjection);
	glUseProgram(m_program);
	glUniform3fv(m_ambientTopLocation, 1, status.ambientTop.data());
	glUniform3fv(m_ambientBottomLocation, 1, status.ambientBottom.data());
	glUniform3fv(m_lightColorLocation, 1, status.lightColor.data());

	for (const EnginePart& part : parts) {
		if (part.alpha >= 0.999f) {
			drawPart(viewProjection, part, m_meshes[partMeshIndex(part)]);
		}
	}

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDepthMask(GL_FALSE);
	for (const EnginePart& part : parts) {
		if (part.faceDecal && part.alpha > 0.0f) {
			drawFaceDecal(viewProjection, part);
		}
	}
	glUniform1i(m_faceEnabledLocation, 0);
	for (const EnginePart& part : parts) {
		if (part.alpha < 0.999f && part.alpha > 0.0f) {
			drawPart(viewProjection, part, m_meshes[partMeshIndex(part)]);
		}
	}
	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);

	for (size_t i = 0; i < 2; ++i) {
		if (!controllers[i].active) {
			continue;
		}
		EnginePart marker;
		marker.model = {
			controllers[i].scale.x, 0.0f, 0.0f, 0.0f,
			0.0f, controllers[i].scale.y, 0.0f, 0.0f,
			0.0f, 0.0f, controllers[i].scale.z, 0.0f,
			controllers[i].position.x, controllers[i].position.y, controllers[i].position.z, 1.0f,
		};
		marker.color = i == 0 ? std::array<float, 3>{0.15f, 0.8f, 0.95f} :
							 std::array<float, 3>{0.98f, 0.4f, 0.18f};
		drawPart(viewProjection, marker, m_meshes[1]);
	}
	for (size_t i = 0; i < 2; ++i) {
		if (!hands[i].active) {
			continue;
		}
		EnginePart marker;
		marker.model = {
			hands[i].scale.x, 0.0f, 0.0f, 0.0f,
			0.0f, hands[i].scale.y, 0.0f, 0.0f,
			0.0f, 0.0f, hands[i].scale.z, 0.0f,
			hands[i].position.x, hands[i].position.y, hands[i].position.z, 1.0f,
		};
		marker.color = i == 0 ? std::array<float, 3>{0.35f, 0.75f, 1.0f} :
							 std::array<float, 3>{1.0f, 0.65f, 0.3f};
		drawPart(viewProjection, marker, m_meshes[1]);
	}

	drawEngineOverlay(status);
	glBindVertexArray(0);
	glUseProgram(0);
}

} // namespace quest
