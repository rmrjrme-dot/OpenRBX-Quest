#include <jni.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <android/input.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <android/native_window.h>

#include "quest_engine.h"
#include "quest_audio.h"
#include "quest_scene_renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <thread>
#include <vector>

namespace {

constexpr char logTag[] = "OpenRBXQuest";

void logError(const char* message, XrResult result = XR_SUCCESS)
{
	if (result == XR_SUCCESS) {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "%s", message);
	}
	else {
		__android_log_print(ANDROID_LOG_ERROR, logTag, "%s (OpenXR result %d)", message, result);
	}
}

bool checkXr(XrResult result, const char* operation)
{
	if (XR_FAILED(result)) {
		logError(operation, result);
		return false;
	}
	return true;
}

template <typename Function>
bool loadXrFunction(XrInstance instance, const char* name, Function& function)
{
	PFN_xrVoidFunction loadedFunction = nullptr;
	if (!checkXr(xrGetInstanceProcAddr(instance, name, &loadedFunction), name)) {
		return false;
	}
	function = reinterpret_cast<Function>(loadedFunction);
	return function != nullptr;
}

struct EyeSwapchain
{
	XrSwapchain handle = XR_NULL_HANDLE;
	XrSwapchainSubImage subImage{};
	std::vector<XrSwapchainImageOpenGLESKHR> images;
	std::vector<GLuint> framebuffers;
	std::vector<GLuint> depthBuffers;
};

struct GamepadState
{
	int32_t deviceId = -1;
	float leftX = 0.0f;
	float leftY = 0.0f;
	float rightX = 0.0f;
	float rightY = 0.0f;
	float leftTrigger = 0.0f;
	float rightTrigger = 0.0f;
	float hatX = 0.0f;
	float hatY = 0.0f;
	uint32_t buttons = 0;
};

struct QuestApp
{
	android_app* android = nullptr;
	bool resumed = false;
	bool quitRequested = false;
	bool sessionRunning = false;
	bool exitRequested = false;
	bool focused = false;
	bool rendererInitialized = false;
	bool engineInitialized = false;
	bool firstEngineFrameTimingLogged = false;
	bool usesStageSpace = true;
	bool localFloorCalibrated = false;
	float localFloorOffset = 0.0f;
	bool handTrackingExtensionEnabled = false;
	bool handTrackingSupported = false;
	bool handTrackingWarningLogged = false;
	std::array<int, 2> handTrackingStates{-1, -1};
	bool playerWasJumping = false;

	XrInstance instance = XR_NULL_HANDLE;
	XrSystemId systemId = XR_NULL_SYSTEM_ID;
	XrSession session = XR_NULL_HANDLE;
	XrSpace appSpace = XR_NULL_HANDLE;
	XrActionSet actionSet = XR_NULL_HANDLE;
	XrAction moveAction = XR_NULL_HANDLE;
	XrAction turnAction = XR_NULL_HANDLE;
	XrAction placeAction = XR_NULL_HANDLE;
	XrAction removeAction = XR_NULL_HANDLE;
	XrAction jumpAction = XR_NULL_HANDLE;
	XrAction gripPoseAction = XR_NULL_HANDLE;
	XrPath leftHandPath = XR_NULL_PATH;
	XrPath rightHandPath = XR_NULL_PATH;
	std::array<XrSpace, 2> gripSpaces{XR_NULL_HANDLE, XR_NULL_HANDLE};
	std::array<XrHandTrackerEXT, 2> handTrackers{XR_NULL_HANDLE, XR_NULL_HANDLE};
	std::array<quest::ControllerMarker, 2> controllerMarkers{};
	std::array<quest::ControllerMarker, 2> handMarkers{};
	GamepadState gamepad;
	quest::QuestEngine engine;
	quest::QuestAudio audio;
	quest::SceneRenderer renderer;
	quest::Vector3 navigationPosition{};
	float heading = 0.0f;
	std::array<EyeSwapchain, 2> eyes;
	std::array<XrView, 2> views{};

	EGLDisplay display = EGL_NO_DISPLAY;
	EGLConfig config = nullptr;
	EGLContext context = EGL_NO_CONTEXT;
	EGLSurface surface = EGL_NO_SURFACE;
	ANativeWindow* window = nullptr;
	bool sessionTeardownRequested = false;

	PFN_xrInitializeLoaderKHR initializeLoader = nullptr;
	PFN_xrGetOpenGLESGraphicsRequirementsKHR getGraphicsRequirements = nullptr;
	PFN_xrCreateHandTrackerEXT createHandTracker = nullptr;
	PFN_xrDestroyHandTrackerEXT destroyHandTracker = nullptr;
	PFN_xrLocateHandJointsEXT locateHandJoints = nullptr;
};

bool createAction(
	QuestApp& app,
	const char* name,
	XrActionType type,
	const XrPath* subactionPaths,
	uint32_t subactionPathCount,
	XrAction& action
)
{
	XrActionCreateInfo createInfo{XR_TYPE_ACTION_CREATE_INFO};
	std::snprintf(createInfo.actionName, sizeof(createInfo.actionName), "%s", name);
	std::snprintf(createInfo.localizedActionName, sizeof(createInfo.localizedActionName), "%s", name);
	createInfo.actionType = type;
	createInfo.countSubactionPaths = subactionPathCount;
	createInfo.subactionPaths = subactionPaths;
	return checkXr(xrCreateAction(app.actionSet, &createInfo, &action), "Could not create an OpenXR action");
}

