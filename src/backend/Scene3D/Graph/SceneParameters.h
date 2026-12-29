#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The 3D node types of the graph and their value layouts: the single source
// of truth for parameter order, ranges and defaults. The effect catalog
// (Effects/Catalog/Library/Scene3DEffects.cpp) turns these specs into its
// EffectParameters; the scene evaluator reads values by the offsets below.
// Plain C++ (no Qt), so the 3D module and its tests stay independent of the
// effect graph.
enum class SceneOp : std::uint8_t {
    Mesh = 0,      // generator: primitive or 3D file, with transform and surface
    Camera = 1,    // generator: perspective camera with transform
    Light = 2,     // generator: directional, point, spot or environment light
    Transform = 3, // scene in, scene out: moves the whole input
    Merge = 4,     // two scenes in (Main, Second), one out
    Card = 5,      // Convert to 3D: a 2D picture as a plane in space (SceneCard)
    // Managers: optional extensions docked below a Render 3D node (its
    // Mesh / Light / Camera docks). They never reach a SceneRecipe as rows
    // of their own: the graph compiler resolves them per frame into the
    // rows of the generators they collect (SceneManagers.h).
    MeshManager = 6,   // Mesh 3D nodes: visibility, shading override
    LightManager = 7,  // Light 3D nodes: on/off, master intensity, tint
    CameraManager = 8, // Camera 3D nodes with frame ranges and profiles
    Text = 9,          // generator: extruded text (Model/ExtrudedText.h)
    Simulation = 10,   // generator: what a Simulation Subnet holds (Simulation/SimulationRecipe.h)
    Fog = 11           // the air of the scene (SceneFog)
};
inline constexpr int SceneOpCount = 12;

// True for the three manager ops (they connect only into their dock).
constexpr bool isSceneManager(SceneOp op) noexcept {
    return op == SceneOp::MeshManager || op == SceneOp::LightManager || op == SceneOp::CameraManager;
}
// The generator a manager collects (Mesh, Light, Camera); `op` itself otherwise.
constexpr SceneOp managedOp(SceneOp op) noexcept {
    return op == SceneOp::MeshManager    ? SceneOp::Mesh
           : op == SceneOp::LightManager ? SceneOp::Light
           : op == SceneOp::CameraManager ? SceneOp::Camera
                                          : op;
}

struct SceneParameterSpec {
    enum class Kind : std::uint8_t { Number, Choice, Color };
    const char* id = "";
    const char* label = "";
    Kind kind = Kind::Number;
    float minimum = 0.0F;
    float maximum = 1.0F;
    float defaultValue = 0.0F;
    std::array<float, 3> defaultColor{0.0F, 0.0F, 0.0F};
    std::vector<const char*> choices;
    const char* unit = "";
    // Added after projects were saved: what those mean (EffectParameter::missingValue).
    std::optional<float> missingValue;
    // Shown only while the choice `visibleIf` has one of `visibleFor`.
    const char* visibleIf = "";
    std::vector<int> visibleFor;
    const char* section = "";
    int slot = -1; // of a manager it belongs to
    // Added after the node had got values of its own behind these (TrackLinkValues):
    // in the node it comes after them, in a recipe row after the other specs.
    bool afterNode = false;

    int floatCount() const noexcept { return kind == Kind::Color ? 3 : 1; }
};

// Parameters of each op, in value order (Color = 3 floats).
const std::vector<SceneParameterSpec>& sceneParameters(SceneOp op);
// Parameters of the Render 3D node (the bridge into the 2D chain).
const std::vector<SceneParameterSpec>& renderParameters();
// Defaults flattened like EffectInstance::values.
std::vector<float> defaultValues(const std::vector<SceneParameterSpec>& specs);

