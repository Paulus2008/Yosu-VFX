#include "EffectLibrary.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Graph/SceneManagers.h"
#include "backend/Scene3D/Model/SceneSurface.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"

#include <QCoreApplication>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// The 3D value layouts are defined once in Scene3D/Graph/SceneParameters
// (plain C++); here they become catalog parameters.
std::vector<EffectParameter> parametersOf(const std::vector<SceneParameterSpec>& specs) {
    std::vector<EffectParameter> parameters;
    parameters.reserve(specs.size());
    for (const SceneParameterSpec& spec : specs) {
        const bool isSwitch = spec.kind == SceneParameterSpec::Kind::Choice && spec.choices.size() == 2 &&
                              qstrcmp(spec.choices[0], "Off") == 0 && qstrcmp(spec.choices[1], "On") == 0;
        switch (spec.kind) {
        case SceneParameterSpec::Kind::Number:
            parameters.push_back(number(QString::fromLatin1(spec.id), tr(spec.label), spec.minimum, spec.maximum,
                                        spec.defaultValue, QString::fromUtf8(spec.unit)));
            break;
        case SceneParameterSpec::Kind::Choice: {
            QStringList choices;
            for (const char* entry : spec.choices) {
                choices << tr(entry);
            }
            parameters.push_back(choice(QString::fromLatin1(spec.id), tr(spec.label), choices,
                                        static_cast<int>(spec.defaultValue)));
            break;
        }
        case SceneParameterSpec::Kind::Color:
            parameters.push_back(color(QString::fromLatin1(spec.id), tr(spec.label), spec.defaultColor, spec.maximum));
            break;
        }
        EffectParameter& parameter = parameters.back();
        parameter.missingValue = spec.missingValue;
        parameter.visibleIf = QString::fromLatin1(spec.visibleIf);
        parameter.visibleFor = spec.visibleFor;
        parameter.section = *spec.section ? tr(spec.section) : QString();
        parameter.toggle = isSwitch;
        parameter.slot = spec.slot;
    }
    return parameters;
}

bool dataOnly(const std::vector<float>&, const EffectContext&, EffectChain*) {
    return true; // a scene is no picture: no passes
}

EffectPort scenePort(int index, const char* label, bool required, std::optional<SceneOp> accepts = std::nullopt) {
    EffectPort port{index, tr(label), EffectStream::Scene, required};
    port.accepts = accepts;
    return port;
}

// The library subcategories of 3D (EffectDefinition::group).
QString meshGroup() { return tr("Mesh"); }
QString lightGroup() { return tr("Light"); }
QString cameraGroup() { return tr("Camera"); }
QString generalGroup() { return tr("General"); }

std::unique_ptr<DefinedEffect> sceneNode(const char* id, const char* name, SceneOp op, QString group,
                                         std::vector<EffectPort> ports,
                                         std::vector<EffectParameter> extra = {}, bool timeDependent = false) {
    std::vector<SceneParameterSpec> before = sceneParameters(op);
    const auto late = std::stable_partition(before.begin(), before.end(), [](const SceneParameterSpec& spec) { return !spec.afterNode; });
    const std::vector<EffectParameter> after = parametersOf({late, before.end()});
    before.erase(late, before.end());
    std::vector<EffectParameter> parameters = parametersOf(before);
    parameters.insert(parameters.end(), extra.begin(), extra.end());
    parameters.insert(parameters.end(), after.begin(), after.end());
    auto node = std::make_unique<DefinedEffect>(QString::fromLatin1(id), tr(name), EffectCategory::Scene3D,
                                                std::move(parameters), dataOnly, timeDependent);
    node->setPorts(std::move(ports), EffectStream::Scene);
    node->setSceneOp(op);
    node->setGroup(std::move(group));
    return node;
}

