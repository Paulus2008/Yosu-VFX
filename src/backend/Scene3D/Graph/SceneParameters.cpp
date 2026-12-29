#include "SceneParameters.h"

#include "SceneManagers.h"

#include <deque>
#include <iterator>
#include <string>

namespace {

using Spec = SceneParameterSpec;

Spec number(const char* id, const char* label, float minimum, float maximum, float value,
            const char* unit = "") {
    Spec spec;
    spec.id = id;
    spec.label = label;
    spec.minimum = minimum;
    spec.maximum = maximum;
    spec.defaultValue = value;
    spec.unit = unit;
    return spec;
}

Spec choice(const char* id, const char* label, std::vector<const char*> choices, int value = 0) {
    Spec spec;
    spec.id = id;
    spec.label = label;
    spec.kind = Spec::Kind::Choice;
    spec.maximum = static_cast<float>(choices.size() - 1);
    spec.defaultValue = static_cast<float>(value);
    spec.choices = std::move(choices);
    return spec;
}

Spec color(const char* id, const char* label, std::array<float, 3> value, float maximum = 1.0F) {
    Spec spec;
    spec.id = id;
    spec.label = label;
    spec.kind = Spec::Kind::Color;
    spec.maximum = maximum;
    spec.defaultColor = value;
    return spec;
}

Spec added(float missing, Spec spec) {
    spec.missingValue = missing;
    return spec;
}

Spec afterNode(Spec spec) {
    spec.afterNode = true;
    return spec;
}

Spec shownFor(const char* id, std::vector<int> values, Spec spec) {
    spec.visibleIf = id;
    spec.visibleFor = std::move(values);
    return spec;
}

void addSection(std::vector<Spec>& specs, const char* section, std::vector<Spec> group) {
    for (Spec& spec : group) {
        spec.section = section;
        specs.push_back(std::move(spec));
    }
}

const std::vector<const char*> OffOn{"Off", "On"};
const std::vector<const char*> Shadings{"PBR (GGX)", "Unlit", "Shadow Catcher"};
const std::vector<const char*> ProjectionHolds{"Follow frame", "Hold frame", "Lock to surface"};

// SceneValues::Surface...: `alphaMode`, `culling` and `casts` are what a new node
// starts with. Older projects saw every surface from both sides, matte and
// without shadows.
std::vector<Spec> surfaceSpecs(int alphaMode, int culling, int casts, int olderAlphaMode) {
    return {added(0.0F, number("metallic", "Metallic", 0.0F, 1.0F, 0.0F)),
            added(1.0F, number("roughness", "Roughness", 0.0F, 1.0F, 0.5F)),
            added(1.0F, number("normalStrength", "Normal Strength", 0.0F, 10.0F, 1.0F)),
            added(1.0F, number("opacity", "Opacity", 0.0F, 1.0F, 1.0F)),
            added(static_cast<float>(olderAlphaMode),
                  choice("alphaMode", "Alpha", {"Opaque", "Cutout", "Blend"}, alphaMode)),
            shownFor("alphaMode", {1}, added(0.5F, number("alphaThreshold", "Alpha Threshold", 0.0F, 1.0F, 0.5F))),
            added(2.0F, choice("culling", "Culling", {"Backface", "Frontface", "Double-Sided"}, culling)),
            added(1.0F, choice("castShadows", "Cast Shadows", OffOn, casts))};
}

// Only paths go through a surface (Render3DOptions::Engine::Paths).
std::vector<Spec> glassSpecs() {
    return {afterNode(added(0.0F, number("transmission", "Transmission", 0.0F, 1.0F, 0.0F))),
            afterNode(added(1.5F, number("ior", "Index of Refraction", 1.0F, 3.0F, 1.5F)))};
}

std::vector<Spec> projectionSpecs() {
    return {added(0.0F, choice("projectFrontOnly", "Project Front Only", OffOn)),
            added(0.0F, choice("projectOcclusion", "Projection Occlusion", OffOn))};
}

void addTransform(std::vector<Spec>& specs) {
    specs.push_back(number("translateX", "Translate X", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("translateY", "Translate Y", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("translateZ", "Translate Z", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("rotateX", "Rotate X", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"));
    specs.push_back(number("rotateY", "Rotate Y", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"));
    specs.push_back(number("rotateZ", "Rotate Z", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"));
    specs.push_back(number("scaleX", "Scale X", -1000.0F, 1000.0F, 1.0F));
    specs.push_back(number("scaleY", "Scale Y", -1000.0F, 1000.0F, 1.0F));
    specs.push_back(number("scaleZ", "Scale Z", -1000.0F, 1000.0F, 1.0F));
    specs.push_back(number("uniformScale", "Uniform Scale", 0.0001F, 10000.0F, 1.0F));
    specs.push_back(choice("rotationOrder", "Rotation Order", {"XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX"}));
    specs.push_back(number("pivotX", "Pivot X", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("pivotY", "Pivot Y", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("pivotZ", "Pivot Z", -100000.0F, 100000.0F, 0.0F, "m"));
}

std::vector<Spec> meshSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    specs.push_back(choice("source", "Geometry", {"File", "Cube", "Plane", "Sphere"}, 1));
    specs.push_back(color("color", "Base Color", {0.8F, 0.8F, 0.8F}));
    specs.push_back(color("emission", "Emission", {0.0F, 0.0F, 0.0F}, 100.0F));
    specs.push_back(choice("shading", "Shading", Shadings));
    addSection(specs, "Surface", surfaceSpecs(0, 0, 1, 0));
    addSection(specs, "Projection", projectionSpecs());
    addSection(specs, "Projection",
               {added(0.0F, choice("projectionHold", "Projection", ProjectionHolds)),
                shownFor("projectionHold", {1, 2},
                         added(0.0F, number("projectionFrame", "Projection Frame", -1000000.0F, 1000000.0F, 0.0F, "f")))});
    addSection(specs, "File",
               {shownFor("source", {0}, added(0.0F, choice("fileCamera", "File Camera", {"Ignore", "Use"}))),
                shownFor("source", {0}, added(1.0F, number("timeScale", "Time Scale", -100.0F, 100.0F, 1.0F))),
                shownFor("source", {0},
                         added(0.0F, number("timeOffset", "Time Offset", -1000000.0F, 1000000.0F, 0.0F, "f"))),
                afterNode(shownFor("source", {0}, added(1.0F, choice("materials", "Materials", {"From File", "This Node"})))),
                afterNode(shownFor("source", {0}, added(0.0F, number("take", "FBX Take (0 = Active)", 0.0F, 256.0F, 0.0F))))});
    addSection(specs, "Glass (Path Tracing)", glassSpecs());
    addSection(specs, "Rock Detail",
               {afterNode(added(0.0F, number("detail", "Rock Detail", 0.0F, 4.0F, 0.0F))), afterNode(added(10.0F, number("detailSize", "Largest Forms", 0.001F, 10000.0F, 10.0F, "m")))});
    return specs;
}

std::vector<Spec> cameraSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    specs.push_back(number("focalLength", "Focal Length", 1.0F, 5000.0F, 35.0F, "mm"));
    specs.push_back(number("filmbackWidth", "Filmback Width", 1.0F, 200.0F, 36.0F, "mm"));
    specs.push_back(number("filmbackHeight", "Filmback Height", 1.0F, 200.0F, 24.0F, "mm"));
    specs.push_back(number("pixelAspect", "Pixel Aspect", 0.1F, 4.0F, 1.0F));
    specs.push_back(number("near", "Near Clip", 0.0001F, 10000.0F, 0.1F, "m"));
    specs.push_back(number("far", "Far Clip", 0.01F, 10000000.0F, 10000.0F, "m"));
    specs.push_back(choice("filmFit", "Film Fit", {"Horizontal", "Vertical", "Fill", "Overscan"}));
    return specs;
}

std::vector<Spec> lightSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    specs.push_back(color("color", "Color", {1.0F, 1.0F, 1.0F}));
    specs.push_back(number("intensity", "Intensity", 0.0F, 1000000.0F, 1.0F));
    specs.push_back(added(0.0F, choice("type", "Type", {"Directional", "Point", "Spot", "Environment / IBL", "Area"})));
    specs.push_back(shownFor("type", {2}, added(45.0F, number("cone", "Cone Angle", 1.0F, 175.0F, 45.0F, "\xC2\xB0"))));
    specs.push_back(shownFor("type", {2}, added(5.0F, number("penumbra", "Penumbra", 0.0F, 90.0F, 5.0F, "\xC2\xB0"))));
    addSection(specs, "Shadows",
               {shownFor("type", {0, 1, 2, 4}, added(0.0F, choice("shadows", "Shadows", OffOn, 1))),
                shownFor("shadows", {1}, added(2.0F, choice("shadowFilter", "Filter", {"Hard", "PCF", "PCSS"}, 2))),
                shownFor("shadows", {1}, added(1.0F, choice("shadowResolution", "Resolution", {"1024", "2048", "4096"}, 1))),
                shownFor("shadows", {1}, added(1.5F, number("shadowBias", "Shadow Bias", 0.0F, 20.0F, 1.5F))),
                shownFor("shadowFilter", {1, 2}, added(0.05F, number("shadowSoftness", "Softness", 0.0F, 10.0F, 0.05F))),
                afterNode(shownFor("type", {3}, added(0.0F, choice("environmentShadows", "Shadows", OffOn, 1))))});
    addSection(specs, "Area",
               {afterNode(shownFor("type", {4}, added(1.0F, number("width", "Width", 0.001F, 10000.0F, 1.0F, "m")))),
                afterNode(shownFor("type", {4}, added(1.0F, number("height", "Height", 0.001F, 10000.0F, 1.0F, "m"))))});
    return specs;
}

std::vector<Spec> fogSpecs() {
    std::vector<Spec> specs;
    specs.push_back(color("color", "Color", {1.0F, 1.0F, 1.0F}));
    specs.push_back(number("density", "Density at the Ground", 0.0F, 10000.0F, 1.0F, "1/km"));
    specs.push_back(number("ground", "Ground Height", -100000.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(shownFor("along", {0, 2}, number("falloff", "Height Falloff (1/e)", 0.01F, 100000.0F, 100.0F, "m")));
    specs.push_back(number("anisotropy", "Forward Scattering", -0.95F, 0.95F, 0.6F));
    specs.push_back(number("start", "Start Distance", 0.0F, 100000.0F, 0.0F, "m"));
    specs.push_back(number("opacity", "Maximum Opacity", 0.0F, 1.0F, 1.0F));
    specs.push_back(number("chunks", "Chunks (Light Shafts)", 1.0F, 64.0F, 16.0F));
    specs.push_back(choice("along", "Falloff Along", {"Vertical (Height)", "Horizontal (Distance from Camera)", "Both"}));
    specs.push_back(shownFor("along", {1, 2}, number("distance", "Horizontal Falloff Distance", 0.1F, 1000000.0F, 1000.0F, "m")));
    return specs;
}

std::vector<Spec> transformSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    addSection(specs, "Weight", {added(0.0F, number("swing", "Swing (0 = none)", 0.0F, 20.0F, 0.0F, "s")), added(0.4F, number("settle", "Settling", 0.1F, 4.0F, 0.4F))});
    return specs;
}

// Convert to 3D: the card's transform, then the projection (used only
// with a camera on the Projector port): Hold freezes the projector at
// Projection Frame (clip frames), so the picture stays fixed on the card
// while the render camera moves (camera projection, 2.5D parallax); Lock also
// keeps the card where it was then, so the picture moves along with it.
std::vector<Spec> cardSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    specs.push_back(choice("projectionHold", "Projection", ProjectionHolds));
    specs.push_back(number("projectionFrame", "Projection Frame", -1000000.0F, 1000000.0F, 0.0F, "f"));
    addSection(specs, "Surface", surfaceSpecs(2, 2, 0, 2));
    addSection(specs, "Projection", projectionSpecs());
    addSection(specs, "Surface", {added(1.0F, choice("shading", "Shading", Shadings, 1))});
    const auto subdivision = [](const char* id, const char* label) {
        return added(1.0F, number(id, label, 1.0F, static_cast<float>(SceneValues::CardMaximumSubdivision), 1.0F));
    };
    addSection(specs, "Depth Map",
               {subdivision("columns", "Columns"), subdivision("rows", "Rows"),
                added(0.0F, number("displacement", "Displacement Strength", -10000.0F, 10000.0F, 0.0F, "m")),
                added(0.0F, choice("depthMap", "Depth Map", {"Bright is near", "Distance (depth.Z)"}))});
    return specs;
}

std::vector<Spec> textSpecs() {
    std::vector<Spec> specs;
    addTransform(specs);
    addSection(specs, "Geometry",
               {number("size", "Font Size", 0.001F, 10000.0F, 1.0F, "m"), number("depth", "Extrusion Depth", 0.0F, 1000.0F, 0.2F, "m"),
                number("bevelWidth", "Bevel Width", 0.0F, 100.0F, 0.02F, "m"),
                choice("bevelProfile", "Bevel Profile", {"Linear", "Round", "Concave", "Engraved"}, 1),
                number("bevelSubdivisions", "Bevel Subdivisions", 1.0F, 32.0F, 4.0F)});
    addSection(specs, "Typography",
               {choice("bold", "Bold", OffOn), choice("italic", "Italic", OffOn), choice("alignment", "Alignment", {"Left", "Center", "Right"}, 1),
                number("tracking", "Character Spacing", -0.5F, 4.0F, 0.0F, "em"), number("wordSpacing", "Word Spacing", -1.0F, 10.0F, 0.0F, "em"),
                number("lineSpacing", "Line Spacing", 0.1F, 5.0F, 1.0F)});
    addSection(specs, "Front Face",
               {color("color", "Base Color", {0.8F, 0.8F, 0.8F}), color("emission", "Emission", {0.0F, 0.0F, 0.0F}, 100.0F),
                choice("shading", "Shading", Shadings)});
    addSection(specs, "Front Face", surfaceSpecs(0, 0, 1, 0));
    addSection(specs, "Projection", projectionSpecs());
    addSection(specs, "Projection",
               {choice("projectionHold", "Projection", ProjectionHolds),
                shownFor("projectionHold", {1, 2}, number("projectionFrame", "Projection Frame", -1000000.0F, 1000000.0F, 0.0F, "f"))});
    addSection(specs, "Bevel Material",
               {choice("bevelOwn", "Bevel Material", {"As Front", "Own"}), shownFor("bevelOwn", {1}, color("bevelColor", "Base Color", {0.8F, 0.8F, 0.8F})),
                shownFor("bevelOwn", {1}, color("bevelEmission", "Emission", {0.0F, 0.0F, 0.0F}, 100.0F)),
                shownFor("bevelOwn", {1}, number("bevelMetallic", "Metallic", 0.0F, 1.0F, 1.0F)),
                shownFor("bevelOwn", {1}, number("bevelRoughness", "Roughness", 0.0F, 1.0F, 0.2F))});
    addSection(specs, "Side Material",
               {choice("sidesOwn", "Side Material", {"As Front", "Own"}), shownFor("sidesOwn", {1}, color("sidesColor", "Base Color", {0.4F, 0.4F, 0.4F})),
                shownFor("sidesOwn", {1}, color("sidesEmission", "Emission", {0.0F, 0.0F, 0.0F}, 100.0F)),
                shownFor("sidesOwn", {1}, number("sidesMetallic", "Metallic", 0.0F, 1.0F, 0.0F)),
                shownFor("sidesOwn", {1}, number("sidesRoughness", "Roughness", 0.0F, 1.0F, 0.5F))});
    addSection(specs, "Characters",
               {choice("letterMode", "Spread", {"All alike", "Stagger", "Wave", "Random"}),
                number("letterMoveX", "Position X", -10000.0F, 10000.0F, 0.0F, "m"), number("letterMoveY", "Position Y", -10000.0F, 10000.0F, 0.0F, "m"),
                number("letterMoveZ", "Position Z", -10000.0F, 10000.0F, 0.0F, "m"),
                number("letterTurnX", "Rotation X", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"),
                number("letterTurnY", "Rotation Y", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"),
                number("letterTurnZ", "Rotation Z", -36000.0F, 36000.0F, 0.0F, "\xC2\xB0"),
                number("letterScale", "Scale", 0.0F, 100.0F, 1.0F),
                shownFor("letterMode", {1, 2, 3}, number("letterPhase", "Progress", -100000.0F, 100000.0F, 0.0F)),
                shownFor("letterMode", {1, 2}, number("letterSpread", "Letters at Once", 0.1F, 1000.0F, 5.0F)),
                shownFor("letterMode", {3}, number("letterSeed", "Seed", 0.0F, 100000.0F, 0.0F))});
    addSection(specs, "Glass (Path Tracing)", glassSpecs());
    return specs;
}

std::vector<Spec> mergeSpecs() {
    std::vector<Spec> specs;
    specs.push_back(choice("camera", "Camera", {"Main input", "Second input", "By name"}));
    addTransform(specs);
    return specs;
}

// "Light 7" and "light7On" for a slot; specs hold plain C strings, so they stay.
const char* slotName(const char* before, int slot, const char* after) {
    static std::deque<std::string> names; // addresses stay; filled once, by sceneParameters()
    return names.emplace_back(before + std::to_string(slot + 1) + after).c_str();
}
Spec ofSlot(int slot, Spec spec) {
    spec.slot = slot;
    return spec;
}

std::vector<Spec> meshManagerSpecs() {
    std::vector<Spec> specs;
    specs.push_back(choice("shading", "Shading Override", {"As mesh", "PBR (GGX)", "Unlit", "Shadow Catcher"}));
    for (int slot = 0; slot < SceneValues::ManagerSlots; ++slot) {
        specs.push_back(ofSlot(slot, choice(slotName("mesh", slot, "Visible"), slotName("Mesh ", slot, ""), {"Hidden", "Visible"}, 1)));
    }
    return specs;
}

std::vector<Spec> lightManagerSpecs() {
    std::vector<Spec> specs;
    specs.push_back(color("tint", "Tint", {1.0F, 1.0F, 1.0F}));
    specs.push_back(number("intensity", "Master Intensity", 0.0F, 100.0F, 1.0F));
    for (int slot = 0; slot < SceneValues::ManagerSlots; ++slot) {
        specs.push_back(ofSlot(slot, choice(slotName("light", slot, "On"), slotName("Light ", slot, ""), {"Off", "On"}, 1)));
    }
    return specs;
}

// Every slot starts on and covers the whole clip, so one docked camera
// films at once; later slots win nothing until earlier ranges are narrowed
// (the first matching slot films, see activeCameraSlot).
std::vector<Spec> cameraManagerSpecs() {
    std::vector<const char*> profiles;
    for (const CameraProfile& profile : cameraProfiles()) {
        profiles.push_back(profile.name);
    }
    std::vector<Spec> specs;
    for (int slot = 0; slot < SceneValues::ManagerSlots; ++slot) {
        const auto id = [slot](const char* what) { return slotName("camera", slot, what); };
        const auto label = [slot](const char* what) { return slotName("Camera ", slot, what); };
        specs.push_back(ofSlot(slot, choice(id("On"), label(""), {"Off", "On"}, 1)));
        specs.push_back(ofSlot(slot, number(id("Start"), label(" Start"), -1000000.0F, 1000000.0F, 0.0F, "f")));
        specs.push_back(ofSlot(slot, number(id("End"), label(" End"), -1000000.0F, 1000000.0F, 1000000.0F, "f")));
        specs.push_back(ofSlot(slot, choice(id("Profile"), label(" Profile"), profiles)));
    }
    return specs;
}

} // namespace

const std::vector<SceneParameterSpec>& sceneParameters(SceneOp op) {
    static const std::vector<Spec> specs[SceneOpCount] = {
        meshSpecs(),      cameraSpecs(),        lightSpecs(),        transformSpecs(),  mergeSpecs(),
        cardSpecs(),      meshManagerSpecs(),   lightManagerSpecs(), cameraManagerSpecs(),
        textSpecs(),      {},                   fogSpecs()};
    const int index = static_cast<int>(op);
    return specs[index >= 0 && index < SceneOpCount ? index : static_cast<int>(SceneOp::Transform)];
}

const std::vector<SceneParameterSpec>& renderParameters() {
    static const std::vector<Spec> specs = [] {
        std::vector<Spec> result;
        result.push_back(choice("precision", "Precision",
                                {"Settings default", "Half float (16 bit)", "Float (32 bit)"}));
        result.push_back(number("resolutionScale", "Resolution Scale", 0.1F, 4.0F, 1.0F));
        result.push_back(color("background", "Background", {0.0F, 0.0F, 0.0F}, 100.0F));
        result.push_back(number("backgroundAlpha", "Background Alpha", 0.0F, 1.0F, 0.0F));
        result.push_back(number("ambient", "Ambient", 0.0F, 100.0F, 0.1F));
        result.push_back(choice("headlight", "Headlight", {"Off", "On"}, 1));
        result.push_back(added(0.0F, choice("depthOutput", "Depth Output", {"Distance (Z)", "1/Z"})));
        result.push_back(added(8.0F, number("motionSamples", "Motion Blur Samples", 1.0F, 64.0F, 8.0F)));
        result.push_back(added(0.0F, choice("motionBlur", "Motion Blur", {"Off", "Samples", "Velocity"})));
        result.push_back(added(180.0F, number("shutterAngle", "Shutter Angle", 0.0F, 720.0F, 180.0F)));
        result.push_back(added(-90.0F, number("shutterPhase", "Shutter Phase", -360.0F, 360.0F, -90.0F)));
        result.push_back(added(0.0F, choice("reflections", "Reflections", {"Environment", "Screen Space"})));
        result.push_back(added(0.0F, choice("deepCoverage", "Deep Edge Coverage", {"Pixel Center", "4x", "8x"}, 1)));
        result.push_back(added(0.0F, choice("engine", "Renderer", {"Rasterizer", "Path Tracing"})));
        result.push_back(shownFor("engine", {1}, added(128.0F, number("pathSamples", "Samples per Pixel", 1.0F, 16384.0F, 128.0F))));
        result.push_back(shownFor("engine", {1}, added(6.0F, number("pathBounces", "Bounces", 0.0F, 32.0F, 6.0F))));
        result.push_back(shownFor("engine", {1}, added(1.0F, choice("pathDenoise", "Denoise", OffOn, 1))));
        result.push_back(shownFor("engine", {1}, added(10.0F, number("pathClamp", "Clamp Indirect (0 = Off)", 0.0F, 1000.0F, 10.0F))));
        result.push_back(shownFor("engine", {0}, added(0.0F, choice("holdout", "Holdout (Particles Only)", OffOn))));
        result.push_back(shownFor("engine", {1}, added(1.0F, choice("pathParticles", "Particles", OffOn, 1))));
        return result;
    }();
    return specs;
}

std::vector<float> defaultValues(const std::vector<SceneParameterSpec>& specs) {
    std::vector<float> values;
    for (const Spec& spec : specs) {
        if (spec.kind == Spec::Kind::Color) {
            values.insert(values.end(), spec.defaultColor.begin(), spec.defaultColor.end());
        } else {
            values.push_back(spec.defaultValue);
        }
    }
    return values;
}