bool createActions(QuestApp& app)
{
	XrActionSetCreateInfo actionSetInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
	std::snprintf(actionSetInfo.actionSetName, sizeof(actionSetInfo.actionSetName), "%s", "gameplay");
	std::snprintf(
		actionSetInfo.localizedActionSetName,
		sizeof(actionSetInfo.localizedActionSetName),
		"%s",
		"OpenRBX gameplay"
	);
	if (!checkXr(xrCreateActionSet(app.instance, &actionSetInfo, &app.actionSet), "Could not create an OpenXR action set")) {
		return false;
	}

	if (!checkXr(xrStringToPath(app.instance, "/user/hand/left", &app.leftHandPath), "Could not create the left hand path") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/right", &app.rightHandPath), "Could not create the right hand path")) {
		return false;
	}

	const XrPath leftPath[] = {app.leftHandPath};
	const XrPath rightPath[] = {app.rightHandPath};
	const XrPath bothPaths[] = {app.leftHandPath, app.rightHandPath};
	if (!createAction(app, "move", XR_ACTION_TYPE_VECTOR2F_INPUT, leftPath, 1, app.moveAction) ||
		!createAction(app, "turn", XR_ACTION_TYPE_VECTOR2F_INPUT, rightPath, 1, app.turnAction) ||
		!createAction(app, "place", XR_ACTION_TYPE_FLOAT_INPUT, rightPath, 1, app.placeAction) ||
		!createAction(app, "remove", XR_ACTION_TYPE_FLOAT_INPUT, leftPath, 1, app.removeAction) ||
		!createAction(app, "jump", XR_ACTION_TYPE_BOOLEAN_INPUT, rightPath, 1, app.jumpAction) ||
		!createAction(app, "grip_pose", XR_ACTION_TYPE_POSE_INPUT, bothPaths, 2, app.gripPoseAction)) {
		return false;
	}

	XrPath profilePath = XR_NULL_PATH;
	XrPath leftStickPath = XR_NULL_PATH;
	XrPath rightStickPath = XR_NULL_PATH;
	XrPath leftTriggerPath = XR_NULL_PATH;
	XrPath rightTriggerPath = XR_NULL_PATH;
	XrPath rightAButtonPath = XR_NULL_PATH;
	XrPath leftGripPath = XR_NULL_PATH;
	XrPath rightGripPath = XR_NULL_PATH;
	if (!checkXr(
			xrStringToPath(
				app.instance,
				"/interaction_profiles/oculus/touch_controller",
				&profilePath
			),
			"Could not resolve the Quest controller profile"
		) ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/left/input/thumbstick", &leftStickPath), "Could not resolve the left thumbstick") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/right/input/thumbstick", &rightStickPath), "Could not resolve the right thumbstick") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/left/input/trigger/value", &leftTriggerPath), "Could not resolve the left trigger") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/right/input/trigger/value", &rightTriggerPath), "Could not resolve the right trigger") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/right/input/a/click", &rightAButtonPath), "Could not resolve the Quest A button") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/left/input/grip/pose", &leftGripPath), "Could not resolve the left grip pose") ||
		!checkXr(xrStringToPath(app.instance, "/user/hand/right/input/grip/pose", &rightGripPath), "Could not resolve the right grip pose")) {
		return false;
	}

	const XrActionSuggestedBinding bindings[] = {
		{app.moveAction, leftStickPath},
		{app.turnAction, rightStickPath},
		{app.removeAction, leftTriggerPath},
		{app.placeAction, rightTriggerPath},
		{app.jumpAction, rightAButtonPath},
		{app.gripPoseAction, leftGripPath},
		{app.gripPoseAction, rightGripPath},
	};
	XrInteractionProfileSuggestedBinding bindingInfo{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
	bindingInfo.interactionProfile = profilePath;
	bindingInfo.countSuggestedBindings = static_cast<uint32_t>(std::size(bindings));
	bindingInfo.suggestedBindings = bindings;
	return checkXr(
		xrSuggestInteractionProfileBindings(app.instance, &bindingInfo),
		"Could not bind the Quest Touch controllers"
	);
}

bool requestSessionExit(QuestApp& app)
{
	if (!app.sessionRunning || app.exitRequested) {
		return true;
	}
	if (!checkXr(xrRequestExitSession(app.session), "Could not request OpenXR session exit")) {
		app.quitRequested = true;
		return false;
	}
	app.exitRequested = true;
	return true;
}

bool initializeOpenXr(QuestApp& app)
{
	if (!loadXrFunction(XR_NULL_HANDLE, "xrInitializeLoaderKHR", app.initializeLoader)) {
		return false;
	}

	XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
	loaderInfo.applicationVM = app.android->activity->vm;
	loaderInfo.applicationContext = app.android->activity->clazz;
	if (!checkXr(app.initializeLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)), "Could not initialize the OpenXR loader")) {
		return false;
	}

	std::vector<const char*> extensions = {
		XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
		XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
	};
	uint32_t extensionCount = 0;
	if (!checkXr(
			xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr),
			"Could not enumerate OpenXR extensions"
		)) {
		return false;
	}
	std::vector<XrExtensionProperties> availableExtensions(extensionCount);
	for (auto& extension : availableExtensions) {
		extension = {XR_TYPE_EXTENSION_PROPERTIES};
	}
	if (!checkXr(
			xrEnumerateInstanceExtensionProperties(
				nullptr,
				extensionCount,
				&extensionCount,
				availableExtensions.data()
			),
			"Could not retrieve OpenXR extensions"
		)) {
		return false;
	}
	app.handTrackingExtensionEnabled = std::any_of(
		availableExtensions.begin(),
		availableExtensions.end(),
		[](const XrExtensionProperties& extension) {
			return std::strcmp(extension.extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME) == 0;
		}
	);
	__android_log_print(
		ANDROID_LOG_INFO,
		logTag,
		"XR_EXT_hand_tracking %s",
		app.handTrackingExtensionEnabled ? "is available" : "is not available"
	);
	if (app.handTrackingExtensionEnabled) {
		extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
	}
	XrInstanceCreateInfoAndroidKHR androidCreateInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
	androidCreateInfo.applicationVM = app.android->activity->vm;
	androidCreateInfo.applicationActivity = app.android->activity->clazz;

	XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
	createInfo.next = &androidCreateInfo;
	std::snprintf(createInfo.applicationInfo.applicationName, sizeof(createInfo.applicationInfo.applicationName), "%s", "OpenRBX");
	createInfo.applicationInfo.applicationVersion = 1;
	std::snprintf(createInfo.applicationInfo.engineName, sizeof(createInfo.applicationInfo.engineName), "%s", "OpenRBX");
	createInfo.applicationInfo.engineVersion = 1;
	createInfo.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
	createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
	createInfo.enabledExtensionNames = extensions.data();
	if (!checkXr(xrCreateInstance(&createInfo, &app.instance), "Could not create an OpenXR instance")) {
		return false;
	}

	XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
	systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	if (!checkXr(xrGetSystem(app.instance, &systemInfo, &app.systemId), "Could not find an OpenXR HMD system")) {
		return false;
	}
	if (app.handTrackingExtensionEnabled) {
		XrSystemHandTrackingPropertiesEXT handTrackingProperties{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
		XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
		properties.next = &handTrackingProperties;
		const XrResult propertiesResult = xrGetSystemProperties(app.instance, app.systemId, &properties);
		app.handTrackingSupported =
			XR_SUCCEEDED(propertiesResult) && handTrackingProperties.supportsHandTracking == XR_TRUE;
		if (app.handTrackingSupported) {
			const bool functionsLoaded =
				loadXrFunction(app.instance, "xrCreateHandTrackerEXT", app.createHandTracker) &&
				loadXrFunction(app.instance, "xrDestroyHandTrackerEXT", app.destroyHandTracker) &&
				loadXrFunction(app.instance, "xrLocateHandJointsEXT", app.locateHandJoints);
			app.handTrackingSupported = functionsLoaded;
		}
		if (!app.handTrackingSupported) {
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"OpenXR hand tracking is not available on this system (result %d)",
				propertiesResult
			);
		}
		else {
			__android_log_print(ANDROID_LOG_INFO, logTag, "OpenXR hand tracking is supported by the system");
		}
	}
	return loadXrFunction(app.instance, "xrGetOpenGLESGraphicsRequirementsKHR", app.getGraphicsRequirements) &&
		   createActions(app);
}

quest::Vector3 rotateYaw(const quest::Vector3& vector, float angle)
{
	const float cosine = std::cos(angle);
	const float sine = std::sin(angle);
	return {
		cosine * vector.x + sine * vector.z,
		vector.y,
		-sine * vector.x + cosine * vector.z,
	};
}

quest::Vector3 add(const quest::Vector3& first, const quest::Vector3& second)
{
	return {first.x + second.x, first.y + second.y, first.z + second.z};
}