// A manager: a list of optional slots, each taking one generator of its kind (Mesh 3D,
// Light 3D, Camera 3D) directly.
std::unique_ptr<DefinedEffect> managerNode(const char* id, const char* name, SceneOp op, QString group,
                                           const char* slotLabel) {
    // The Camera Manager switches cameras by frame: its result depends on
    // the frame even without keys.
    std::unique_ptr<DefinedEffect> node = sceneNode(id, name, op, std::move(group), {}, {}, op == SceneOp::CameraManager);
    node->setInputList({SceneValues::ManagerSlots, scenePort(0, slotLabel, false, managedOp(op))});
    return node;
}

// What the two trackers share: following features and solving a camera from
// them, two blocks with a cache key each (CameraTrackerParameters.h).
struct TrackingDefaults {
    int maskMode = 0;
    float featureCount = 400.0F;
    float minimumDistance = 12.0F;
    float minimumTracks = 24.0F;
};
std::vector<EffectParameter> trackingParameters(const TrackingDefaults& defaults) {
    QStringList profiles;
    for (const CameraProfile& profile : cameraProfiles()) {
        profiles << (profiles.isEmpty() ? tr("Values below") : tr(profile.name));
    }
    const QString px = QStringLiteral("px");
    const QString mm = QStringLiteral("mm");
    const QString distortion = QStringLiteral("distortion");
    return {
        // Phase 1: features.
        choice(QStringLiteral("maskMode"), tr("Analysis Mask"),
               {tr("Exclude (moving objects)"), tr("Track only inside")}, defaults.maskMode),
        choice(QStringLiteral("analysisSize"), tr("Analysis Size"),
               {tr("270p"), tr("540p"), tr("1080p"), tr("Full size")}, 1),
        number(QStringLiteral("featureCount"), tr("Features"), 16.0F, 4000.0F, defaults.featureCount),
        number(QStringLiteral("minimumDistance"), tr("Feature Distance"), 2.0F, 128.0F, defaults.minimumDistance, px),
        number(QStringLiteral("windowRadius"), tr("Window Radius"), 2.0F, 15.0F, 7.0F, px),
        number(QStringLiteral("pyramidLevels"), tr("Pyramid Levels"), 1.0F, 6.0F, 4.0F),
        number(QStringLiteral("roundTrip"), tr("Forward-Backward Limit"), 0.05F, 10.0F, 0.5F, px),
        number(QStringLiteral("cutSensitivity"), tr("Cut Sensitivity"), 0.0F, 1.0F, 0.5F),
        number(QStringLiteral("minimumTracks"), tr("Minimum Tracks"), 8.0F, 1000.0F, defaults.minimumTracks),
        // Phase 2 / 3: lens and solve.
        choice(QStringLiteral("profile"), tr("Camera Profile"), profiles),
        number(QStringLiteral("focalLength"), tr("Focal Length"), 1.0F, 2000.0F, 35.0F, mm),
        number(QStringLiteral("filmbackWidth"), tr("Filmback Width"), 0.5F, 100.0F, 36.0F, mm),
        number(QStringLiteral("filmbackHeight"), tr("Filmback Height"), 0.5F, 100.0F, 24.0F, mm),
        number(QStringLiteral("pixelAspect"), tr("Pixel Aspect"), 0.1F, 4.0F, 1.0F),
        choice(QStringLiteral("focalMode"), tr("Focal Length Mode"), {tr("Fixed"), tr("Solve (start value)")}),
        choice(distortion, tr("Lens Distortion"),
               {tr("Off"), tr("Fixed (values below)"), tr("Solve k1"), tr("Solve k1, k2"), tr("Solve k1, k2, p1, p2")}),
        visibleIf(number(QStringLiteral("k1"), tr("k1 (radial)"), -1.0F, 1.0F, 0.0F), distortion, {1, 2, 3, 4}),
        visibleIf(number(QStringLiteral("k2"), tr("k2 (radial)"), -1.0F, 1.0F, 0.0F), distortion, {1, 2, 3, 4}),
        visibleIf(number(QStringLiteral("p1"), tr("p1 (tangential)"), -0.2F, 0.2F, 0.0F), distortion, {1, 2, 3, 4}),
        visibleIf(number(QStringLiteral("p2"), tr("p2 (tangential)"), -0.2F, 0.2F, 0.0F), distortion, {1, 2, 3, 4}),
        number(QStringLiteral("outlierThreshold"), tr("Outlier Threshold"), 0.25F, 50.0F, 2.0F, px),
        number(QStringLiteral("keyframeSpacing"), tr("Keyframe Spacing"), 0.25F, 50.0F, 3.0F, QStringLiteral("%"))};
}

