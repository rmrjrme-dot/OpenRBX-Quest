# OpenRBX Quest

This Gradle project is the Android/Meta Quest OpenXR target. It builds an
arm64 APK independently of the desktop Qt client:

```sh
cd Quest
./gradlew assembleDebug
```

Install the debug APK on a connected Quest with:

```sh
./gradlew installDebug
```

Use Android Studio's SDK Manager to install Android SDK Platform 35, NDK
27.2.12479018, and CMake 3.22.1, and use Java 17 or newer. The first Gradle
build downloads the Android Gradle Plugin and Khronos OpenXR Android loader.
The app requires Android API 30 or newer. The debug APK is written to
`app/build/outputs/apk/debug/app-debug.apk`.

The native app creates and runs the engine's real `DataModel`, `Workspace`,
`RunService`, and `ControllerService`. For a lightweight test scene, the
World Headquarters place is temporarily not loaded; a static baseplate is used
instead. The place asset remains bundled for later restoration. The app starts
a local `Players` service, creates a `QuestPlayer`,
and calls the engine's `Player::loadCharacter()` to load the standard-size
Humanoid rig and its animation script. This is a local Play Solo session; it
does not connect to Roblox or a server. The in-headset panel reports live
DataModel, RunService, player, Humanoid, character-part, and simulation state.
Each frame, the GLES renderer reads current part transforms, colors, transparency,
and shape from the engine workspace. The six-face skybox is loaded from the
same content pack, and the renderer applies lighting using the engine's
`Lighting` service values. Native AAudio plays a jump cue on the Humanoid's
actual jumping state transition and looped footsteps while moving. A head-locked health
bar displays the local Humanoid's current health. A paired USB or Bluetooth
gamepad uses the left stick or D-pad to move, the right stick to turn the
camera, and A to jump. X/R1 and B/L1, or the right and left triggers, send
primary and secondary engine GUI input. Quest Touch controllers are rendered as
blocks; when the runtime supports `XR_EXT_hand_tracking`, tracked palms or
wrists are rendered as blocks. Android logs report hand-tracking support and
when joint data becomes valid.

The renderer reads `SpecialMesh` type and scale from engine instances and
renders the rig's built-in Head mesh and imported face decal. The bundled
`humanoidAnimate` script runs in the engine's `ScriptContext`, drives the rig's
Motor joints for walking and jumping, and the renderer displays the resulting
engine part transforms.

The selected runtime assets come from the pinned revision of
[`MaximumADHD/Roblox-2007-Client`](https://github.com/MaximumADHD/Roblox-2007-Client).
Their exact provenance and the walk-sound conversion are recorded in
`app/src/main/assets/quest-content/SOURCE.txt`.

This is an early Android engine port, not feature-complete parity with the
desktop client. It uses a GLES backend rather than the desktop G3D renderer;
the desktop asset provider, full client UI, networking, and spatial,
engine-managed Sound instances are not yet integrated. The bundled cues use
native AAudio playback. A physical Quest is required to validate OpenXR runtime
behavior; no headset is available in this build environment.

The OpenXR loader is supplied as a Gradle Prefab dependency. Khronos header
and loader licenses are included by that dependency; the Quest application
code is covered by the repository license.