float sourcePan(const std::array<float, 3>& source, const XrView* views, const QuestApp& app)
{
	const quest::Vector3 localListener{
		(views[0].pose.position.x + views[1].pose.position.x) * 0.5f,
		(views[0].pose.position.y + views[1].pose.position.y) * 0.5f,
		(views[0].pose.position.z + views[1].pose.position.z) * 0.5f,
	};
	const quest::Vector3 listener = add(rotateYaw(localListener, app.heading), app.navigationPosition);
	const XrQuaternionf& orientation = views[0].pose.orientation;
	const float viewYaw = std::atan2(
		2.0f * (orientation.w * orientation.y + orientation.x * orientation.z),
		1.0f - 2.0f * (orientation.y * orientation.y + orientation.z * orientation.z)
	);
	const float yaw = app.heading + viewYaw;
	const float deltaX = source[0] - listener.x;
	const float deltaZ = source[2] - listener.z;
	const float localX = std::cos(yaw) * deltaX - std::sin(yaw) * deltaZ;
	return std::clamp(localX / std::max(std::hypot(deltaX, deltaZ), 0.5f), -1.0f, 1.0f);
}

XrQuaternionf multiplyQuaternions(const XrQuaternionf& first, const XrQuaternionf& second)
{
	return {
		first.w * second.x + first.x * second.w + first.y * second.z - first.z * second.y,
		first.w * second.y - first.x * second.z + first.y * second.w + first.z * second.x,
		first.w * second.z + first.x * second.y - first.y * second.x + first.z * second.w,
		first.w * second.w - first.x * second.x - first.y * second.y - first.z * second.z,
	};
}

std::array<float, 16> viewMatrix(const XrPosef& pose, const QuestApp& app)
{
	const quest::Vector3 localPosition{pose.position.x, pose.position.y, pose.position.z};
	const quest::Vector3 worldPosition = add(rotateYaw(localPosition, app.heading), app.navigationPosition);
	const XrQuaternionf yaw{
		0.0f,
		std::sin(app.heading * 0.5f),
		0.0f,
		std::cos(app.heading * 0.5f),
	};
	const XrQuaternionf worldOrientation = multiplyQuaternions(yaw, pose.orientation);
	const XrQuaternionf inverse{-worldOrientation.x, -worldOrientation.y, -worldOrientation.z, worldOrientation.w};
	const float xx = inverse.x * inverse.x;
	const float yy = inverse.y * inverse.y;
	const float zz = inverse.z * inverse.z;
	const float xy = inverse.x * inverse.y;
	const float xz = inverse.x * inverse.z;
	const float yz = inverse.y * inverse.z;
	const float wx = inverse.w * inverse.x;
	const float wy = inverse.w * inverse.y;
	const float wz = inverse.w * inverse.z;
	std::array<float, 16> matrix = {
		1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy), 0.0f,
		2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx), 0.0f,
		2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy), 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f,
	};
	matrix[12] = -(matrix[0] * worldPosition.x + matrix[4] * worldPosition.y + matrix[8] * worldPosition.z);
	matrix[13] = -(matrix[1] * worldPosition.x + matrix[5] * worldPosition.y + matrix[9] * worldPosition.z);
	matrix[14] = -(matrix[2] * worldPosition.x + matrix[6] * worldPosition.y + matrix[10] * worldPosition.z);
	return matrix;
}

std::array<float, 16> projectionMatrix(const XrFovf& fov)
{
	constexpr float nearPlane = 0.05f;
	constexpr float farPlane = 100.0f;
	const float left = std::tan(fov.angleLeft) * nearPlane;
	const float right = std::tan(fov.angleRight) * nearPlane;
	const float bottom = std::tan(fov.angleDown) * nearPlane;
	const float top = std::tan(fov.angleUp) * nearPlane;
	return {
		2.0f * nearPlane / (right - left), 0.0f, 0.0f, 0.0f,
		0.0f, 2.0f * nearPlane / (top - bottom), 0.0f, 0.0f,
		(right + left) / (right - left), (top + bottom) / (top - bottom),
		-(farPlane + nearPlane) / (farPlane - nearPlane), -1.0f,
		0.0f, 0.0f, -(2.0f * farPlane * nearPlane) / (farPlane - nearPlane), 0.0f,
	};
}

std::array<float, 16> multiplyMatrices(const std::array<float, 16>& first, const std::array<float, 16>& second)
{
	std::array<float, 16> result{};
	for (int column = 0; column < 4; ++column) {
		for (int row = 0; row < 4; ++row) {
			for (int inner = 0; inner < 4; ++inner) {
				result[column * 4 + row] += first[inner * 4 + row] * second[column * 4 + inner];
			}
		}
	}
	return result;
}

bool initializeEgl(QuestApp& app)
{
	if (app.display != EGL_NO_DISPLAY && app.context != EGL_NO_CONTEXT) {
		app.surface = eglCreateWindowSurface(app.display, app.config, app.window, nullptr);
		if (app.surface == EGL_NO_SURFACE ||
			eglMakeCurrent(app.display, app.surface, app.surface, app.context) != EGL_TRUE) {
			logError("Could not restore the EGL window surface");
			return false;
		}
		return true;
	}

	app.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (app.display == EGL_NO_DISPLAY || eglInitialize(app.display, nullptr, nullptr) != EGL_TRUE) {
		logError("Could not initialize EGL");
		return false;
	}

	const EGLint configAttributes[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_NONE,
	};
	EGLint configCount = 0;
	if (eglChooseConfig(app.display, configAttributes, &app.config, 1, &configCount) != EGL_TRUE || configCount == 0) {
		logError("Could not choose an EGL config");
		return false;
	}

	EGLint nativeFormat = 0;
	eglGetConfigAttrib(app.display, app.config, EGL_NATIVE_VISUAL_ID, &nativeFormat);
	ANativeWindow_setBuffersGeometry(app.window, 0, 0, nativeFormat);

	const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
	app.context = eglCreateContext(app.display, app.config, EGL_NO_CONTEXT, contextAttributes);
	app.surface = eglCreateWindowSurface(app.display, app.config, app.window, nullptr);
	if (app.context == EGL_NO_CONTEXT || app.surface == EGL_NO_SURFACE ||
		eglMakeCurrent(app.display, app.surface, app.surface, app.context) != EGL_TRUE) {
		logError("Could not create the EGL context or window surface");
		return false;
	}
	return true;
}