// The number of a tracked point (-1 = none).
EffectParameter pointNumber(const char* id, const char* label) {
    return number(QString::fromLatin1(id), tr(label), -1.0F, 1.0e7F, -1.0F);
}

// The trackers render nothing: they analyse the footage at their Source
// (TrackSource; open = Media In) on the Effects page, in the background, and
// put out what they solved as a CameraTrack stream (CameraTrackData).
//
// Camera Tracker (3D): the camera, for the Track input of a Camera 3D.
std::unique_ptr<DefinedEffect> cameraTrackerNode(QString group) {
    const QString ground = QStringLiteral("ground");
    std::vector<EffectParameter> parameters = trackingParameters({});
    const std::vector<EffectParameter> alignment{
        choice(ground, tr("Ground"), {tr("Off"), tr("Auto (dominant plane)"), tr("Through points A, B, C")}, 1),
        visibleIf(pointNumber("groundA", "Ground Point A"), ground, {2}),
        visibleIf(pointNumber("groundB", "Ground Point B"), ground, {2}),
        visibleIf(pointNumber("groundC", "Ground Point C"), ground, {2}),
        pointNumber("originPoint", "Origin Point"),
        pointNumber("axisPoint", "X Axis Point"),
        pointNumber("scalePointA", "Scale Point A"),
        pointNumber("scalePointB", "Scale Point B"),
        number(QStringLiteral("scaleDistance"), tr("Scale Distance"), 0.0001F, 100000.0F, 1.0F, tr("m")),
        number(QStringLiteral("cameraHeight"), tr("Camera Height"), 0.001F, 10000.0F, 1.7F, tr("m"))};
    parameters.insert(parameters.end(), alignment.begin(), alignment.end());
    auto node = std::make_unique<DefinedEffect>(QStringLiteral("scene3d.cameraTracker"), tr("Camera Tracker (3D)"),
                                                EffectCategory::Scene3D, std::move(parameters), dataOnly, true);
    node->setPorts({{EffectPorts::Main, tr("Source"), EffectStream::Image, false},
                    {EffectPorts::Mask, tr("Analysis Mask"), EffectStream::Mask, false}},
                   EffectStream::CameraTrack);
    node->setGroup(std::move(group));
    return node;
}

// Object Tracker (3D): a rigid object inside the mask, for the 3D Track inputs
// of meshes, texts, lights and cards. Its Camera is the one the shot was filmed
// with (its lens and its place); open = the lens below, filmed by the camera a
// scene without one has.
std::unique_ptr<DefinedEffect> objectTrackerNode(QString group) {
    std::vector<EffectParameter> parameters = trackingParameters({1, 200.0F, 6.0F, 12.0F});
    const std::vector<EffectParameter> alignment{
        pointNumber("originPoint", "Origin Point"),
        pointNumber("axisPoint", "X Axis Point"),
        pointNumber("scalePointA", "Scale Point A"),
        pointNumber("scalePointB", "Scale Point B"),
        number(QStringLiteral("scaleDistance"), tr("Scale Distance"), 0.0001F, 100000.0F, 1.0F, tr("m")),
        number(QStringLiteral("objectDistance"), tr("Object Distance"), 0.001F, 100000.0F, 5.0F, tr("m"))};
    parameters.insert(parameters.end(), alignment.begin(), alignment.end());
    auto node = std::make_unique<DefinedEffect>(QStringLiteral("scene3d.objectTracker"), tr("Object Tracker (3D)"),
                                                EffectCategory::Scene3D, std::move(parameters), dataOnly, true);
    node->setPorts({{EffectPorts::Main, tr("Source"), EffectStream::Image, false},
                    {EffectPorts::Mask, tr("Object Mask"), EffectStream::Mask, false},
                    scenePort(EffectPorts::Second, "Camera", false, SceneOp::Camera)},
                   EffectStream::CameraTrack);
    node->setGroup(std::move(group));
    return node;
}