// Float offsets. Every op that places something starts with the same
// transform block, so Transform3D, Mesh3D, Camera3D, Light3D and the
// Merge3D offset share one layout.
namespace SceneValues {
// Transform block (14 floats).
inline constexpr int TranslateX = 0;
inline constexpr int TranslateY = 1;
inline constexpr int TranslateZ = 2;
inline constexpr int RotateX = 3;
inline constexpr int RotateY = 4;
inline constexpr int RotateZ = 5;
inline constexpr int ScaleX = 6;
inline constexpr int ScaleY = 7;
inline constexpr int ScaleZ = 8;
inline constexpr int UniformScale = 9;
inline constexpr int RotationOrderChoice = 10; // choice: XYZ, XZY, YXZ, YZX, ZXY, ZYX
inline constexpr int PivotX = 11;
inline constexpr int PivotY = 12;
inline constexpr int PivotZ = 13;
inline constexpr int TransformFloats = 14;
// Transform 3D alone, after the block: Scene3D/Math/Inertia.h.
inline constexpr int TransformSwing = TransformFloats;       // seconds, 0 = it turns as the keys say
inline constexpr int TransformSettle = TransformFloats + 1;

// How a surface takes light and lets it through: the same block in Mesh3D
// and in cards.
inline constexpr int SurfaceMetallic = 0;
inline constexpr int SurfaceRoughness = 1;
inline constexpr int SurfaceNormalStrength = 2;
inline constexpr int SurfaceOpacity = 3;
inline constexpr int SurfaceAlphaMode = 4;      // choice: SurfaceAlpha
inline constexpr int SurfaceAlphaThreshold = 5;
inline constexpr int SurfaceCulling = 6;        // choice: CullingMode
inline constexpr int SurfaceCastShadows = 7;    // choice: Off, On
inline constexpr int SurfaceFrontOnly = 8;      // choice: Off, On (projection)
inline constexpr int SurfaceOcclusion = 9;      // choice: Off, On (projection)
inline constexpr int SurfaceFloats = 10;
// How a projection moves with time (Mesh3D and cards).
enum class ProjectionHold : int { Follow = 0, Hold = 1, Lock = 2 };

// Mesh3D (after the transform block). The files are the lines of the node's
// text: the geometry, then a picture per TextureSlot.
inline constexpr int MeshSource = TransformFloats;        // choice: File, Cube, Plane, Sphere
inline constexpr int MeshColor = TransformFloats + 1;     // rgb (linear)
inline constexpr int MeshEmission = TransformFloats + 4;  // rgb, unclamped
inline constexpr int MeshUnlit = TransformFloats + 7;     // choice: SurfaceShading
inline constexpr int MeshSurface = TransformFloats + 8;   // + surface block
inline constexpr int MeshProjectionHold = MeshSurface + SurfaceFloats; // choice: ProjectionHold
inline constexpr int MeshProjectionFrame = MeshProjectionHold + 1;
inline constexpr int MeshFileCamera = MeshProjectionHold + 2; // choice: Ignore, Use
inline constexpr int MeshTimeScale = MeshProjectionHold + 3;  // time codes of the file per frame
inline constexpr int MeshTimeOffset = MeshProjectionHold + 4; // time codes
inline constexpr int MeshTrackLink = MeshProjectionHold + 5;  // TrackLinkValues, in the node alone
inline constexpr int MeshMaterials = MeshProjectionHold + 5;  // choice: From File, This Node
inline constexpr int MeshTake = MeshProjectionHold + 6;       // SceneImportOptions::take
inline constexpr int MeshTransmission = MeshProjectionHold + 7; // SurfaceMaterial::transmission
inline constexpr int MeshIor = MeshProjectionHold + 8;
inline constexpr int MeshDetail = MeshProjectionHold + 9; // SurfaceMaterial::detail
inline constexpr int MeshDetailSize = MeshProjectionHold + 10;
inline constexpr int MeshFloats = MeshProjectionHold + 11;
enum class MeshSourceKind : int { File = 0, Cube = 1, Plane = 2, Sphere = 3 };

// Camera3D.
inline constexpr int FocalLength = TransformFloats;
inline constexpr int FilmbackWidth = TransformFloats + 1;
inline constexpr int FilmbackHeight = TransformFloats + 2;
inline constexpr int PixelAspect = TransformFloats + 3;
inline constexpr int NearClip = TransformFloats + 4;
inline constexpr int FarClip = TransformFloats + 5;
inline constexpr int FilmFitChoice = TransformFloats + 6;
inline constexpr int CameraFloats = TransformFloats + 7;

// Light3D.
inline constexpr int LightColor = TransformFloats;         // rgb
inline constexpr int LightIntensity = TransformFloats + 3;
inline constexpr int LightKindChoice = TransformFloats + 4; // choice: LightKind
inline constexpr int LightCone = TransformFloats + 5;       // full angle, degrees
inline constexpr int LightPenumbra = TransformFloats + 6;   // degrees
inline constexpr int LightShadows = TransformFloats + 7;    // choice: Off, On
inline constexpr int LightShadowFilter = TransformFloats + 8;     // choice: ShadowFilter
inline constexpr int LightShadowResolution = TransformFloats + 9; // choice: 1024, 2048, 4096
inline constexpr int LightShadowBias = TransformFloats + 10;
inline constexpr int LightShadowSoftness = TransformFloats + 11;
inline constexpr int LightTrackLink = TransformFloats + 12; // TrackLinkValues, in the node alone
inline constexpr int LightEnvironmentShadows = TransformFloats + 12; // choice: Off, On
inline constexpr int LightWidth = TransformFloats + 13;  // metres, of an area light
inline constexpr int LightHeight = TransformFloats + 14;
inline constexpr int LightFloats = TransformFloats + 15;

// Merge3D: the camera choice, then the transform block of the Second input
// (the node's text names the camera for "By name").
inline constexpr int MergeCamera = 0; // choice: Main input, Second input, By name
inline constexpr int MergeOffset = 1; // + transform block offsets
// Where the transform block of `op` starts.
constexpr int transformBlockOf(SceneOp op) noexcept { return op == SceneOp::Merge ? MergeOffset : 0; }
inline constexpr int MergeFloats = 1 + TransformFloats;

// Convert to 3D (card): the transform block, the projection, the surface,
// then what its Depth Map does.
inline constexpr int CardProjectionHold = TransformFloats;      // choice: ProjectionHold
inline constexpr int CardProjectionFrame = TransformFloats + 1; // clip frame of the held projector
inline constexpr int CardSurface = TransformFloats + 2;         // + surface block
inline constexpr int CardShading = CardSurface + SurfaceFloats; // choice: SurfaceShading
inline constexpr int CardColumns = CardShading + 1;
inline constexpr int CardRows = CardShading + 2;
inline constexpr int CardDisplacement = CardShading + 3; // metres
inline constexpr int CardDepthMap = CardShading + 4;     // choice: SceneCard::DepthMap
inline constexpr int CardFloats = CardShading + 5;
inline constexpr int CardMaximumSubdivision = 256;

// Text3D: the transform block, the text and its extrusion, the surface of the
// front face, what bevel and sides have of their own, then where the letters
// go by themselves.
inline constexpr int TextSize = TransformFloats;             // metres per em
inline constexpr int TextDepth = TransformFloats + 1;        // metres
inline constexpr int TextBevelWidth = TransformFloats + 2;   // metres
inline constexpr int TextBevelProfile = TransformFloats + 3; // choice: BevelProfile
inline constexpr int TextBevelSubdivisions = TransformFloats + 4;
inline constexpr int TextBold = TransformFloats + 5;         // choice: Off, On
inline constexpr int TextItalic = TransformFloats + 6;       // choice: Off, On
inline constexpr int TextAlignment = TransformFloats + 7;    // choice: Left, Center, Right
inline constexpr int TextTracking = TransformFloats + 8;     // em
inline constexpr int TextWordSpacing = TransformFloats + 9;  // em
inline constexpr int TextLineSpacing = TransformFloats + 10; // of the font's own
inline constexpr int TextColor = TransformFloats + 11;       // rgb (linear)
inline constexpr int TextEmission = TextColor + 3;           // rgb, unclamped
inline constexpr int TextShading = TextColor + 6;            // choice: SurfaceShading
inline constexpr int TextSurface = TextColor + 7;            // + surface block
inline constexpr int TextProjectionHold = TextSurface + SurfaceFloats; // choice: ProjectionHold
inline constexpr int TextProjectionFrame = TextProjectionHold + 1;
// + zone block: Bevel, then Sides.
inline constexpr int TextZones = TextProjectionHold + 2;
inline constexpr int ZoneOwn = 0;      // choice: As Front, Own
inline constexpr int ZoneColor = 1;    // rgb
inline constexpr int ZoneEmission = 4; // rgb
inline constexpr int ZoneMetallic = 7;
inline constexpr int ZoneRoughness = 8;
inline constexpr int ZoneFloats = 9;
inline constexpr int TextLetters = TextZones + 2 * ZoneFloats;
inline constexpr int LetterMode = 0;     // choice: LetterSpread
inline constexpr int LetterMove = 1;     // metres, x y z
inline constexpr int LetterTurn = 4;     // degrees, x y z
inline constexpr int LetterScale = 7;
inline constexpr int LetterPhase = 8;    // Stagger: 0 all away .. 1 all in place; Wave: turns; Random: steps
inline constexpr int LetterSpreadWidth = 9; // letters in motion at once, or per wave
inline constexpr int LetterSeed = 10;
inline constexpr int LetterFloats = 11;
inline constexpr int TextFloats = TextLetters + LetterFloats; // in the node; its TrackLinkValues follow
inline constexpr int TextTransmission = TextFloats; // in a recipe row
inline constexpr int TextIor = TextFloats + 1;
enum class LetterSpread : int { All = 0, Stagger = 1, Wave = 2, Random = 3 };
// Pictures of a text row (SceneRecipeNode::pictures).
inline constexpr std::size_t TextFrontPicture = 0;
inline constexpr std::size_t TextBevelPicture = 1;
inline constexpr std::size_t TextSidesPicture = 2;
inline constexpr std::size_t TextNormalPicture = 3;
inline constexpr std::size_t TextEmissionPicture = 4;

// Render3D.
inline constexpr int RenderPrecision = 0;  // choice: Settings default, Half (16 bit), Float (32 bit)
inline constexpr int RenderScale = 1;      // resolution relative to the timeline format
inline constexpr int RenderBackground = 2; // rgb
inline constexpr int RenderBackgroundAlpha = 5;
inline constexpr int RenderAmbient = 6;
inline constexpr int RenderHeadlight = 7;  // choice: Off, On (used when the scene has no light)
inline constexpr int RenderDepthOutput = 8;        // choice: Render3DOptions::DepthOutput
inline constexpr int RenderMotionSamples = 9; // moments of Render3DOptions::MotionBlur::Samples
inline constexpr int RenderMotionBlur = 10;   // Render3DOptions::MotionBlur
inline constexpr int RenderShutterAngle = 11; // degrees, 360 = a whole frame
inline constexpr int RenderShutterPhase = 12; // where it opens, -90 with 180 = around the frame
inline constexpr int RenderReflections = 13;  // Render3DOptions::Reflections
inline constexpr int RenderDeepTaps = 14;     // choice: 1, 4, 8 (Render3DOptions::deepTaps)
inline constexpr int RenderEngine = 15;       // choice: Render3DOptions::Engine
inline constexpr int RenderPathSamples = 16;  // the rest: Render3DOptions::Paths
inline constexpr int RenderPathBounces = 17;
inline constexpr int RenderPathDenoise = 18;  // choice: Off, On
inline constexpr int RenderPathClamp = 19;
inline constexpr int RenderHoldout = 20; // choice: Off, On (Render3DOptions::holdout)
inline constexpr int RenderPathParticles = 21; // choice: Off, On

// Managers: a list of input slots, slot = port (see SceneManagers.h). A node shows
// those in use and the next one.
inline constexpr int ManagerSlots = 64;

// Mesh Manager.
inline constexpr int MeshManagerShading = 0;  // choice: As mesh, then SurfaceShading
inline constexpr int MeshManagerVisible = 1;  // + slot; choice: Hidden, Visible

// Height Fog 3D.
inline constexpr int FogColor = 0;        // rgb
inline constexpr int FogDensity = 3;      // 1 / km, on its ground
inline constexpr int FogGround = 4;       // metres
inline constexpr int FogFalloff = 5;      // metres up to 1 / e of it; with a curve to its top
inline constexpr int FogAnisotropy = 6;
inline constexpr int FogStart = 7;        // metres from the camera
inline constexpr int FogOpacity = 8;
inline constexpr int FogChunks = 9;
inline constexpr int FogAlong = 10;       // choice: Vertical, Horizontal, Both
inline constexpr int FogDistance = 11;    // metres from the camera to where it is thickest
inline constexpr int FogFloats = 12; // in a recipe row its curves follow, up and out: whether there is one, then SceneFog::Knots of it

// Light Manager.
inline constexpr int LightManagerTint = 0;       // rgb, multiplies every light colour
inline constexpr int LightManagerIntensity = 3;  // multiplies every light intensity
inline constexpr int LightManagerOn = 4;         // + slot; choice: Off, On

// Camera Manager: one block per slot.
inline constexpr int CameraSlotOn = 0;       // choice: Off, On
inline constexpr int CameraSlotStart = 1;    // first clip frame (source frame) the slot films
inline constexpr int CameraSlotEnd = 2;      // last clip frame, inclusive
inline constexpr int CameraSlotProfile = 3;  // choice: cameraProfiles() (0 = from camera)
inline constexpr int CameraSlotFloats = 4;
inline constexpr int CameraManagerFloats = CameraSlotFloats * ManagerSlots;
constexpr int cameraSlotValue(int slot, int field) noexcept { return slot * CameraSlotFloats + field; }
} // namespace SceneValues