bool createEyeSwapchain(QuestApp& app, EyeSwapchain& eye, const XrViewConfigurationView& viewConfig, int64_t format)
{
	XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
	createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
	createInfo.format = format;
	createInfo.sampleCount = 1;
	createInfo.width = viewConfig.recommendedImageRectWidth;
	createInfo.height = viewConfig.recommendedImageRectHeight;
	createInfo.faceCount = 1;
	createInfo.arraySize = 1;
	createInfo.mipCount = 1;
	if (!checkXr(xrCreateSwapchain(app.session, &createInfo, &eye.handle), "Could not create an eye swapchain")) {
		return false;
	}

	uint32_t imageCount = 0;
	if (!checkXr(xrEnumerateSwapchainImages(eye.handle, 0, &imageCount, nullptr), "Could not enumerate swapchain images")) {
		return false;
	}
	eye.images.resize(imageCount);
	for (auto& image : eye.images) {
		image = {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR};
	}
	if (!checkXr(
			xrEnumerateSwapchainImages(
				eye.handle,
				imageCount,
				&imageCount,
				reinterpret_cast<XrSwapchainImageBaseHeader*>(eye.images.data())
			),
			"Could not retrieve swapchain images"
		)) {
		return false;
	}

	eye.framebuffers.resize(imageCount);
	glGenFramebuffers(static_cast<GLsizei>(imageCount), eye.framebuffers.data());
	eye.depthBuffers.resize(imageCount);
	glGenRenderbuffers(static_cast<GLsizei>(imageCount), eye.depthBuffers.data());
	for (uint32_t i = 0; i < imageCount; ++i) {
		glBindFramebuffer(GL_FRAMEBUFFER, eye.framebuffers[i]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, eye.images[i].image, 0);
		glBindRenderbuffer(GL_RENDERBUFFER, eye.depthBuffers[i]);
		glRenderbufferStorage(
			GL_RENDERBUFFER,
			GL_DEPTH_COMPONENT16,
			static_cast<GLsizei>(viewConfig.recommendedImageRectWidth),
			static_cast<GLsizei>(viewConfig.recommendedImageRectHeight)
		);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, eye.depthBuffers[i]);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			logError("OpenXR swapchain framebuffer is incomplete");
			return false;
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glBindRenderbuffer(GL_RENDERBUFFER, 0);

	eye.subImage.swapchain = eye.handle;
	eye.subImage.imageRect.offset = {0, 0};
	eye.subImage.imageRect.extent = {
		static_cast<int32_t>(viewConfig.recommendedImageRectWidth),
		static_cast<int32_t>(viewConfig.recommendedImageRectHeight),
	};
	eye.subImage.imageArrayIndex = 0;
	return true;
}