// The 3D Track input of a generator and what it does (TrackLinkValues; the last
// parameters of the node but for SceneParameterSpec::afterNode).
EffectPort trackPort(int index) { return {index, tr("3D Track"), EffectStream::CameraTrack, false}; }
std::vector<EffectParameter> withTrackLink(std::vector<EffectParameter> parameters) {
    for (EffectParameter& parameter : inSection(
             tr("3D Track"),
             {addedLater(choice(QStringLiteral("trackLink"), tr("Track Mode"), {tr("Match Move"), tr("Stabilize")}), 0.0F),
              addedLater(number(QStringLiteral("trackOffsetX"), tr("Track Offset X"), -10000.0F, 10000.0F, 0.0F, tr("m")), 0.0F),
              addedLater(number(QStringLiteral("trackOffsetY"), tr("Track Offset Y"), -10000.0F, 10000.0F, 0.0F, tr("m")), 0.0F),
              addedLater(number(QStringLiteral("trackOffsetZ"), tr("Track Offset Z"), -10000.0F, 10000.0F, 0.0F, tr("m")), 0.0F)})) {
        parameters.push_back(std::move(parameter));
    }
    return parameters;
}

EffectPort dock(int index, const char* label, SceneOp manager) {
    EffectPort port = scenePort(index, label, false, manager);
    port.docked = true;
    return port;
}

} // namespace