bool createSession(QuestApp& app)
{
	XrGraphicsRequirementsOpenGLESKHR graphicsRequirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
	if (!checkXr(app.getGraphicsRequirements(app.instance, app.systemId, &graphicsRequirements), "Could not query OpenGL ES requirements")) {
		return false;
	}
	const XrVersion eglApiVersion = XR_MAKE_VERSION(3, 0, 0);
	if (eglApiVersion < graphicsRequirements.minApiVersionSupported ||
		eglApiVersion > graphicsRequirements.maxApiVersionSupported) {
		logError("The OpenXR runtime requires a different OpenGL ES version");
		return false;
	}

	XrGraphicsBindingOpenGLESAndroidKHR graphicsBinding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
	graphicsBinding.display = app.display;
	graphicsBinding.config = app.config;
	graphicsBinding.context = app.context;
	XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
	sessionInfo.next = &graphicsBinding;
	sessionInfo.systemId = app.systemId;
	if (!checkXr(xrCreateSession(app.instance, &sessionInfo, &app.session), "Could not create an OpenXR session")) {
		return false;
	}
	if (app.handTrackingSupported) {
		const XrHandEXT handTypes[] = {XR_HAND_LEFT_EXT, XR_HAND_RIGHT_EXT};
		for (size_t i = 0; i < std::size(app.handTrackers); ++i) {
			XrHandTrackerCreateInfoEXT trackerInfo{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
			trackerInfo.hand = handTypes[i];
			trackerInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
			const XrResult result = app.createHandTracker(app.session, &trackerInfo, &app.handTrackers[i]);
			if (XR_FAILED(result)) {
				__android_log_print(
					ANDROID_LOG_WARN,
					logTag,
					"Could not create an OpenXR hand tracker (result %d)",
					result
				);
			}
			else {
				__android_log_print(
					ANDROID_LOG_INFO,
					logTag,
					"Created OpenXR hand tracker for %s hand",
					i == 0 ? "left" : "right"
				);
			}
		}
	}

	XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
	attachInfo.countActionSets = 1;
	attachInfo.actionSets = &app.actionSet;
	if (!checkXr(xrAttachSessionActionSets(app.session, &attachInfo), "Could not attach the gameplay action set")) {
		return false;
	}
	const std::array<XrPath, 2> handPaths{app.leftHandPath, app.rightHandPath};
	for (size_t i = 0; i < app.gripSpaces.size(); ++i) {
		XrActionSpaceCreateInfo gripInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
		gripInfo.action = app.gripPoseAction;
		gripInfo.subactionPath = handPaths[i];
		gripInfo.poseInActionSpace.orientation.w = 1.0f;
		if (!checkXr(xrCreateActionSpace(app.session, &gripInfo, &app.gripSpaces[i]), "Could not create a controller grip space")) {
			return false;
		}
	}

	XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	app.usesStageSpace = true;
	app.localFloorCalibrated = false;
	spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
	spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
	XrResult spaceResult = xrCreateReferenceSpace(app.session, &spaceInfo, &app.appSpace);
	if (spaceResult == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED) {
		app.usesStageSpace = false;
		spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
		spaceResult = xrCreateReferenceSpace(app.session, &spaceInfo, &app.appSpace);
	}
	if (!checkXr(spaceResult, "Could not create the OpenXR reference space")) {
		return false;
	}

	uint32_t viewCount = 0;
	if (!checkXr(
			xrEnumerateViewConfigurationViews(app.instance, app.systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr),
			"Could not enumerate stereo views"
		) || viewCount != app.eyes.size()) {
		logError("The OpenXR runtime did not provide two stereo views");
		return false;
	}
	std::array<XrViewConfigurationView, 2> viewConfigs{};
	for (auto& viewConfig : viewConfigs) {
		viewConfig = {XR_TYPE_VIEW_CONFIGURATION_VIEW};
	}
	if (!checkXr(
			xrEnumerateViewConfigurationViews(
				app.instance,
				app.systemId,
				XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
				viewCount,
				&viewCount,
				viewConfigs.data()
			),
			"Could not retrieve stereo view configuration"
		)) {
		return false;
	}

	uint32_t formatCount = 0;
	if (!checkXr(xrEnumerateSwapchainFormats(app.session, 0, &formatCount, nullptr), "Could not enumerate swapchain formats")) {
		return false;
	}
	std::vector<int64_t> formats(formatCount);
	if (!checkXr(xrEnumerateSwapchainFormats(app.session, formatCount, &formatCount, formats.data()), "Could not retrieve swapchain formats")) {
		return false;
	}
	const int64_t colorFormat = GL_RGBA8;
	if (std::find(formats.begin(), formats.end(), colorFormat) == formats.end()) {
		logError("The OpenXR runtime does not support GL_RGBA8 swapchains");
		return false;
	}

	for (size_t i = 0; i < app.eyes.size(); ++i) {
		app.views[i] = {XR_TYPE_VIEW};
		if (!createEyeSwapchain(app, app.eyes[i], viewConfigs[i], colorFormat)) {
			return false;
		}
	}
	return true;
}

void destroySession(QuestApp& app)
{
	for (XrHandTrackerEXT& tracker : app.handTrackers) {
		if (tracker != XR_NULL_HANDLE) {
			const XrResult result = app.destroyHandTracker(tracker);
			if (XR_FAILED(result)) {
				logError("Could not destroy an OpenXR hand tracker", result);
			}
			tracker = XR_NULL_HANDLE;
		}
	}
	for (XrSpace& gripSpace : app.gripSpaces) {
		if (gripSpace != XR_NULL_HANDLE) {
			checkXr(xrDestroySpace(gripSpace), "Could not destroy a controller grip space");
			gripSpace = XR_NULL_HANDLE;
		}
	}
	for (auto& eye : app.eyes) {
		if (!eye.framebuffers.empty()) {
			glDeleteFramebuffers(static_cast<GLsizei>(eye.framebuffers.size()), eye.framebuffers.data());
			eye.framebuffers.clear();
		}
		if (!eye.depthBuffers.empty()) {
			glDeleteRenderbuffers(static_cast<GLsizei>(eye.depthBuffers.size()), eye.depthBuffers.data());
			eye.depthBuffers.clear();
		}
		if (eye.handle != XR_NULL_HANDLE) {
			checkXr(xrDestroySwapchain(eye.handle), "Could not destroy an eye swapchain");
			eye.handle = XR_NULL_HANDLE;
		}
		eye.images.clear();
	}
	if (app.appSpace != XR_NULL_HANDLE) {
		checkXr(xrDestroySpace(app.appSpace), "Could not destroy the OpenXR reference space");
		app.appSpace = XR_NULL_HANDLE;
	}
	if (app.session != XR_NULL_HANDLE) {
		checkXr(xrDestroySession(app.session), "Could not destroy the OpenXR session");
		app.session = XR_NULL_HANDLE;
	}
}

void destroyEgl(QuestApp& app)
{
	if (app.rendererInitialized) {
		app.renderer.shutdown();
		app.rendererInitialized = false;
	}
	if (app.display != EGL_NO_DISPLAY) {
		eglMakeCurrent(app.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (app.surface != EGL_NO_SURFACE) {
			eglDestroySurface(app.display, app.surface);
			app.surface = EGL_NO_SURFACE;
		}
		if (app.context != EGL_NO_CONTEXT) {
			eglDestroyContext(app.display, app.context);
			app.context = EGL_NO_CONTEXT;
		}
		eglTerminate(app.display);
		app.display = EGL_NO_DISPLAY;
	}
}

void updateHandMarkers(QuestApp& app, XrTime predictedDisplayTime)
{
	for (size_t i = 0; i < app.handTrackers.size(); ++i) {
		quest::ControllerMarker& marker = app.handMarkers[i];
		marker.active = false;
		marker.scale = {0.28f, 0.2f, 0.3f};
		if (app.handTrackers[i] == XR_NULL_HANDLE) {
			continue;
		}

		std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT> joints{};
		XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
		locations.jointCount = static_cast<uint32_t>(joints.size());
		locations.jointLocations = joints.data();
		XrHandJointsLocateInfoEXT locateInfo{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
		locateInfo.baseSpace = app.appSpace;
		locateInfo.time = predictedDisplayTime;
		const XrResult result = app.locateHandJoints(app.handTrackers[i], &locateInfo, &locations);
		if (XR_FAILED(result)) {
			if (!app.handTrackingWarningLogged) {
				__android_log_print(ANDROID_LOG_WARN, logTag, "Could not locate OpenXR hand joints (result %d)", result);
				app.handTrackingWarningLogged = true;
			}
			continue;
		}
		const XrHandJointLocationEXT* trackedJoint = &joints[XR_HAND_JOINT_PALM_EXT];
		if ((trackedJoint->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0) {
			trackedJoint = &joints[XR_HAND_JOINT_WRIST_EXT];
		}
		const bool tracked = locations.isActive &&
			(trackedJoint->locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
		const int trackingState = tracked ? 1 : 0;
		if (app.handTrackingStates[i] != trackingState) {
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"%s hand tracking %s (active=%u, jointFlags=0x%llx)",
				i == 0 ? "Left" : "Right",
				tracked ? "is active" : "is waiting for valid joint data",
				static_cast<unsigned int>(locations.isActive),
				static_cast<unsigned long long>(trackedJoint->locationFlags)
			);
			app.handTrackingStates[i] = trackingState;
		}
		if (!tracked) {
			continue;
		}
		marker.active = true;
		marker.position = add(
			rotateYaw(
				{trackedJoint->pose.position.x, trackedJoint->pose.position.y, trackedJoint->pose.position.z},
				app.heading
			),
			app.navigationPosition
		);
	}
}

bool readVectorAction(QuestApp& app, XrAction action, XrPath subactionPath, XrVector2f& value)
{
	XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
	getInfo.action = action;
	getInfo.subactionPath = subactionPath;
	XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
	if (!checkXr(xrGetActionStateVector2f(app.session, &getInfo, &state), "Could not read a controller thumbstick")) {
		return false;
	}
	value = state.isActive ? state.currentState : XrVector2f{};
	return true;
}

bool readFloatAction(QuestApp& app, XrAction action, XrPath subactionPath, float& value)
{
	XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
	getInfo.action = action;
	getInfo.subactionPath = subactionPath;
	XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
	if (!checkXr(xrGetActionStateFloat(app.session, &getInfo, &state), "Could not read a controller trigger")) {
		return false;
	}
	value = state.isActive ? state.currentState : 0.0f;
	return true;
}

bool readBooleanAction(QuestApp& app, XrAction action, XrPath subactionPath, bool& value)
{
	XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
	getInfo.action = action;
	getInfo.subactionPath = subactionPath;
	XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
	if (!checkXr(xrGetActionStateBoolean(app.session, &getInfo, &state), "Could not read the Quest A button")) {
		return false;
	}
	value = state.isActive && state.currentState == XR_TRUE;
	return true;
}

constexpr uint32_t gamepadJumpButton = 1u << 0;
constexpr uint32_t gamepadPrimaryButton = 1u << 1;
constexpr uint32_t gamepadSecondaryButton = 1u << 2;
constexpr uint32_t gamepadLeftTriggerButton = 1u << 3;
constexpr uint32_t gamepadRightTriggerButton = 1u << 4;
constexpr uint32_t gamepadDpadUp = 1u << 5;
constexpr uint32_t gamepadDpadDown = 1u << 6;
constexpr uint32_t gamepadDpadLeft = 1u << 7;
constexpr uint32_t gamepadDpadRight = 1u << 8;

bool isGamepadSource(int32_t source)
{
	const int32_t sourceClass = source & AINPUT_SOURCE_CLASS_MASK;
	return sourceClass == AINPUT_SOURCE_CLASS_JOYSTICK ||
		   (source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
		   (source & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD;
}

uint32_t gamepadButtonForKeyCode(int32_t keyCode)
{
	switch (keyCode) {
	case AKEYCODE_BUTTON_A:
	case AKEYCODE_BUTTON_1:
		return gamepadJumpButton;
	case AKEYCODE_BUTTON_X:
	case AKEYCODE_BUTTON_R1:
		return gamepadPrimaryButton;
	case AKEYCODE_BUTTON_B:
	case AKEYCODE_BUTTON_L1:
		return gamepadSecondaryButton;
	case AKEYCODE_BUTTON_L2:
		return gamepadLeftTriggerButton;
	case AKEYCODE_BUTTON_R2:
		return gamepadRightTriggerButton;
	case AKEYCODE_DPAD_UP:
		return gamepadDpadUp;
	case AKEYCODE_DPAD_DOWN:
		return gamepadDpadDown;
	case AKEYCODE_DPAD_LEFT:
		return gamepadDpadLeft;
	case AKEYCODE_DPAD_RIGHT:
		return gamepadDpadRight;
	default:
		return 0;
	}
}

int32_t handleGamepadInput(android_app* android, AInputEvent* event)
{
	auto& app = *static_cast<QuestApp*>(android->userData);
	if (!isGamepadSource(AInputEvent_getSource(event))) {
		return 0;
	}

	const int32_t deviceId = AInputEvent_getDeviceId(event);
	if (app.gamepad.deviceId != deviceId) {
		app.gamepad = {};
		app.gamepad.deviceId = deviceId;
	}

	if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
		const uint32_t button = gamepadButtonForKeyCode(AKeyEvent_getKeyCode(event));
		if (button == 0) {
			return 0;
		}
		const int32_t action = AKeyEvent_getAction(event);
		if (action == AKEY_EVENT_ACTION_DOWN) {
			app.gamepad.buttons |= button;
		}
		else if (action == AKEY_EVENT_ACTION_UP) {
			app.gamepad.buttons &= ~button;
		}
		else {
			return 0;
		}
		return 1;
	}

	if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
		const size_t pointerCount = AMotionEvent_getPointerCount(event);
		if (pointerCount == 0) {
			return 0;
		}
		const auto axis = [event](int32_t axisId) {
			return AMotionEvent_getAxisValue(event, axisId, 0);
		};
		app.gamepad.leftX = axis(AMOTION_EVENT_AXIS_X);
		app.gamepad.leftY = axis(AMOTION_EVENT_AXIS_Y);

		const float zX = axis(AMOTION_EVENT_AXIS_Z);
		const float rzY = axis(AMOTION_EVENT_AXIS_RZ);
		const float rxX = axis(AMOTION_EVENT_AXIS_RX);
		const float ryY = axis(AMOTION_EVENT_AXIS_RY);
		if (std::abs(rxX) + std::abs(ryY) > std::abs(zX) + std::abs(rzY)) {
			app.gamepad.rightX = rxX;
			app.gamepad.rightY = ryY;
		}
		else {
			app.gamepad.rightX = zX;
			app.gamepad.rightY = rzY;
		}

		app.gamepad.leftTrigger =
			std::max(axis(AMOTION_EVENT_AXIS_LTRIGGER), axis(AMOTION_EVENT_AXIS_BRAKE));
		app.gamepad.rightTrigger =
			std::max(axis(AMOTION_EVENT_AXIS_RTRIGGER), axis(AMOTION_EVENT_AXIS_GAS));
		app.gamepad.hatX = axis(AMOTION_EVENT_AXIS_HAT_X);
		app.gamepad.hatY = axis(AMOTION_EVENT_AXIS_HAT_Y);
		return 1;
	}

	return 0;
}

float applyStickDeadzone(float value)
{
	constexpr float deadzone = 0.18f;
	const float magnitude = std::abs(value);
	if (magnitude <= deadzone) {
		return 0.0f;
	}
	return std::copysign((magnitude - deadzone) / (1.0f - deadzone), value);
}

struct GamepadControls
{
	float moveX = 0.0f;
	float moveY = 0.0f;
	float turnX = 0.0f;
	float turnY = 0.0f;
	bool primary = false;
	bool secondary = false;
	bool jump = false;
};

GamepadControls readGamepadControls(const GamepadState& gamepad)
{
	const auto hasButton = [&gamepad](uint32_t button) {
		return (gamepad.buttons & button) != 0;
	};
	GamepadControls controls;
	const float dpadX = (hasButton(gamepadDpadRight) ? 1.0f : 0.0f) -
						(hasButton(gamepadDpadLeft) ? 1.0f : 0.0f);
	const float dpadY = (hasButton(gamepadDpadUp) ? 1.0f : 0.0f) -
						(hasButton(gamepadDpadDown) ? 1.0f : 0.0f);
	controls.moveX = std::clamp(applyStickDeadzone(gamepad.leftX) + dpadX, -1.0f, 1.0f);
	controls.moveY = std::clamp(-applyStickDeadzone(gamepad.leftY) + dpadY, -1.0f, 1.0f);
	controls.moveX = std::clamp(controls.moveX + applyStickDeadzone(gamepad.hatX), -1.0f, 1.0f);
	controls.moveY = std::clamp(controls.moveY - applyStickDeadzone(gamepad.hatY), -1.0f, 1.0f);
	controls.turnX = applyStickDeadzone(gamepad.rightX);
	controls.turnY = -applyStickDeadzone(gamepad.rightY);
	controls.primary = hasButton(gamepadPrimaryButton) ||
					   hasButton(gamepadRightTriggerButton) || gamepad.rightTrigger > 0.55f;
	controls.secondary = hasButton(gamepadSecondaryButton) ||
						 hasButton(gamepadLeftTriggerButton) || gamepad.leftTrigger > 0.55f;
	controls.jump = hasButton(gamepadJumpButton);
	return controls;
}

bool updateControllerInput(QuestApp& app, XrTime predictedDisplayTime, XrDuration predictedDisplayPeriod)
{
	const GamepadControls gamepad = readGamepadControls(app.gamepad);
	if (!app.focused) {
		for (auto& marker : app.controllerMarkers) {
			marker.active = false;
		}
		for (auto& marker : app.handMarkers) {
			marker.active = false;
		}
		app.audio.setWalking(false);
		app.engine.updateInput(
			gamepad.moveX,
			gamepad.moveY,
			gamepad.turnX,
			gamepad.turnY,
			gamepad.primary,
			gamepad.secondary,
			gamepad.jump,
			0.0f
		);
		return true;
	}

	XrActiveActionSet activeActionSet{app.actionSet, XR_NULL_PATH};
	XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
	syncInfo.countActiveActionSets = 1;
	syncInfo.activeActionSets = &activeActionSet;
	const XrResult syncResult = xrSyncActions(app.session, &syncInfo);
	if (syncResult == XR_SESSION_NOT_FOCUSED) {
		app.focused = false;
		for (auto& marker : app.controllerMarkers) {
			marker.active = false;
		}
		for (auto& marker : app.handMarkers) {
			marker.active = false;
		}
		app.audio.setWalking(false);
		app.engine.updateInput(
			gamepad.moveX,
			gamepad.moveY,
			gamepad.turnX,
			gamepad.turnY,
			gamepad.primary,
			gamepad.secondary,
			gamepad.jump,
			0.0f
		);
		return true;
	}
	if (!checkXr(syncResult, "Could not synchronize OpenXR controller actions")) {
		return false;
	}

	XrVector2f move{};
	XrVector2f turn{};
	float placeValue = 0.0f;
	float removeValue = 0.0f;
	bool jumpPressed = false;
	if (!readVectorAction(app, app.moveAction, app.leftHandPath, move) ||
		!readVectorAction(app, app.turnAction, app.rightHandPath, turn) ||
		!readFloatAction(app, app.placeAction, app.rightHandPath, placeValue) ||
		!readFloatAction(app, app.removeAction, app.leftHandPath, removeValue) ||
		!readBooleanAction(app, app.jumpAction, app.rightHandPath, jumpPressed)) {
		return false;
	}

	move.x = std::clamp(move.x + gamepad.moveX, -1.0f, 1.0f);
	move.y = std::clamp(move.y + gamepad.moveY, -1.0f, 1.0f);
	turn.x = std::clamp(turn.x + gamepad.turnX, -1.0f, 1.0f);
	turn.y = std::clamp(turn.y + gamepad.turnY, -1.0f, 1.0f);
	float seconds = static_cast<float>(predictedDisplayPeriod) * 1.0e-9f;
	seconds = std::clamp(seconds, 0.0f, 0.05f);
	const bool placePressed = placeValue > 0.75f || gamepad.primary;
	const bool removePressed = removeValue > 0.75f || gamepad.secondary;
	const bool jump = jumpPressed || gamepad.jump;
	app.audio.setWalking(move.x * move.x + move.y * move.y > 0.04f);
	app.engine.updateInput(
		move.x,
		move.y,
		turn.x,
		turn.y,
		placePressed,
		removePressed,
		jump,
		seconds
	);
	float cameraPosition[3]{};
	if (app.engine.cameraPose(cameraPosition, app.heading)) {
		app.navigationPosition = {
			cameraPosition[0],
			cameraPosition[1] + app.localFloorOffset,
			cameraPosition[2],
		};
	}

	for (size_t i = 0; i < app.gripSpaces.size(); ++i) {
		XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
		if (!checkXr(
				xrLocateSpace(app.gripSpaces[i], app.appSpace, predictedDisplayTime, &location),
				"Could not locate a Quest controller"
			)) {
			return false;
		}
		const XrSpaceLocationFlags requiredFlags =
			XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
		app.controllerMarkers[i].active = (location.locationFlags & requiredFlags) == requiredFlags;
		if (app.controllerMarkers[i].active) {
			const quest::Vector3 localPosition{
				location.pose.position.x,
				location.pose.position.y,
				location.pose.position.z,
			};
			app.controllerMarkers[i].position = add(
				rotateYaw(localPosition, app.heading),
				app.navigationPosition
			);
		}
	}
	updateHandMarkers(app, predictedDisplayTime);

	return true;
}

bool renderFrame(QuestApp& app)
{
	XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
	XrFrameState frameState{XR_TYPE_FRAME_STATE};
	if (!checkXr(xrWaitFrame(app.session, &waitInfo, &frameState), "Could not wait for an OpenXR frame")) {
		return false;
	}
	XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
	if (!checkXr(xrBeginFrame(app.session, &beginInfo), "Could not begin an OpenXR frame")) {
		return false;
	}

	bool frameValid = updateControllerInput(app, frameState.predictedDisplayTime, frameState.predictedDisplayPeriod);
	XrCompositionLayerProjection projectionLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	std::array<XrCompositionLayerProjectionView, 2> projectionViews{};
	XrViewState viewState{XR_TYPE_VIEW_STATE};
	XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
	locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	locateInfo.displayTime = frameState.predictedDisplayTime;
	locateInfo.space = app.appSpace;
	uint32_t locatedViewCount = 0;
	bool render = frameState.shouldRender;
	if (render &&
		!checkXr(
			xrLocateViews(
				app.session,
				&locateInfo,
				&viewState,
				static_cast<uint32_t>(app.views.size()),
				&locatedViewCount,
				app.views.data()
			),
			"Could not locate OpenXR views"
		)) {
		render = false;
		frameValid = false;
	}
	if (render && locatedViewCount != app.views.size()) {
		logError("OpenXR returned an unexpected number of views");
		render = false;
		frameValid = false;
	}
	if (render && !app.usesStageSpace && !app.localFloorCalibrated) {
		app.localFloorOffset = std::max(0.0f, 1.6f - app.views[0].pose.position.y);
		app.navigationPosition.y = app.localFloorOffset;
		app.localFloorCalibrated = true;
	}
	render = render && (viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0 &&
		 (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0;

	if (render) {
		projectionLayer.space = app.appSpace;
		projectionLayer.viewCount = static_cast<uint32_t>(projectionViews.size());
		projectionLayer.views = projectionViews.data();
		const bool captureFirstSceneTimings = app.engineInitialized && !app.firstEngineFrameTimingLogged;
		const auto snapshotStarted = std::chrono::steady_clock::now();
		const std::vector<quest::EnginePart> worldParts = app.engine.snapshotParts();
		const auto snapshotFinished = std::chrono::steady_clock::now();
		const quest::EngineStatus engineStatus = app.engine.status();
		const auto statusFinished = std::chrono::steady_clock::now();
		const auto stereoRenderStarted = statusFinished;
		if (engineStatus.playerJumping && !app.playerWasJumping && engineStatus.playerHeadFound) {
			app.audio.playJump(sourcePan(engineStatus.playerHeadPosition, app.views.data(), app));
		}
		app.playerWasJumping = engineStatus.playerJumping;
		for (size_t i = 0; i < app.eyes.size(); ++i) {
			auto& eye = app.eyes[i];
			XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
			uint32_t imageIndex = 0;
			if (!checkXr(xrAcquireSwapchainImage(eye.handle, &acquireInfo, &imageIndex), "Could not acquire an eye image")) {
				render = false;
				frameValid = false;
				break;
			}
			XrSwapchainImageWaitInfo swapchainWait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
			swapchainWait.timeout = XR_INFINITE_DURATION;
			if (!checkXr(xrWaitSwapchainImage(eye.handle, &swapchainWait), "Could not wait for an eye image")) {
				render = false;
				frameValid = false;
				break;
			}

			glBindFramebuffer(GL_FRAMEBUFFER, eye.framebuffers[imageIndex]);
			const std::array<float, 16> projection = projectionMatrix(app.views[i].fov);
			const std::array<float, 16> view = viewMatrix(app.views[i].pose, app);
			const std::array<float, 16> viewProjection = multiplyMatrices(projection, view);
			std::array<float, 16> skyView = view;
			skyView[12] = 0.0f;
			skyView[13] = 0.0f;
			skyView[14] = 0.0f;
			const std::array<float, 16> skyViewProjection = multiplyMatrices(projection, skyView);
			app.renderer.render(
				viewProjection.data(),
				skyViewProjection.data(),
				eye.subImage.imageRect.extent.width,
				eye.subImage.imageRect.extent.height,
				worldParts,
				app.controllerMarkers.data(),
				app.handMarkers.data(),
				engineStatus
			);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);

			XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			if (!checkXr(xrReleaseSwapchainImage(eye.handle, &releaseInfo), "Could not release an eye image")) {
				render = false;
				frameValid = false;
				break;
			}
			projectionViews[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
			projectionViews[i].pose = app.views[i].pose;
			projectionViews[i].fov = app.views[i].fov;
			projectionViews[i].subImage = eye.subImage;
		}
		if (captureFirstSceneTimings) {
			const auto snapshotMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				snapshotFinished - snapshotStarted
			).count();
			const auto statusMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				statusFinished - snapshotFinished
			).count();
			const auto stereoRenderMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - stereoRenderStarted
			).count();
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"First engine scene: %zu parts, snapshot %lld ms, status %lld ms, stereo render submission %lld ms",
				worldParts.size(),
				static_cast<long long>(snapshotMs),
				static_cast<long long>(statusMs),
				static_cast<long long>(stereoRenderMs)
			);
			app.firstEngineFrameTimingLogged = true;
		}
	}

	const XrCompositionLayerBaseHeader* layers[] = {
		reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projectionLayer),
	};
	XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
	endInfo.displayTime = frameState.predictedDisplayTime;
	endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	endInfo.layerCount = render ? 1u : 0u;
	endInfo.layers = render ? layers : nullptr;
	const bool frameSubmitted = checkXr(xrEndFrame(app.session, &endInfo), "Could not submit an OpenXR frame");
	return frameValid && frameSubmitted;
}

void handleSessionState(QuestApp& app, XrSessionState state)
{
	if (state == XR_SESSION_STATE_READY && !app.sessionRunning) {
		XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
		beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
		if (checkXr(xrBeginSession(app.session, &beginInfo), "Could not begin the OpenXR session")) {
			app.sessionRunning = true;
			app.exitRequested = false;
			__android_log_print(ANDROID_LOG_INFO, logTag, "OpenXR session is running");
		}
		else {
			app.quitRequested = true;
		}
	}
	else if (state == XR_SESSION_STATE_FOCUSED) {
		app.focused = true;
	}
	else if (state == XR_SESSION_STATE_SYNCHRONIZED || state == XR_SESSION_STATE_VISIBLE) {
		app.focused = false;
	}
	else if (state == XR_SESSION_STATE_STOPPING && app.sessionRunning) {
		app.focused = false;
		if (checkXr(xrEndSession(app.session), "Could not end the OpenXR session")) {
			app.sessionRunning = false;
			app.exitRequested = false;
		}
		else {
			app.quitRequested = true;
		}
	}
}

void pollOpenXrEvents(QuestApp& app)
{
	XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
	XrResult result = XR_SUCCESS;
	while ((result = xrPollEvent(app.instance, &event)) == XR_SUCCESS) {
		if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			const auto* changed = reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
			if (changed->session == app.session) {
				handleSessionState(app, changed->state);
			}
		}
		else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			app.quitRequested = true;
		}
		event = {XR_TYPE_EVENT_DATA_BUFFER};
	}
	if (result != XR_EVENT_UNAVAILABLE && !checkXr(result, "Could not poll OpenXR events")) {
		app.quitRequested = true;
	}
}