void addScene3DEffects(EffectCatalog& catalog) {
    // 3D nodes carry a Scene stream (EffectStream::Scene): Mesh, Camera and
    // Light make one-node scenes, Transform moves a whole scene, Merge joins
    // two. Nothing renders until a Render 3D node turns the scene into a
    // picture of the 2D chain; the 2D kernels never see 3D data.
    //
    // The library lists them in four subcategories (group()): Mesh, Light,
    // Camera and General. Each of the first three holds its generator and
    // its manager, the optional extension docked below Render 3D.

    // --- 3D > Mesh -----------------------------------------------------
    catalog.add(managerNode("scene3d.meshManager", "Mesh Manager", SceneOp::MeshManager, meshGroup(), "Mesh %1"));
    // Its pictures come from a branch of the graph or, where the port is open,
    // from a file; the lines of the node's text are its files
    // (GraphCompiler::bindPictures).
    const QString pictures = tr("Pictures (*.exr *.png *.tif *.tiff *.jpg *.jpeg *.tga *.hdr);;All files (*)");
    const QString textures = tr("Textures");
    const auto texture = [&](const char* id, const char* label, int line) {
        EffectParameter parameter = file(QString::fromLatin1(id), tr(label), pictures, line);
        parameter.section = textures;
        return parameter;
    };
    catalog.add(sceneNode("scene3d.mesh", "Mesh 3D", SceneOp::Mesh, meshGroup(),
                          {trackPort(EffectPorts::Main),
                           {EffectPorts::Second, tr("Base Color"), EffectStream::Image, false},
                           {EffectPorts::Mask, tr("Metallic"), EffectStream::Image, false},
                           {EffectPorts::Motion, tr("Roughness"), EffectStream::Image, false},
                           {EffectPorts::NormalMap, tr("Normal Map"), EffectStream::Image, false},
                           {EffectPorts::EmissionMap, tr("Emissive"), EffectStream::Image, false},
                           scenePort(EffectPorts::MeshProjector, "Projector", false)},
                          withTrackLink({visibleIf(file(QStringLiteral("file"), tr("File (OBJ, USD, FBX)"),
                                          tr("3D scenes (*.obj *.usd *.usda *.usdc *.usdz *.fbx);;All files (*)"), 0),
                                     QStringLiteral("source"), {0}),
                           texture("baseColorFile", "Base Color File", 1), texture("metallicFile", "Metallic File", 2),
                           texture("roughnessFile", "Roughness File", 3), texture("normalFile", "Normal Map File", 4),
                           texture("emissionFile", "Emissive File", 5)})));
    // Text 3D: extruded letters. Its front, bevel and sides take a picture each;
    // the normal map lies on all, the emissive picture on what has no material
    // of its own.
    std::vector<EffectParameter> typing = inSection(tr("Typography"), {words(tr("Text"), tr("Title")), font(tr("Font"))});
    catalog.add(sceneNode("scene3d.text", "Text 3D", SceneOp::Text, meshGroup(),
                          {trackPort(EffectPorts::Main),
                           {EffectPorts::Second, tr("Front Color"), EffectStream::Image, false},
                           {EffectPorts::Mask, tr("Bevel Color"), EffectStream::Image, false},
                           {EffectPorts::Motion, tr("Side Color"), EffectStream::Image, false},
                           {EffectPorts::NormalMap, tr("Normal Map"), EffectStream::Image, false},
                           {EffectPorts::EmissionMap, tr("Emissive"), EffectStream::Image, false},
                           scenePort(EffectPorts::MeshProjector, "Projector", false)},
                          withTrackLink(std::move(typing))));
    // --- 3D > Light ----------------------------------------------------
    catalog.add(
        managerNode("scene3d.lightManager", "Light Manager", SceneOp::LightManager, lightGroup(), "Light %1"));
    // An environment light wears a lat-long picture (HDR).
    catalog.add(sceneNode("scene3d.light", "Light 3D", SceneOp::Light, lightGroup(),
                          {{EffectPorts::Main, tr("Environment"), EffectStream::Image, false},
                           trackPort(EffectPorts::Motion)},
                          withTrackLink({visibleIf(file(QStringLiteral("environmentFile"), tr("Environment File"), pictures, 0),
                                                   QStringLiteral("type"), {static_cast<int>(LightKind::Environment)})})));
    // The air of the scene, merged into it like a light. Its curves are Math nodes in place of
    // exponential functions: up, x = 1 on the ground and 0 at the top; out, x = 0 at the camera
    // and 1 at the Horizontal Falloff Distance.
    catalog.add(sceneNode("scene3d.fog", "Height Fog 3D", SceneOp::Fog, lightGroup(),
                          {{EffectPorts::FogUp, tr("Vertical Falloff"), EffectStream::Curve, false},
                           {EffectPorts::FogOut, tr("Horizontal Falloff"), EffectStream::Curve, false}}));
    // --- 3D > Camera ---------------------------------------------------
    catalog.add(managerNode("scene3d.cameraManager", "Camera Manager", SceneOp::CameraManager, cameraGroup(),
                            "Camera %1"));
    // Camera 3D: its optional Track input takes a Camera Tracker (3D)
    // (CameraTrack stream, port slot Motion); Track Mode says how. Without a
    // tracker nothing changes (the mode never reaches the recipe).
    catalog.add(sceneNode("scene3d.camera", "Camera 3D", SceneOp::Camera, cameraGroup(),
                          {{EffectPorts::Motion, tr("Track"), EffectStream::CameraTrack, false}},
                          {choice(QStringLiteral("trackMode"), tr("Track Mode"),
                                  {tr("Follow track"), tr("Track + Offset"), tr("Baked keyframes")}),
                           // Lens distortion Render 3D applies to its picture
                           // (CameraLensValues): the tracker's solved lens, the
                           // values below, or none.
                           choice(QStringLiteral("lensDistortion"), tr("Lens Distortion"),
                                  {tr("From track"), tr("Manual"), tr("Off")}),
                           number(QStringLiteral("lensK1"), tr("Distortion K1"), -1.0F, 1.0F, 0.0F),
                           number(QStringLiteral("lensK2"), tr("Distortion K2"), -1.0F, 1.0F, 0.0F),
                           number(QStringLiteral("lensP1"), tr("Distortion P1"), -0.1F, 0.1F, 0.0F),
                           number(QStringLiteral("lensP2"), tr("Distortion P2"), -0.1F, 0.1F, 0.0F)}));
    catalog.add(cameraTrackerNode(cameraGroup()));
    catalog.add(objectTrackerNode(cameraGroup()));

    // --- 3D > General --------------------------------------------------
    // Render 3D: the bridge into the 2D chain. A generator in 2D terms (no
    // picture input): its Scene port takes the 3D subgraph, which
    // GraphCompiler::compileSceneRender turns into a SceneRecipe and a
    // MediaSource slot whose picture the host renders on the GPU in the working
    // space. The render size is the timeline format times Resolution Scale,
    // fitted into the clip picture.
    auto render = std::make_unique<DefinedEffect>(QStringLiteral("scene3d.render"), tr("Render 3D"),
                                                  EffectCategory::Scene3D, parametersOf(renderParameters()), dataOnly);
    // Scene (required, unless a Mesh Manager is docked) and Background
    // (optional: the picture the render goes over, see
    // GraphCompiler::compileSceneRender) on the left; the three manager
    // docks on the bottom edge. All docks are optional: Render 3D + Mesh +
    // Media In on Background is a picture at once.
    EffectPort scene = scenePort(EffectPorts::Main, "Scene", true);
    scene.alternative = EffectPorts::MeshDock;
    render->setPorts({scene,
                      {EffectPorts::Second, tr("Background"), EffectStream::Image, false},
                      dock(EffectPorts::MeshDock, "Mesh Manager", SceneOp::MeshManager),
                      dock(EffectPorts::LightDock, "Light Manager", SceneOp::LightManager),
                      dock(EffectPorts::CameraDock, "Camera Manager", SceneOp::CameraManager)},
                     EffectStream::Image);
    render->setGroup(generalGroup());
    catalog.add(std::move(render));

    catalog.add(sceneNode("scene3d.merge", "Merge 3D", SceneOp::Merge, generalGroup(),
                          {scenePort(EffectPorts::Main, "Scene", true),
                           scenePort(EffectPorts::Second, "Second Scene", false)},
                          {text(QStringLiteral("cameraName"), tr("Camera Name"), QString())}));
    catalog.add(sceneNode("scene3d.transform", "Transform 3D", SceneOp::Transform, generalGroup(),
                          {scenePort(EffectPorts::Main, "Scene", true)}));

    // Convert to 3D: a 2D picture (Media In, a media node or any 2D branch) as a
    // card in space, 1 m high with the picture's aspect, moved by its transform.
    // It is a Scene like the others. Projector: a camera (any 3D subgraph; its
    // active camera) that projects the picture onto the card. Depth Map: moves
    // the points of the subdivided card along its normal.
    catalog.add(sceneNode("scene3d.card", "Convert to 3D", SceneOp::Card, generalGroup(),
                          {{EffectPorts::Main, tr("Image"), EffectStream::Image, true},
                           scenePort(EffectPorts::Second, "Projector", false),
                           {EffectPorts::Mask, tr("Depth Map"), EffectStream::Image, false},
                           trackPort(EffectPorts::Motion)},
                          withTrackLink({file(QStringLiteral("depthFile"), tr("Depth Map File"), pictures, 0)})));
}

} // namespace EffectLibrary