void handleAppCommand(android_app* android, int32_t command)
{
	auto& app = *static_cast<QuestApp*>(android->userData);
	if (command == APP_CMD_RESUME) {
		app.resumed = true;
	}
	else if (command == APP_CMD_PAUSE) {
		app.resumed = false;
		requestSessionExit(app);
	}
	else if (command == APP_CMD_INIT_WINDOW) {
		app.window = android->window;
	}
	else if (command == APP_CMD_TERM_WINDOW) {
		app.window = nullptr;
		if (app.sessionRunning) {
			app.sessionTeardownRequested = true;
			requestSessionExit(app);
		}
		else if (app.session != XR_NULL_HANDLE) {
			destroySession(app);
			destroyEgl(app);
		}
		else {
			destroyEgl(app);
		}
	}
}

void shutdown(QuestApp& app)
{
	app.audio.shutdown();
	app.engine.shutdown();
	if (app.sessionRunning) {
		if (!requestSessionExit(app)) {
			return;
		}
		for (int attempt = 0; attempt < 500 && app.sessionRunning; ++attempt) {
			pollOpenXrEvents(app);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		if (app.sessionRunning) {
			logError("OpenXR session did not stop cleanly; leaving native session cleanup to Android");
			return;
		}
	}
	destroySession(app);
	destroyEgl(app);
	if (app.instance != XR_NULL_HANDLE) {
		if (app.actionSet != XR_NULL_HANDLE) {
			checkXr(xrDestroyActionSet(app.actionSet), "Could not destroy the OpenXR action set");
			app.actionSet = XR_NULL_HANDLE;
		}
		checkXr(xrDestroyInstance(app.instance), "Could not destroy the OpenXR instance");
		app.instance = XR_NULL_HANDLE;
	}
}

} // namespace

extern "C" void android_main(android_app* android)
{
	app_dummy();
	QuestApp app;
	app.android = android;
	android->userData = &app;
	android->onAppCmd = handleAppCommand;
	android->onInputEvent = handleGamepadInput;

	if (!initializeOpenXr(app)) {
		shutdown(app);
		return;
	}
	__android_log_print(ANDROID_LOG_INFO, logTag, "OpenXR initialized; waiting for the headset session");

	while (!android->destroyRequested && !app.quitRequested) {
		int events = 0;
		android_poll_source* source = nullptr;
		const int timeout = app.resumed && app.sessionRunning ? 0 : 100;
		if (ALooper_pollOnce(timeout, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source != nullptr) {
			source->process(android, source);
		}
		if (android->destroyRequested || app.quitRequested) {
			break;
		}

		if (app.window != nullptr && app.session == XR_NULL_HANDLE) {
			const auto eglInitializationStarted = std::chrono::steady_clock::now();
			if (!initializeEgl(app)) {
				destroySession(app);
				destroyEgl(app);
				app.quitRequested = true;
				continue;
			}
			const auto eglInitializationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - eglInitializationStarted
			).count();
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"EGL initialization took %lld ms",
				static_cast<long long>(eglInitializationMs)
			);
			const auto rendererInitializationStarted = std::chrono::steady_clock::now();
			if (!app.renderer.initialize(android->activity->assetManager)) {
				destroySession(app);
				destroyEgl(app);
				app.quitRequested = true;
				continue;
			}
			app.rendererInitialized = true;
			const auto rendererInitializationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - rendererInitializationStarted
			).count();
			__android_log_print(
				ANDROID_LOG_INFO,
				logTag,
				"GLES renderer initialization took %lld ms",
				static_cast<long long>(rendererInitializationMs)
			);
			if (!createSession(app)) {
				destroySession(app);
				destroyEgl(app);
				app.quitRequested = true;
				continue;
			}
		}
		if (app.instance != XR_NULL_HANDLE) {
			pollOpenXrEvents(app);
		}
		if (app.sessionTeardownRequested && !app.sessionRunning) {
			destroySession(app);
			destroyEgl(app);
			app.sessionTeardownRequested = false;
		}
		if (app.window != nullptr && app.surface != EGL_NO_SURFACE && app.resumed && app.sessionRunning) {
			if (!renderFrame(app)) {
				app.quitRequested = true;
			}
			else if (!app.engineInitialized) {
				__android_log_print(ANDROID_LOG_INFO, logTag, "First OpenXR frame submitted; initializing engine");
				if (!app.engine.initialize(android->activity->assetManager, android->activity->internalDataPath)) {
					logError("Could not initialize the OpenRBX engine DataModel");
					app.quitRequested = true;
				}
				else {
					app.engineInitialized = true;
					__android_log_print(ANDROID_LOG_INFO, logTag, "OpenRBX engine initialized");
					const auto audioInitializationStarted = std::chrono::steady_clock::now();
					if (!app.audio.initialize(android->activity->assetManager)) {
						__android_log_print(ANDROID_LOG_WARN, logTag, "Quest audio initialization failed");
					}
					const auto audioInitializationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
						std::chrono::steady_clock::now() - audioInitializationStarted
					).count();
					__android_log_print(
						ANDROID_LOG_INFO,
						logTag,
						"Quest audio initialization took %lld ms",
						static_cast<long long>(audioInitializationMs)
					);
				}
			}
		}
	}

	shutdown(app);
}
