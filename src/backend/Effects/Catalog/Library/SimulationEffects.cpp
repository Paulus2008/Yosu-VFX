#include "EffectLibrary.h"

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Simulation/SimulationParameters.h"

#include <QObject>

#include <array>

// The Simulation Subnet and the nodes inside it. None of them builds passes: the graph
// compiler turns what a container holds into a SimulationRecipe
// (Stack/SimulationGraph.h), the GPU solves and draws it (RenderCore/Simulation).
// The order of the parameters is that of Simulation/SimulationParameters.h.

namespace EffectLibrary {
namespace {

using Parameters = std::vector<EffectParameter>;

QString tr(const char* text) { return QObject::tr(text); }

void add(EffectCatalog& catalog, const char* id, const char* name, SimulationOp op, Parameters parameters, std::vector<EffectPort> ports,
         EffectStream output, const char* group, const QString& note = {}) {
    auto node = std::make_unique<DefinedEffect>(
        QString::fromLatin1(id), tr(name), EffectCategory::Simulation, std::move(parameters),
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; }, true);
    node->setPorts(std::move(ports), output);
    node->setSimulationOp(op);
    node->setGroup(tr(group));
    node->setNote(note);
    catalog.add(std::move(node));
}

Parameters operator+(Parameters a, Parameters b) {
    a.insert(a.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end()));
    return a;
}
Parameters vector(const char* id, const char* label, float range, std::array<float, 3> value, const char* unit, float slider = 10.0F) {
    Parameters parameters;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const QChar name(static_cast<char16_t>(u'X' + axis));
        parameters.push_back(stepped(number(QString::fromLatin1(id) + name, tr(label) + QLatin1Char(' ') + name, -range, range, value[axis],
                                            QString::fromUtf8(unit)),
                                     slider / 100.0F, -slider, slider));
    }
    return parameters;
}
Parameters size(const char* label, std::array<float, 3> value) {
    Parameters parameters = vector("size", label, 10000.0F, value, "m");
    for (EffectParameter& parameter : parameters) {
        parameter.minimum = 0.001F;
        parameter.sliderMinimum = 0.001F;
    }
    return parameters;
}
Parameters onlyFor(Parameters parameters, const char* choiceId, const std::vector<int>& choices) {
    for (EffectParameter& parameter : parameters) {
        parameter = visibleIf(std::move(parameter), QString::fromLatin1(choiceId), choices);
    }
    return parameters;
}
EffectParameter value(const char* id, const char* label, float minimum, float maximum, float initial, const char* unit, float slider) {
    return stepped(number(QString::fromLatin1(id), tr(label), minimum, maximum, initial, QString::fromUtf8(unit)), slider / 100.0F,
                   std::max(minimum, -slider), slider);
}
EffectParameter share(const char* id, const char* label, float initial) { return number(QString::fromLatin1(id), tr(label), 0.0F, 1.0F, initial); }
EffectParameter count(const char* id, const char* label, float minimum, float maximum, float initial) {
    EffectParameter parameter = stepped(number(QString::fromLatin1(id), tr(label), minimum, maximum, initial), 1.0F);
    parameter.decimals = 0;
    return parameter;
}
Parameters fixed(Parameters parameters) { // the shape of the simulation: no keys
    for (EffectParameter& parameter : parameters) {
        parameter.keyed = false;
    }
    return parameters;
}
// TrackLinkValues.
Parameters trackLink() {
    return inSection(tr("3D Track"), Parameters{choice(QStringLiteral("trackLink"), tr("Track Mode"), {tr("Match Move"), tr("Stabilize")})} +
                                         vector("trackOffset", "Track Offset", 10000.0F, {0.0F, 0.0F, 0.0F}, "m"));
}

EffectPort particlesIn(int index, const char* label, bool required = true) { return {index, tr(label), EffectStream::Particles, required}; }
EffectPort volumeIn(int index, const char* label, bool required = true) { return {index, tr(label), EffectStream::Volume, required}; }
EffectPort rigidIn(int index, const char* label, bool required = true) { return {index, tr(label), EffectStream::Rigid, required}; }
EffectPort liquidIn(int index, const char* label, bool required = true) { return {index, tr(label), EffectStream::Liquid, required}; }
EffectPort deformableIn(int index, const char* label, bool required = true) { return {index, tr(label), EffectStream::Deformable, required}; }
EffectPort fieldIn(int index, const char* label = "Field") { return {index, tr(label), EffectStream::Field, false}; }
EffectPort sceneIn(int index, const char* label, std::optional<SceneOp> accepts = std::nullopt) {
    EffectPort port{index, tr(label), EffectStream::Scene, false};
    port.accepts = accepts;
    return port;
}
// ParticleLook: the look of an emitter or a spawn.
constexpr std::array<Vec3, 2> Embers{{{1.0F, 0.8F, 0.5F}, {0.9F, 0.25F, 0.08F}}}; // at birth, at death
constexpr std::array<Vec3, 2> Grit{{{0.62F, 0.47F, 0.3F}, {0.62F, 0.47F, 0.3F}}};
constexpr std::array<Vec3, 2> Froth{{{0.95F, 0.97F, 1.0F}, {0.95F, 0.97F, 1.0F}}};
Parameters particleLook(float sizeBirth, float sizeDeath, const std::array<Vec3, 2>& colors = Embers, ParticleLookKind kind = ParticleLookKind::Soft) {
    return inSection(tr("Look"), Parameters{choice(QStringLiteral("look"), tr("Render As"), {tr("Solid Spheres"), tr("Soft Discs"), tr("Glow (additive)")}, static_cast<int>(kind)),
                                            value("sizeBirth", "Size at Birth", 0.0F, 1000.0F, sizeBirth, "m", 0.5F),
                                            value("sizeDeath", "Size at Death", 0.0F, 1000.0F, sizeDeath, "m", 0.5F), share("sizeVariation", "Size Variation", 0.3F),
                                            color(QStringLiteral("colorBirth"), tr("Color at Birth"), {colors[0].x, colors[0].y, colors[0].z}, 8.0F),
                                            color(QStringLiteral("colorDeath"), tr("Color at Death"), {colors[1].x, colors[1].y, colors[1].z}, 8.0F), share("opacity", "Opacity", 0.8F),
                                            share("fadeIn", "Fade In", 0.05F), share("fadeOut", "Fade Out", 0.4F),
                                            value("emission", "Emission", 0.0F, 1000.0F, 0.0F, "", 20.0F),
                                            value("streak", "Motion Streak", 0.0F, 10.0F, 0.0F, "s", 0.1F),
                                            addedLater(value("elongation", "Elongation of Discs", 1.0F, 50.0F, 1.0F, "", 10.0F), 1.0F),
                                            addedLater(share("tint", "Tint by Mask Picture", 0.0F), 0.0F)});
}
// VolumeLook: the look of a solver or a file.
Parameters volumeLook() {
    return inSection(tr("Look"), Parameters{color(QStringLiteral("smokeColor"), tr("Smoke Color"), {0.7F, 0.7F, 0.7F}), value("thickness", "Thickness", 0.0F, 10000.0F, 8.0F, "1/m", 50.0F),
                                            share("shadow", "Self Shadow", 1.0F), value("fire", "Fire Intensity", 0.0F, 10000.0F, 10.0F, "", 100.0F),
                                            value("fireTemperature", "Fire Temperature", 500.0F, 20000.0F, 1800.0F, "K", 6000.0F),
                                            addedLater(share("objectShadow", "Shadow on Objects", 1.0F), 1.0F),
                                            addedLater(color(QStringLiteral("absorption"), tr("Shadow Absorption"), {1.0F, 1.0F, 1.0F}), 1.0F)}) +
           inSection(tr("Scattering"), Parameters{addedLater(share("scattering", "Multiple Scattering", 0.7F), 0.0F),
                                                  addedLater(number(QStringLiteral("forward"), tr("Forward Lobe"), 0.0F, 0.95F, 0.6F), 0.0F),
                                                  addedLater(number(QStringLiteral("backward"), tr("Backward Lobe"), 0.0F, 0.95F, 0.3F), 0.0F),
                                                  addedLater(share("backShare", "Share of Backward Lobe", 0.35F), 0.0F),
                                                  addedLater(share("skyShadow", "Sky Shadow", 1.0F), 0.0F)}) +
           inSection(tr("Look"), Parameters{addedLater(number(QStringLiteral("heatLight"), tr("Brightness by Heat"), 0.0F, 4.0F, 0.0F), 0.0F)});
}
EffectParameter resolution(const QString& label) {
    QStringList names;
    for (const int cells : SimulationResolutions) {
        names.push_back(QString::number(cells));
    }
    return choice(QStringLiteral("resolution"), label, names, 2);
}
// Which particles of a stream a node acts on: SpawnValues::Group.
EffectParameter group(const char* id, const char* label, float minimum, float initial) {
    EffectParameter parameter = addedLater(count(id, label, minimum, 64.0F, initial), initial);
    parameter.keyed = false;
    return parameter;
}
EffectParameter actsOn() { return group("group", "Group (0 = all)", 0.0F, 0.0F); }

// The forces on what flows: those of a ParticleForce but for neighbours.
Parameters flowForce() {
    return inSection(tr("Force"),
                     Parameters{choice(QStringLiteral("kind"), tr("Kind"),
                                       {tr("Gravity"), tr("Wind"), tr("Turbulence (3D curl noise)"), tr("Vortex"), tr("Attractor"), tr("Drag"), tr("Field")}, 1),
                                value("strength", "Strength", -10000.0F, 10000.0F, 3.0F, "", 20.0F)} +
                         onlyFor(vector("direction", "Direction", 1.0F, {1.0F, 0.0F, 0.0F}, "", 1.0F), "kind", {0, 1, 3, 6}) +
                         onlyFor(vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") +
                                     Parameters{value("radius", "Radius (0 = everywhere)", 0.0F, 10000.0F, 0.0F, "m", 20.0F)},
                                 "kind", {1, 2, 3, 4, 5, 6}) +
                         onlyFor({value("response", "Response", 0.0F, 1000.0F, 1.0F, "1/s", 20.0F)}, "kind", {1, 2, 3, 6}) +
                         onlyFor({value("frequency", "Frequency", 0.001F, 1000.0F, 1.0F, "1/m", 10.0F), count("octaves", "Octaves", 1.0F, 6.0F, 3.0F),
                                  value("evolution", "Evolution", 0.0F, 100.0F, 0.5F, "1/s", 5.0F)},
                                 "kind", {2}));
}

EffectPort trackIn() { return {EffectPorts::Motion, tr("3D Track"), EffectStream::CameraTrack, false}; }

} // namespace

void addSimulationEffects(EffectCatalog& catalog) {
    // --- the container ------------------------------------------------------------
    // The bake a frozen cache keeps showing (SimulationGraph::frozenBakeOf).
    EffectParameter frozen = text(QStringLiteral("frozen"), QString(), QString());
    frozen.panel = true;
    add(catalog, "simulation.subnet", "Simulation Subnet", SimulationOp::Subnet,
        inSection(tr("Simulation"), fixed({count("start", "Start Frame", -100000.0F, 1000000.0F, 0.0F), count("end", "End Frame", -100000.0F, 1000000.0F, 120.0F),
                                           count("substeps", "Particle Substeps", 1.0F, 8.0F, 1.0F)})) +
            inSection(tr("Interactive Preview"),
                      fixed({choice(QStringLiteral("previewParticles"), tr("Particles"), {tr("All"), tr("1 / 2"), tr("1 / 4"), tr("1 / 8"), tr("1 / 16")}, 2),
                             choice(QStringLiteral("previewVoxels"), tr("Voxels"), {tr("Full"), tr("1 / 2 per edge"), tr("1 / 4 per edge")}, 1)})) +
            inSection(tr("Final Render"), fixed({choice(QStringLiteral("unbaked"), tr("If Not Baked"), {tr("Warn before export"), tr("Bake before export")})})) +
            trackLink() + inSection(tr("Cache"), fixed({addedLater(toggle(QStringLiteral("autoRebake"), tr("Auto-Rebake on Change"), true), 1.0F), frozen})),
        {sceneIn(EffectPorts::Main, "Scene"), trackIn(), sceneIn(EffectPorts::CameraDock, "Camera & Lights")}, EffectStream::Scene, "Container",
        tr("A graph of its own: double-click to enter. What is wired into the Sim Output inside comes out here. Frames count from "
           "the start of the source of the clip. Unbaked, the viewer simulates a reduced preview; Bake Final Simulation stores "
           "every frame at full resolution. A baked simulation whose graph, files, frame rate, resolution or clip speed changed is baked "
           "again in the background, unless Auto-Rebake is off or the cache is frozen."));

    add(catalog, "simulation.input", "Sim Input", SimulationOp::Input, {}, {}, EffectStream::Scene, "Container",
        tr("The scene wired into the container: something to emit from or to collide with."));
    add(catalog, "simulation.output", "Sim Output", SimulationOp::Output,
        inSection(tr("Outputs of the Container"),
                  fixed({toggle(QStringLiteral("deep"), tr("Deep Stream"), true), toggle(QStringLiteral("picture"), tr("rgba"), true),
                         toggle(QStringLiteral("depth"), tr("depth.Z"), true), toggle(QStringLiteral("normal"), tr("normal.XYZ"), true),
                         toggle(QStringLiteral("velocity"), tr("velocity.XY"), true), toggle(QStringLiteral("alpha"), tr("Alpha / Mask"), true)})),
        {particlesIn(EffectPorts::Main, "Particles", false), volumeIn(EffectPorts::Second, "Volume", false), rigidIn(EffectPorts::Mask, "Rigid Bodies", false),
         liquidIn(EffectPorts::Liquid, "Liquid", false), deformableIn(EffectPorts::Deformables, "Deformables", false)},
        EffectStream::Particles, "Container",
        tr("Particles, Rigid Bodies, Liquid, Deformables and Volume leave the container as 3D; the others are its picture through the camera of the container."));

    // --- particles ------------------------------------------------------------------
    const char* particles = "Particles";
    add(catalog, "simulation.particleEmitter", "ParticleEmitter", SimulationOp::Emitter,
        inSection(tr("Emission"),
                  Parameters{choice(QStringLiteral("shape"), tr("Emit From"),
                                    {tr("Point"), tr("Box"), tr("Sphere"), tr("Surface of Geometry"), tr("Inside of Geometry"), tr("Mask")})} +
                      vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") + vector("rotation", "Rotation", 3600.0F, {0.0F, 0.0F, 0.0F}, "°", 180.0F) +
                      onlyFor(size("Size", {1.0F, 1.0F, 1.0F}), "shape", {1, 2, 5}) +
                      Parameters{value("rate", "Rate", 0.0F, 1.0e9F, 2000.0F, "1/s", 100000.0F)} +
                      fixed({count("most", "Most Particles", 1.0F, static_cast<float>(MostParticles), 100000.0F)}) +
                      Parameters{value("life", "Life", 0.01F, 10000.0F, 3.0F, "s", 20.0F), share("lifeVariation", "Life Variation", 0.25F),
                                 value("speed", "Speed", -10000.0F, 10000.0F, 2.0F, "m/s", 20.0F), share("speedVariation", "Speed Variation", 0.25F)} +
                      vector("direction", "Direction", 1.0F, {0.0F, 1.0F, 0.0F}, "", 1.0F) +
                      Parameters{number(QStringLiteral("spread"), tr("Spread"), 0.0F, 180.0F, 20.0F, QStringLiteral("°")),
                                 share("alongNormal", "Along Surface Normal", 0.0F), share("inherit", "Inherit Motion", 0.0F)} +
                      fixed({count("seed", "Seed", 0.0F, 100000.0F, 1.0F)})) +
            trackLink() +
            particleLook(0.03F, 0.01F),
        {sceneIn(EffectPorts::Second, "Geometry"), {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}, trackIn()}, EffectStream::Particles,
        particles,
        tr("Geometry: Mesh 3D, Text 3D or a card. Mask: a Roto or any mask, laid on a plane of Size."));

    add(catalog, "simulation.particleForce", "ParticleForce", SimulationOp::Force,
        inSection(tr("Force"),
                  Parameters{choice(QStringLiteral("kind"), tr("Kind"),
                                    {tr("Gravity"), tr("Wind"), tr("Turbulence (3D curl noise)"), tr("Vortex"), tr("Attractor"), tr("Drag"), tr("Neighbors"), tr("Field"), tr("Air (by size and density)")}),
                             value("strength", "Strength", -10000.0F, 10000.0F, 9.81F, "", 20.0F)} +
                      onlyFor(vector("direction", "Direction", 1.0F, {0.0F, -1.0F, 0.0F}, "", 1.0F), "kind", {0, 1, 3, 7}) +
                      onlyFor(vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") +
                                  Parameters{value("radius", "Radius (0 = everywhere)", 0.0F, 10000.0F, 0.0F, "m", 20.0F)},
                              "kind", {1, 2, 3, 4, 5, 6, 7}) +
                      onlyFor({value("response", "Response", 0.0F, 1000.0F, 2.0F, "1/s", 20.0F)}, "kind", {1, 2, 3, 6, 7}) +
                      onlyFor({value("frequency", "Frequency", 0.001F, 1000.0F, 1.0F, "1/m", 10.0F), count("octaves", "Octaves", 1.0F, 6.0F, 3.0F),
                               value("evolution", "Evolution", 0.0F, 100.0F, 0.5F, "1/s", 5.0F)},
                              "kind", {2}) +
                      Parameters{actsOn()} +
                      onlyFor({value("bodySize", "Size of a Piece", 0.000001F, 100.0F, 0.002F, "m", 0.1F), value("bodyDensity", "Density of a Piece", 0.001F, 30000.0F, 7800.0F, "kg/m³", 10000.0F)}, "kind", {8})),
        {particlesIn(EffectPorts::Main, "Particles"), fieldIn(EffectPorts::Second)}, EffectStream::Particles, particles,
        tr("Strength is an acceleration (Gravity, Attractor: m/s²), a speed (Wind, Turbulence, Vortex: m/s) or a damping (Drag: 1/s). Neighbors: particles within Radius push each other apart with Strength (negative: draw together, m/s²) and Response makes them move alike. Field: what a FieldExpression or PaintField on that port says, times Strength: a speed that takes them along within 1 / Response, with Response 0 an acceleration; where it is no vector, along Direction."));

    add(catalog, "simulation.particleCollision", "ParticleCollision", SimulationOp::Collision,
        inSection(tr("Collision"),
                  Parameters{choice(QStringLiteral("source"), tr("Collide With"), {tr("Geometry"), tr("Floor"), tr("Depth Picture (depth.Z)")}),
                             choice(QStringLiteral("behaviour"), tr("Behavior"), {tr("Bounce"), tr("Stick"), tr("Vanish")})} +
                      onlyFor({share("bounce", "Bounce", 0.4F), share("friction", "Friction", 0.2F)}, "behaviour", {0}) +
                      Parameters{value("radius", "Particle Radius", 0.0F, 100.0F, 0.01F, "m", 0.5F)} +
                      onlyFor({value("floor", "Floor Height", -10000.0F, 10000.0F, 0.0F, "m", 10.0F)}, "source", {1}) +
                      onlyFor({value("thickness", "Thickness", 0.001F, 1000.0F, 0.5F, "m", 5.0F)}, "source", {2}) + Parameters{actsOn()}),
        {particlesIn(EffectPorts::Main, "Particles"), sceneIn(EffectPorts::Second, "Geometry"), {EffectPorts::Mask, tr("Depth"), EffectStream::Image, false},
         sceneIn(EffectPorts::CameraDock, "Camera", SceneOp::Camera)},
        EffectStream::Particles, particles, tr("Geometry: Convert to 3D cards, Mesh 3D, Text 3D. Depth: meters in depth.Z, seen by Camera."));

    add(catalog, "simulation.particleMerge", "ParticleMerge", SimulationOp::Merge, {},
        {particlesIn(EffectPorts::Main, "Particles"), particlesIn(EffectPorts::Second, "Second Particles", false)}, EffectStream::Particles, particles,
        tr("Two streams side by side; what comes after acts on both."));

    add(catalog, "simulation.particleSpawn", "ParticleSpawn", SimulationOp::Spawn,
        inSection(tr("Spawn"),
                  Parameters{choice(QStringLiteral("trigger"), tr("Trigger"), {tr("On Birth"), tr("Continuous (trails)"), tr("On Collision"), tr("On Death")}, 1)} +
                      onlyFor({count("amount", "Children per Event", 0.0F, 4096.0F, 20.0F)}, "trigger", {0, 2, 3}) +
                      onlyFor({value("rate", "Rate per Parent", 0.0F, 100000.0F, 40.0F, "1/s", 500.0F)}, "trigger", {1}) +
                      fixed({count("most", "Max Particle Budget", 1.0F, static_cast<float>(MostParticles), 200000.0F)}) +
                      Parameters{value("life", "Life", 0.01F, 10000.0F, 1.0F, "s", 20.0F), share("lifeVariation", "Life Variation", 0.25F),
                                 value("speed", "Speed", 0.0F, 10000.0F, 0.5F, "m/s", 20.0F), share("speedVariation", "Speed Variance", 0.25F),
                                 number(QStringLiteral("spread"), tr("Cone Spread Angle"), 0.0F, 180.0F, 180.0F, QStringLiteral("°")),
                                 share("inherit", "Velocity Inheritance", 0.2F)} +
                      onlyFor({value("impact", "Least Impact Speed", 0.0F, 1000.0F, 0.2F, "m/s", 5.0F)}, "trigger", {2}) +
                      Parameters{group("group", "Child Group ID", 1.0F, 1.0F), group("parents", "Parent Group (0 = all)", 0.0F, 0.0F)} +
                      fixed({toggle(QStringLiteral("keepParents"), tr("Pass Parents On"), true), count("seed", "Seed", 0.0F, 100000.0F, 1.0F)})) +
            particleLook(0.02F, 0.0F),
        {particlesIn(EffectPorts::Main, "Particles")}, EffectStream::Particles, particles,
        tr("Every particle that comes in sends out children: a burst at its birth, its impacts or its death, or a trail along its way. They "
           "leave in the same stream under their own group, which the nodes after this one can act on alone."));

    EffectParameter curves = text(QStringLiteral("curves"), QString(), QStringLiteral("scale=0:0.3,0.2:1,1:0.6;opacity=0:1,0.6:1,1:0;ramp=0:4:2.4:1,0.4:2:0.5:0.1,1:0.1:0.02:0.01"));
    curves.panel = true;
    add(catalog, "simulation.particleAge", "ParticleAge", SimulationOp::Age,
        inSection(tr("Over the Life"),
                  Parameters{actsOn(), value("drag", "Drag", 0.0F, 1000.0F, 0.0F, "1/s", 10.0F),
                             choice(QStringLiteral("color"), tr("Color From"), {tr("Emitter"), tr("Color Ramp"), tr("Temperature (black body)")}, 1),
                             value("intensity", "Intensity", 0.0F, 10000.0F, 1.0F, "", 20.0F)} +
                      onlyFor({value("temperature", "Temperature at Birth", 500.0F, 25000.0F, 3200.0F, "K", 8000.0F)}, "color", {2}) +
                      Parameters{value("spin", "Spin", -36000.0F, 36000.0F, 0.0F, "°/s", 720.0F), share("spinVariation", "Spin Variation", 0.5F), curves}),
        {particlesIn(EffectPorts::Main, "Particles")}, EffectStream::Particles, particles,
        tr("Curves over the share of the life that is over: size, opacity, spin, drag, temperature and a color ramp above 1. The drag "
           "curve also scales the Drag forces. Spin shows on elongated discs."));

    EffectPort flow = volumeIn(EffectPorts::Second, "Volume", false);
    flow.delayed = true;
    add(catalog, "simulation.volumeAdvect", "VolumeAdvect", SimulationOp::Advect,
        inSection(tr("Flow"), Parameters{share("weight", "Advection Weight", 0.8F), value("turbulence", "Turbulence Blend", 0.0F, 10.0F, 0.0F, "", 1.0F),
                                         value("frequency", "Turbulence Frequency", 0.001F, 1000.0F, 4.0F, "1/m", 20.0F), actsOn()}),
        {particlesIn(EffectPorts::Main, "Particles"), flow}, EffectStream::Particles, particles,
        tr("Smoke and fire take the particles along: their speed is read from the grid of the VolumeSolver or OpenVDB file on Volume, as it "
           "was after the step before. So the same particles may feed that solver through a ParticleVolumeSource. Outside of its "
           "grid nothing acts."));

    // --- fields -----------------------------------------------------------------------
    const char* fields = "Fields";
    EffectParameter expression = words(tr("Field ="), QStringLiteral("curl(pos * 1.5, time * 0.4)"));
    expression.keyed = false;
    EffectPort read = volumeIn(EffectPorts::Main, "Volume", false);
    read.delayed = true;
    add(catalog, "simulation.fieldExpression", "FieldExpression", SimulationOp::FieldExpression,
        inSection(tr("Expression"), Parameters{expression, value("a", "a", -1.0e6F, 1.0e6F, 1.0F, "", 10.0F), value("b", "b", -1.0e6F, 1.0e6F, 1.0F, "", 10.0F),
                                               value("c", "c", -1.0e6F, 1.0e6F, 1.0F, "", 10.0F)}),
        {read}, EffectStream::Field, fields,
        tr("A number or a vector for every place, worked out on the GPU. Names: pos, vel, x, y, z, density, temperature, fuel, time (seconds of the simulation), pi and the "
           "values a, b, c below. Functions: vec(x, y, z), curl(p, time), noise(p, time), length, normalize, dot, cross, min, max, clamp, mix, smoothstep, step, abs, "
           "sign, floor, fract, sqrt, exp, log, sin, cos, tan, atan2, pow; + - * / % ^, comparisons, ? : and .x .y .z. Lines such as r = length(pos); may come first. "
           "density, temperature and fuel are those of the VolumeSolver the field acts in; for a ParticleForce those of Volume a step before; in a liquid and in "
           "sand density is 1. Into the Field port of a force or a VolumeSource, the Strength of an RBD Constraint or a rope, the Wind Field of cloth."));

    EffectParameter strokes = text(QStringLiteral("strokes"), QString(), QString());
    strokes.panel = true;
    add(catalog, "simulation.paintField", "PaintField", SimulationOp::PaintField,
        inSection(tr("Field"), fixed(Parameters{choice(QStringLiteral("paints"), tr("Paints"), {tr("An Amount"), tr("The Direction of the Brush")})} +
                                     vector("centre", "Center", 10000.0F, {0.0F, 1.0F, 0.0F}, "m") + size("Size", {4.0F, 4.0F, 4.0F}) +
                                     Parameters{choice(QStringLiteral("resolution"), tr("Samples (longest edge)"), {QStringLiteral("32"), QStringLiteral("64"), QStringLiteral("128"), QStringLiteral("256")}, 2)})) +
            inSection(tr("Brush"), fixed({value("radius", "Radius", 0.001F, 1000.0F, 0.25F, "m", 2.0F), value("strength", "Strength", -10000.0F, 10000.0F, 1.0F, "", 5.0F),
                                          share("softness", "Softness", 0.5F), toggle(QStringLiteral("erase"), tr("Erase"), false), strokes})),
        {}, EffectStream::Field, fields,
        tr("A field painted with a 3D brush: select this node and drag in the 3D view, on what lies there or in the air at the depth of Center. An amount is density, "
           "temperature or fuel in a VolumeSource and the strength of glue or a rope; the direction of the brush is a wind or a push in a force. Later strokes lie "
           "over earlier ones; outside of Size nothing is kept."));

    // --- volumes ----------------------------------------------------------------------
    const char* volumes = "Volume";
    add(catalog, "simulation.volumeSource", "VolumeSource", SimulationOp::VolumeSource,
        inSection(tr("Source"),
                  Parameters{choice(QStringLiteral("shape"), tr("Shape"), {tr("Box"), tr("Sphere"), tr("Geometry"), tr("Field")}, 1)} +
                      vector("position", "Position", 10000.0F, {0.0F, 0.3F, 0.0F}, "m") + vector("rotation", "Rotation", 3600.0F, {0.0F, 0.0F, 0.0F}, "°", 180.0F) +
                      onlyFor(size("Size", {0.5F, 0.3F, 0.5F}), "shape", {0, 1, 3}) +
                      Parameters{value("density", "Density", 0.0F, 10000.0F, 8.0F, "1/s", 50.0F), value("temperature", "Temperature", 0.0F, 10000.0F, 4.0F, "1/s", 50.0F),
                                 value("fuel", "Fuel", 0.0F, 10000.0F, 0.0F, "1/s", 50.0F)} +
                      vector("velocity", "Velocity", 1000.0F, {0.0F, 0.0F, 0.0F}, "m/s") +
                      Parameters{value("softness", "Softness", 0.0F, 100.0F, 0.05F, "m", 1.0F), share("noise", "Noise", 0.3F),
                                 addedLater(value("expansion", "Expansion (Blast)", -1000.0F, 1000.0F, 0.0F, "1/s", 100.0F), 0.0F)}) +
            trackLink(),
        {volumeIn(EffectPorts::Main, "Sources Before", false), sceneIn(EffectPorts::Second, "Geometry"), fieldIn(EffectPorts::Mask), trackIn()}, EffectStream::Volume, volumes,
        tr("Several sources, forces and obstacles: one after another. Field: a box of Size, within it as much as the FieldExpression or PaintField on that "
           "port says; the numbers of this node are multiplied by it."));

    add(catalog, "simulation.volumeForce", "VolumeForce", SimulationOp::VolumeForce, flowForce(),
        {volumeIn(EffectPorts::Main, "Sources Before", false), fieldIn(EffectPorts::Second)}, EffectStream::Volume, volumes,
        tr("As ParticleForce, for the air of a VolumeSolver as far as there is smoke or fire. The air cannot be squeezed: a push that is the same everywhere "
           "only shows where it can get out of the way."));

    add(catalog, "simulation.shockwave", "Shockwave", SimulationOp::Shockwave,
        inSection(tr("Front"), vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") +
                                   Parameters{value("start", "Start", 0.0F, 100000.0F, 0.0F, "s", 10.0F), value("speed", "Speed of the Front", 0.1F, 10000.0F, 40.0F, "m/s", 400.0F),
                                              value("strength", "Speed of the Air", -1000.0F, 1000.0F, 60.0F, "m/s", 200.0F), value("width", "Width", 0.01F, 1000.0F, 0.4F, "m", 5.0F),
                                              value("reach", "Reach", 0.01F, 10000.0F, 6.0F, "m", 50.0F)}),
        {volumeIn(EffectPorts::Main, "Sources Before", false)}, EffectStream::Volume, volumes,
        tr("A pressure front that runs outwards from a point and fades on its way: smoke, dust and fire of the solver give way, and with Push on Rigid "
           "Bodies it hurls debris and tears glue. Real ones run at 340 m/s and more; slower ones are easier to see."));

    add(catalog, "simulation.particleVolumeSource", "ParticleVolumeSource", SimulationOp::ParticleSource,
        inSection(tr("Source"), Parameters{value("radius", "Radius", 0.001F, 100.0F, 0.04F, "m", 0.5F), value("density", "Density", 0.0F, 10000.0F, 20.0F, "1/s", 100.0F),
                                           value("temperature", "Temperature", 0.0F, 10000.0F, 2.0F, "", 20.0F), value("fuel", "Fuel", 0.0F, 10000.0F, 0.0F, "1/s", 50.0F),
                                           share("velocity", "Velocity", 0.3F), actsOn()}),
        {volumeIn(EffectPorts::Main, "Sources Before", false), particlesIn(EffectPorts::Second, "Particles")}, EffectStream::Volume, volumes,
        tr("Particles give off smoke, heat and fuel all along their way, however fast they are. A radius counts as at least 0.9 and at most "
           "12 voxels."));

    add(catalog, "simulation.volumeCollision", "VolumeCollision", SimulationOp::VolumeCollision,
        inSection(tr("Obstacle"), Parameters{value("offset", "Surface Offset", -100.0F, 100.0F, 0.0F, "m", 0.2F), share("friction", "Friction (1 = no slip)", 0.0F),
                                             value("push", "Motion Transfer", 0.0F, 10.0F, 1.0F, "", 2.0F), value("edge", "Edge Vorticity", 0.0F, 100.0F, 1.0F, "", 10.0F)}),
        {volumeIn(EffectPorts::Main, "Sources Before", false), sceneIn(EffectPorts::Second, "Geometry")}, EffectStream::Volume, volumes,
        tr("Smoke flows round the geometry (Mesh 3D, Text 3D, cards), still or moving. Edge Vorticity strengthens the Vorticity Confinement of "
           "the solver next to it."));

    add(catalog, "simulation.volumeSolver", "VolumeSolver", SimulationOp::VolumeSolver,
        inSection(tr("Grid"), fixed(vector("centre", "Center", 10000.0F, {0.0F, 1.5F, 0.0F}, "m") + size("Size", {2.0F, 3.0F, 2.0F}) +
                                    Parameters{resolution(tr("Voxels (longest edge)")),
                                               count("substeps", "Substeps", 1.0F, 4.0F, 1.0F)})) +
            inSection(tr("Motion"),
                      Parameters{value("dissipation", "Smoke Dissipation", 0.0F, 100.0F, 0.15F, "1/s", 5.0F), value("cooling", "Cooling Rate", 0.0F, 100.0F, 0.6F, "1/s", 5.0F),
                                 value("buoyancy", "Buoyancy Lift", -1000.0F, 1000.0F, 5.0F, "m/s²", 20.0F), value("weight", "Weight of Smoke", -1000.0F, 1000.0F, 0.1F, "m/s²", 5.0F),
                                 value("vorticity", "Vorticity Confinement", 0.0F, 100.0F, 2.0F, "", 20.0F),
                                 value("turbulence", "Turbulence", 0.0F, 1000.0F, 0.5F, "m/s²", 10.0F),
                                 value("turbulenceFrequency", "Turbulence Frequency", 0.01F, 1000.0F, 2.0F, "1/m", 10.0F)}) +
            inSection(tr("Fire"), Parameters{value("burn", "Burn Rate", 0.0F, 100.0F, 2.0F, "1/s", 10.0F), value("heat", "Heat", 0.0F, 100.0F, 3.0F, "", 10.0F),
                                             value("soot", "Soot", 0.0F, 100.0F, 0.5F, "", 5.0F)}) +
            inSection(tr("Surroundings"), vector("wind", "Wind", 1000.0F, {0.0F, 0.0F, 0.0F}, "m/s") +
                                              fixed({count("iterations", "Pressure Iterations", 8.0F, 200.0F, 60.0F), toggle(QStringLiteral("floor"), tr("Closed Floor"), true),
                                                     addedLater(toggle(QStringLiteral("expand"), tr("Grow Beyond Size"), true), 0.0F)}) +
                                              fixed({addedLater(value("push", "Push on Rigid Bodies", 0.0F, 1000.0F, 1.0F, "x", 10.0F), 0.0F)})) +
            volumeLook(),
        {volumeIn(EffectPorts::Main, "Sources"), rigidIn(EffectPorts::Second, "Rigid Bodies", false)}, EffectStream::Volume, volumes,
        tr("Smoke, fire and explosions: density, temperature, fuel and velocity. Size sets the voxels; only bricks of 8 x 8 x 8 of them that hold "
           "something need memory, and with Grow Beyond Size smoke goes on up to three times as far. Rigid Bodies are in its way and are pushed by it."));

    add(catalog, "simulation.volumeUpres", "VolumeUpres", SimulationOp::VolumeUpres,
        inSection(tr("Detail"), fixed({choice(QStringLiteral("finer"), tr("Finer Voxels"), {QStringLiteral("2x"), QStringLiteral("4x"), QStringLiteral("8x")}, 1)}) +
                                    Parameters{value("turbulence", "Detail Turbulence", 0.0F, 10.0F, 0.5F, "x", 2.0F)} +
                                    fixed({count("octaves", "Octaves", 1.0F, 6.0F, 3.0F)}) +
                                    Parameters{share("roughness", "Roughness", 0.6F), value("evolution", "Evolution", 0.0F, 100.0F, 1.0F, "x", 5.0F),
                                               share("keep", "Keep Coarse Shape", 1.0F)}) +
            volumeLook(),
        {volumeIn(EffectPorts::Main, "Volume")}, EffectStream::Volume, volumes,
        tr("The smoke of a VolumeSolver again on finer voxels: it moves with the coarse flow and swirls of its own below the size of the coarse voxels. "
           "The coarse simulation stays as it is, so a quick one may be shaped first."));

    add(catalog, "simulation.volumeMerge", "VolumeMerge", SimulationOp::VolumeMerge, {},
        {volumeIn(EffectPorts::Main, "Volume"), volumeIn(EffectPorts::Second, "Second Volume", false)}, EffectStream::Volume, volumes,
        tr("Smoke, fire, dust or a shockwave, each on a grid and with a look of its own, side by side. A container has up to %1 of them.").arg(MostSimulationVolumes));

    add(catalog, "simulation.volumeFile", "OpenVDB Import", SimulationOp::VolumeFile,
        inSection(tr("File"), Parameters{file(QStringLiteral("file"), tr("OpenVDB File"), tr("OpenVDB (*.vdb)"))} +
                                  fixed({count("offset", "Frame Offset", -1000000.0F, 1000000.0F, 0.0F), value("scale", "Meters per Unit", 0.0001F, 10000.0F, 1.0F, "m", 10.0F)}) +
                                  fixed(vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m")) +
                                  Parameters{value("density", "Density", 0.0F, 10000.0F, 1.0F, "x", 10.0F), value("temperature", "Temperature", 0.0F, 10000.0F, 1.0F, "x", 10.0F),
                                             value("flames", "Flames", 0.0F, 10000.0F, 1.0F, "x", 10.0F), value("velocity", "Velocity", -1000.0F, 1000.0F, 1.0F, "x", 10.0F)} +
                                  fixed({resolution(tr("Most Voxels (longest edge)"))})) +
            volumeLook(),
        {}, EffectStream::Volume, volumes,
        tr("density, temperature, flames (or fuel) and vel of a .vdb file instead of a solver. A number at the end of its name makes it a "
           "sequence that starts with the simulation; Frame Offset skips so many numbers, and a missing one holds the last."));

    // --- rigid bodies -------------------------------------------------------------------
    const char* rigid = "Rigid Bodies";
    add(catalog, "simulation.rigidObject", "RBD Object", SimulationOp::RigidObject,
        fixed(inSection(tr("Body"),
                        Parameters{choice(QStringLiteral("kind"), tr("Motion"), {tr("Active"), tr("Static"), tr("Animated")}),
                                   toggle(QStringLiteral("packed"), tr("Packed: Every Part a Body"), false),
                                   choice(QStringLiteral("shape"), tr("Collision Shape"),
                                          {tr("Automatic"), tr("Convex Hull"), tr("Box"), tr("Sphere"), tr("Triangles (static, animated)"), tr("Convex Parts")}),
                                   choice(QStringLiteral("massBy"), tr("Mass From"), {tr("Density"), tr("Mass")})} +
                            onlyFor({value("density", "Density", 0.01F, 100000.0F, 1000.0F, "kg/m³", 10000.0F)}, "massBy", {0}) +
                            onlyFor({value("mass", "Mass of a Body", 0.0001F, 1.0e7F, 1.0F, "kg", 1000.0F)}, "massBy", {1}) +
                            Parameters{value("friction", "Friction", 0.0F, 10.0F, 0.5F, "", 2.0F), share("bounce", "Restitution (Bounce)", 0.2F),
                                       value("linearDamping", "Linear Damping", 0.0F, 100.0F, 0.05F, "1/s", 5.0F),
                                       value("angularDamping", "Angular Damping", 0.0F, 100.0F, 0.05F, "1/s", 5.0F)}) +
              inSection(tr("Start"),
                        onlyFor(vector("velocity", "Initial Velocity", 10000.0F, {0.0F, 0.0F, 0.0F}, "m/s", 50.0F) +
                                    vector("spin", "Initial Spin", 100000.0F, {0.0F, 0.0F, 0.0F}, "°/s", 720.0F) +
                                    Parameters{choice(QStringLiteral("start"), tr("State"), {tr("Active"), tr("Sleeping until touched")}),
                                               count("release", "Follow Animation for (frames)", 0.0F, 100000.0F, 0.0F)},
                                "kind", {0})) +
              inSection(tr("Group"), {group("group", "Group ID", 1.0F, 1.0F)})),
        {rigidIn(EffectPorts::Main, "Objects Before", false), sceneIn(EffectPorts::Second, "Geometry")}, EffectStream::Rigid, rigid,
        tr("Mesh 3D, Text 3D, USD or cards as bodies that fall and collide, or as colliders that stand still or follow their animation. "
           "Several objects: one after another. Packed makes every part of the geometry (a letter, a mesh of a file) a body of its own."));

    add(catalog, "simulation.voronoiFracture", "Voronoi Fracture", SimulationOp::RigidFracture,
        fixed(inSection(tr("Fracture"),
                        Parameters{choice(QStringLiteral("when"), tr("Break"), {tr("Before the Start"), tr("On Impact")}),
                                   count("pieces", "Pieces", 1.0F, 20000.0F, 40.0F),
                                   choice(QStringLiteral("pattern"), tr("Pattern"), {tr("Even"), tr("Around a Point")})} +
                            onlyFor(vector("focus", "Focus", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") + Parameters{value("spread", "Spread", 0.001F, 10000.0F, 0.5F, "m", 10.0F)},
                                    "pattern", {1}) +
                            Parameters{count("clusters", "Clusters (0 = none)", 0.0F, 1000.0F, 0.0F), share("splinters", "Fine Splinters", 0.0F)} +
                            onlyFor({value("threshold", "Impact Threshold", 0.0F, 1.0e7F, 50.0F, "N·s", 1000.0F)}, "when", {1}) +
                            Parameters{value("chunkImpulse", "Impulse to Split Clusters", 0.0F, 1.0e7F, 100.0F, "N·s", 1000.0F),
                                       value("uvScale", "Inside UV Scale", 0.0F, 1000.0F, 1.0F, "1/m", 10.0F), count("seed", "Seed", 0.0F, 100000.0F, 1.0F), actsOn()})) +
            inSection(tr("Inside"), Parameters{toggle(QStringLiteral("own"), tr("Own Material"), false)} +
                                        onlyFor({color(QStringLiteral("insideColor"), tr("Color"), {0.45F, 0.42F, 0.38F}, 1.0F), share("insideRoughness", "Roughness", 0.9F),
                                                 share("insideMetallic", "Metallic", 0.0F)},
                                                "own", {1})),
        {rigidIn(EffectPorts::Main, "Rigid Bodies")}, EffectStream::Rigid, rigid,
        tr("Cuts the objects before it into closed convex cells: at once, or where something hits them harder than the threshold. Clusters hold "
           "groups of pieces together as large chunks; Fine Splinters cuts a share of them smaller. Without a material of its own the inside "
           "wears that of the outside."));

    add(catalog, "simulation.rigidConstraint", "RBD Constraint", SimulationOp::RigidConstraint,
        fixed(inSection(tr("Constraint"),
                        Parameters{choice(QStringLiteral("kind"), tr("Kind"), {tr("Glue"), tr("Hinge"), tr("Spring"), tr("Slider")}),
                                   choice(QStringLiteral("connect"), tr("Connect"), {tr("Neighbors and Pieces"), tr("To Another Group"), tr("To the World")}), actsOn()} +
                            onlyFor({group("other", "Other Group", 1.0F, 2.0F)}, "connect", {1}) +
                            Parameters{choice(QStringLiteral("where"), tr("Anchor"), {tr("Center"), tr("Point")})} +
                            onlyFor(vector("point", "Point", 10000.0F, {0.0F, 0.0F, 0.0F}, "m"), "where", {1}) +
                            onlyFor(vector("axis", "Axis", 1.0F, {0.0F, 1.0F, 0.0F}, "", 1.0F), "kind", {1, 3}) +
                            Parameters{value("breakImpulse", "Break Impulse (0 = never)", 0.0F, 1.0e8F, 0.0F, "N·s", 1000.0F),
                                       value("breakForce", "Break Force (0 = never)", 0.0F, 1.0e9F, 0.0F, "N", 100000.0F)} +
                            onlyFor({value("radius", "Reach", 0.0F, 10000.0F, 0.5F, "m", 5.0F)}, "kind", {0}) +
                            onlyFor({value("frequency", "Frequency", 0.01F, 1000.0F, 2.0F, "Hz", 20.0F), value("damping", "Damping", 0.0F, 10.0F, 0.2F, "", 1.0F)}, "kind", {2}) +
                            onlyFor({value("low", "Lower Limit (° / m)", -10000.0F, 0.0F, 0.0F, "", 180.0F), value("high", "Upper Limit (° / m)", 0.0F, 10000.0F, 0.0F, "", 180.0F)},
                                    "kind", {1, 3}))),
        {rigidIn(EffectPorts::Main, "Rigid Bodies"), fieldIn(EffectPorts::Second, "Strength")}, EffectStream::Rigid, rigid,
        tr("Holds the objects before it together until an impulse or a force is too much. Glue also holds the pieces of a Voronoi Fracture; Reach is "
           "how far a hit loosens them, or with the world how far around its anchor pieces are held. Both limits 0: free. Strength: a field that Break Impulse and Break Force are multiplied by, place by place before anything moves; where it is 0, nothing holds."));

    add(catalog, "simulation.rigidForce", "RBD Force", SimulationOp::RigidForce,
        inSection(tr("Force"),
                  Parameters{choice(QStringLiteral("kind"), tr("Kind"),
                                    {tr("Gravity"), tr("Wind"), tr("Turbulence (3D curl noise)"), tr("Vortex"), tr("Attractor"), tr("Drag"), tr("Explosion"), tr("Field")}, 6),
                             value("strength", "Strength", -10000.0F, 10000.0F, 10.0F, "", 50.0F)} +
                      onlyFor(vector("direction", "Direction", 1.0F, {0.0F, -1.0F, 0.0F}, "", 1.0F), "kind", {0, 1, 3, 7}) +
                      onlyFor(vector("position", "Position", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") +
                                  Parameters{value("radius", "Radius (0 = everywhere)", 0.0F, 10000.0F, 0.0F, "m", 20.0F)},
                              "kind", {1, 2, 3, 4, 5, 6, 7}) +
                      onlyFor({value("response", "Response", 0.0F, 1000.0F, 2.0F, "1/s", 20.0F)}, "kind", {1, 2, 3, 7}) +
                      onlyFor({value("frequency", "Frequency", 0.001F, 1000.0F, 1.0F, "1/m", 10.0F), count("octaves", "Octaves", 1.0F, 6.0F, 3.0F),
                               value("evolution", "Evolution", 0.0F, 100.0F, 0.5F, "1/s", 5.0F)},
                              "kind", {2}) +
                      Parameters{actsOn()} +
                      onlyFor(fixed({count("from", "Starts at Frame", 1.0F, 1000000.0F, 1.0F), count("frames", "Frames", 1.0F, 1000.0F, 2.0F)}), "kind", {6})),
        {rigidIn(EffectPorts::Main, "Rigid Bodies"), fieldIn(EffectPorts::Second)}, EffectStream::Rigid, rigid,
        tr("As ParticleForce, for bodies. Explosion throws them away from Position: Strength is the speed it gives in all (m/s), its frames count "
           "from the start of the simulation."));

    add(catalog, "simulation.rigidSolver", "RBD Solver", SimulationOp::RigidSolver,
        inSection(tr("World"), vector("gravity", "Gravity", 1000.0F, {0.0F, -9.81F, 0.0F}, "m/s²", 20.0F) +
                                   fixed(Parameters{toggle(QStringLiteral("ground"), tr("Ground"), true)} +
                                         onlyFor({value("height", "Ground Height", -10000.0F, 10000.0F, 0.0F, "m", 10.0F), value("friction", "Ground Friction", 0.0F, 10.0F, 0.6F, "", 2.0F),
                                                  share("bounce", "Ground Restitution", 0.1F)},
                                                 "ground", {1}))) +
            inSection(tr("Accuracy"), fixed({count("substeps", "Substeps", 1.0F, 32.0F, 2.0F), count("velocityIterations", "Velocity Iterations", 2.0F, 64.0F, 10.0F),
                                             count("positionIterations", "Position Iterations", 1.0F, 32.0F, 2.0F), toggle(QStringLiteral("sleeping"), tr("Let Resting Bodies Sleep"), true)})),
        {rigidIn(EffectPorts::Main, "Rigid Bodies")}, EffectStream::Rigid, rigid,
        tr("Solves the objects before it with Jolt Physics, the same in every run. Into Rigid Bodies of the Sim Output, and into RBD Debris. A "
           "container has one."));

    add(catalog, "simulation.rigidDebris", "RBD Debris", SimulationOp::RigidDebris,
        inSection(tr("Debris"),
                  Parameters{choice(QStringLiteral("trigger"), tr("From"), {tr("Cracks"), tr("Impacts"), tr("Cracks and Impacts")}, 2),
                             count("amount", "Particles per Event", 0.0F, 100000.0F, 40.0F), value("impulse", "Least Impulse", 0.0F, 1.0e7F, 1.0F, "N·s", 100.0F)} +
                      fixed({count("most", "Most Particles", 1.0F, static_cast<float>(MostParticles), 200000.0F)}) +
                      Parameters{value("life", "Life", 0.01F, 10000.0F, 1.0F, "s", 20.0F), share("lifeVariation", "Life Variation", 0.5F),
                                 value("speed", "Speed", 0.0F, 10000.0F, 1.0F, "m/s", 20.0F), share("speedVariation", "Speed Variation", 0.6F),
                                 number(QStringLiteral("spread"), tr("Spread"), 0.0F, 180.0F, 60.0F, QStringLiteral("°")), share("inherit", "Velocity Inheritance", 0.5F)} +
                      fixed({count("seed", "Seed", 0.0F, 100000.0F, 1.0F)}) + Parameters{actsOn()}) +
            particleLook(0.02F, 0.03F),
        {rigidIn(EffectPorts::Main, "RBD Solver")}, EffectStream::Particles, particles,
        tr("Dust and sparks where bodies break and hit: particles for ParticleForce, ParticleCollision and, through ParticleVolumeSource, smoke of "
           "the VolumeSolver."));

    // --- liquids ------------------------------------------------------------------------
    const char* liquid = "Liquid";
    add(catalog, "simulation.liquidSource", "LiquidSource", SimulationOp::LiquidSource,
        inSection(tr("Source"),
                  Parameters{choice(QStringLiteral("shape"), tr("Shape"), {tr("Box"), tr("Sphere"), tr("Nozzle (jet)"), tr("Geometry")}),
                             choice(QStringLiteral("mode"), tr("Mode"), {tr("Fill Once"), tr("Pour")})} +
                      onlyFor({toggle(QStringLiteral("active"), tr("Pours"), true)}, "mode", {1}) + vector("position", "Position", 10000.0F, {0.0F, 0.5F, 0.0F}, "m") +
                      vector("rotation", "Rotation", 3600.0F, {0.0F, 0.0F, 0.0F}, "°", 180.0F) + onlyFor(size("Size", {0.5F, 0.5F, 0.5F}), "shape", {0, 1, 2}) +
                      vector("velocity", "Initial Velocity", 1000.0F, {0.0F, 0.0F, 0.0F}, "m/s") + Parameters{share("inherit", "Inherit Motion", 0.0F)}) +
            trackLink(),
        {liquidIn(EffectPorts::Main, "Liquid Before", false), sceneIn(EffectPorts::Second, "Geometry"), trackIn()}, EffectStream::Liquid, liquid,
        tr("Fills its shape with liquid at the start (in a GranularSolver with sand or snow), or keeps it full: with an Initial Velocity a jet. Nozzle: a round pipe along Y. Geometry: "
           "the inside of Mesh 3D or Text 3D. Several sources, forces and obstacles: one after another."));

    add(catalog, "simulation.oceanSpectrum", "OceanSpectrum", SimulationOp::Ocean,
        inSection(tr("Sea"), fixed(vector("centre", "Center (Y: Sea Level)", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") +
                                   Parameters{value("windSpeed", "Wind Speed", 0.1F, 60.0F, 10.0F, "m/s", 30.0F), value("direction", "Wind Direction", -3600.0F, 3600.0F, 0.0F, "°", 180.0F),
                                              value("fetch", "Fetch", 0.01F, 10000.0F, 100.0F, "km", 1000.0F), share("swell", "Swell", 0.0F), value("choppiness", "Choppiness", 0.0F, 2.0F, 1.0F, "", 2.0F),
                                              value("foamCusp", "Foam Cusp", -1.0F, 1.0F, 0.8F, "", 1.0F), value("patch", "Longest Wave", 1.0F, 100000.0F, 400.0F, "m", 1000.0F),
                                              choice(QStringLiteral("waves"), tr("Waves"), {tr("128 x 128 x 3"), tr("256 x 256 x 3"), tr("512 x 512 x 3")}, 1), count("seed", "Seed", 0.0F, 100000.0F, 1.0F)})) +
            inSection(tr("Mesh"), fixed({value("cell", "Cell Size in the Middle", 0.001F, 1000.0F, 0.25F, "m", 2.0F), choice(QStringLiteral("cells"), tr("Cells"), {tr("128 x 128"), tr("256 x 256"), tr("512 x 512")}, 1),
                                         value("extent", "Extent", 0.01F, 100.0F, 5.0F, "km", 20.0F), value("blend", "Blend into the Liquid", 0.0F, 1000.0F, 0.5F, "m", 5.0F)})) +
            inSection(tr("Sea"), fixed({share("variation", "Variation", 0.0F), addedLater(value("time", "Time Offset", -1000.0F, 1000.0F, 0.0F, "s", 60.0F), 0.0F)})),
        {liquidIn(EffectPorts::Main, "Liquid Before", false)}, EffectStream::Liquid, liquid,
        tr("A sea as the wind makes it (JONSWAP waves, FFT on the GPU), fine in the middle and to the horizon. Into the LiquidSurfaceMesher it is the "
           "sea alone. Into the LiquidSolver it fills the domain, drives its sides, and goes on outside of them without a seam: splashes and floating "
           "bodies there, the sea all round. Foam Cusp: foam where crests are pressed together to less than that. "
           "Variation: seen from above the pattern of the waves does not repeat, and gusts make it rougher here than there. "
           "Time Offset: so that a container that starts later has the waves of one that started before. Below it there is no ground: "
           "a Mesh 3D makes one."));

    add(catalog, "simulation.liquidForce", "LiquidForce", SimulationOp::LiquidForce,
        flowForce(),
        {liquidIn(EffectPorts::Main, "Liquid", false), fieldIn(EffectPorts::Second)}, EffectStream::Liquid, liquid, tr("As ParticleForce, for the liquid, the sand or the snow of the solver it goes into. The gravity of the scene is that of this solver."));

    add(catalog, "simulation.liquidCollision", "LiquidCollision", SimulationOp::LiquidCollision,
        inSection(tr("Obstacle"), Parameters{value("offset", "Surface Offset", -100.0F, 100.0F, 0.0F, "m", 0.2F), share("friction", "Friction (1 = no slip)", 0.0F),
                                             value("push", "Motion Transfer", 0.0F, 10.0F, 1.0F, "", 2.0F)}),
        {liquidIn(EffectPorts::Main, "Liquid", false), sceneIn(EffectPorts::Second, "Geometry")}, EffectStream::Liquid, liquid,
        tr("Mesh 3D, Text 3D or cards, still or moving, that liquid, sand or snow flows round. Bodies of an RBD Solver go into the solver directly."));

    add(catalog, "simulation.liquidSolver", "LiquidSolver", SimulationOp::LiquidSolver,
        inSection(tr("Domain"), fixed(vector("centre", "Center", 10000.0F, {0.0F, 1.0F, 0.0F}, "m") + size("Size", {2.0F, 2.0F, 2.0F}) +
                                      Parameters{value("separation", "Particle Separation", 0.0005F, 100.0F, 0.0125F, "m", 0.1F), value("scale", "Voxel Scale", 1.5F, 4.0F, 2.0F, "x", 4.0F),
                                                 count("substeps", "Least Sub-Steps", 1.0F, 16.0F, 1.0F), value("band", "Narrow-Band Width (0 = off)", 0.0F, 12.0F, 4.0F, "voxels", 12.0F)})) +
            inSection(tr("Liquid"),
                      vector("gravity", "Gravity", 1000.0F, {0.0F, -9.81F, 0.0F}, "m/s²", 20.0F) +
                          Parameters{share("flip", "FLIP Share (0 = APIC)", 0.95F), value("viscosity", "Viscosity", 0.0F, 1.0e6F, 0.0F, "Pa·s", 100.0F),
                                     value("tension", "Surface Tension", 0.0F, 1000.0F, 0.0F, "N/m", 1.0F), value("density", "Density", 1.0F, 100000.0F, 1000.0F, "kg/m³", 5000.0F),
                                     value("vorticity", "Vorticity Confinement", 0.0F, 100.0F, 0.0F, "", 20.0F)} +
                          fixed({choice(QStringLiteral("walls"), tr("Walls"), {tr("Closed"), tr("Open Top"), tr("Floor Only"), tr("Open")}, 1), share("spacing", "Even Spacing", 1.0F),
                                 addedLater(value("push", "Push on Rigid Bodies", 0.0F, 10.0F, 1.0F, "x", 2.0F), 0.0F)})),
        {liquidIn(EffectPorts::Main, "Liquid"), rigidIn(EffectPorts::Second, "Rigid Bodies", false)}, EffectStream::Liquid, liquid,
        tr("Water, honey and lava as particles on a grid (FLIP and APIC), incompressible to the drop. Particle Separation decides on detail, memory and "
           "time. The narrow band keeps particles near the surface alone: large pools take a fraction of them. More sub-steps are taken by itself "
           "where the liquid is fast. Rigid Bodies push it, and it carries them: what is lighter floats, waves take it along. A container has one."));

    add(catalog, "simulation.granularSolver", "GranularSolver", SimulationOp::Granular,
        inSection(tr("Domain"), fixed(Parameters{choice(QStringLiteral("material"), tr("Material"), {tr("Sand"), tr("Snow")})} + vector("centre", "Center", 10000.0F, {0.0F, 1.0F, 0.0F}, "m") +
                                      size("Size", {2.0F, 2.0F, 2.0F}) +
                                      Parameters{value("separation", "Grain Separation", 0.0005F, 100.0F, 0.0125F, "m", 0.1F), count("most", "Most Particles", 1.0F, static_cast<float>(MostParticles), 1000000.0F),
                                                 choice(QStringLiteral("walls"), tr("Walls"), {tr("Closed"), tr("Open Top"), tr("Floor Only"), tr("Open")}, 1)})) +
            inSection(tr("Material"),
                      vector("gravity", "Gravity", 1000.0F, {0.0F, -9.81F, 0.0F}, "m/s²", 20.0F) +
                          Parameters{value("density", "Density", 1.0F, 100000.0F, 1600.0F, "kg/m³", 5000.0F), value("stiffness", "Stiffness", 100.0F, 1.0e9F, 4.0e5F, "Pa", 2.0e6F),
                                     value("friction", "Friction Angle", 0.0F, 80.0F, 35.0F, "°", 60.0F)} +
                          onlyFor({value("cohesion", "Cohesion (Wet)", 0.0F, 1.0e6F, 0.0F, "Pa", 5000.0F)}, "material", {0}) +
                          onlyFor({value("compression", "Compaction from", 0.0F, 0.5F, 0.025F, "", 0.1F), value("stretch", "Breaks from", 0.0F, 0.5F, 0.0075F, "", 0.05F),
                                   value("hardening", "Hardening", 0.0F, 30.0F, 10.0F, "", 20.0F)},
                                  "material", {1}) +
                          Parameters{value("push", "Push on Rigid Bodies", 0.0F, 10.0F, 1.0F, "x", 2.0F)} + fixed({count("seed", "Seed", 0.0F, 100000.0F, 1.0F)})) +
            particleLook(0.0125F, 0.0125F, Grit, ParticleLookKind::Solid),
        {liquidIn(EffectPorts::Main, "Sources"), rigidIn(EffectPorts::Second, "Rigid Bodies", false)}, EffectStream::Particles, particles,
        tr("Sand and snow that heap up, slide and carry (material point method on the GPU). LiquidSource, LiquidForce and LiquidCollision above it say where the "
           "material comes from and what is in its way. Dry sand comes to rest at the Friction Angle, with Cohesion walls stand; snow packs under pressure, gets "
           "harder and breaks when it is pulled apart. Rigid Bodies press into it and are borne. Stiffness takes small parts of a step and so time: what is stiffer "
           "than the parts can follow is made softer. Particles: as those of an emitter, a ParticleSource makes dust of them. A container has one."));

    add(catalog, "simulation.liquidSurface", "LiquidSurfaceMesher", SimulationOp::LiquidSurface,
        inSection(tr("Mesh"), Parameters{choice(QStringLiteral("detail"), tr("Detail"), {tr("A Cell per Voxel"), tr("2 Cells per Voxel")}, 1),
                                         value("radius", "Kernel Radius", 0.75F, 2.0F, 1.25F, "voxels", 2.0F), share("stretch", "Anisotropy", 1.0F), count("smoothing", "Smoothing", 0.0F, 32.0F, 4.0F)}) +
            inSection(tr("Water"), Parameters{color(QStringLiteral("color"), tr("Color at Depth"), {0.45F, 0.78F, 0.85F}, 1.0F), value("depth", "Depth", 0.001F, 10000.0F, 2.0F, "m", 20.0F),
                                              value("refraction", "Index of Refraction", 1.0F, 3.0F, 1.333F, "", 3.0F), share("roughness", "Roughness", 0.02F), share("foam", "Foam on Crests", 0.5F),
                                              value("ripples", "Ripples", 0.0F, 4.0F, 0.0F, "", 2.0F),
                                              value("scatter", "Scattering", 0.0F, 100.0F, 0.0F, "1/m", 0.1F)}),
        {liquidIn(EffectPorts::Main, "Liquid")}, EffectStream::Liquid, liquid,
        tr("The closed mesh round the liquid and how it looks; without this node the usual one. White light has Color after Depth meters of water. The "
           "path tracer bends light through it for real, the rasterizer within the picture. With Scattering light turns in the water and comes back: a deep sea is blue or "
           "green instead of black, and thin crests shine against the sun (path tracer; 0.01 clear sea, 0.05 coast, 1 mud)."));

    add(catalog, "simulation.whitewater", "WhitewaterEmitter", SimulationOp::Whitewater,
        inSection(tr("Whitewater"),
                  Parameters{value("amount", "Amount", 0.0F, 100000.0F, 40.0F, "1/s", 500.0F), share("spray", "Spray", 1.0F), share("foam", "Foam", 1.0F), share("bubbles", "Bubbles", 0.5F),
                             value("weber", "Critical Weber Number", 0.0F, 10000.0F, 12.0F, "", 100.0F), value("curvature", "Crest Curvature", 0.01F, 10000.0F, 20.0F, "1/m", 200.0F),
                             value("trapped", "Trapped Air", 0.01F, 1000.0F, 2.0F, "m/s", 20.0F), value("slowest", "Speed from", 0.0F, 1000.0F, 1.0F, "m/s", 20.0F),
                             value("fastest", "Speed to", 0.0F, 1000.0F, 5.0F, "m/s", 20.0F)} +
                      fixed({count("most", "Most Particles", 1.0F, static_cast<float>(MostParticles), 1000000.0F)}) +
                      Parameters{value("life", "Life", 0.01F, 10000.0F, 2.5F, "s", 20.0F), share("lifeVariation", "Life Variation", 0.5F),
                                 value("drag", "Air Drag of Spray", 0.0F, 1000.0F, 0.6F, "1/s", 10.0F), value("buoyancy", "Buoyancy of Bubbles", 0.0F, 100.0F, 2.0F, "x", 10.0F)} +
                      fixed({count("seed", "Seed", 0.0F, 100000.0F, 1.0F)})) +
            particleLook(0.008F, 0.004F, Froth),
        {liquidIn(EffectPorts::Main, "Liquid")}, EffectStream::Particles, particles,
        tr("Where the liquid is torn apart (Weber number), breaks at crests or traps air, particles are born: spray flies, foam drifts on the surface, "
           "bubbles rise to it and become foam. A second at the wildest place a particle of the liquid gives off Amount of them. One a container."));
    // --- cloth, ropes, soft bodies --------------------------------------------------------
    const char* deformables = "Cloth, Ropes & Soft Bodies";
    add(catalog, "simulation.deformable", "Deformable", SimulationOp::Deformable,
        fixed(inSection(tr("Object"), Parameters{choice(QStringLiteral("kind"), tr("Kind"), {tr("Cloth"), tr("Rope / Wire"), tr("Soft Body")}),
                                                 value("detail", "Detail (length of an edge)", 0.0005F, 1000.0F, 0.04F, "m", 0.2F)}) +
              inSection(tr("Material"),
                        onlyFor({value("sheet", "Weight", 0.0001F, 10000.0F, 0.2F, "kg/m²", 2.0F)}, "kind", {0}) + onlyFor({value("line", "Weight", 0.00001F, 10000.0F, 0.1F, "kg/m", 2.0F)}, "kind", {1}) +
                            onlyFor({value("density", "Density", 0.01F, 100000.0F, 1000.0F, "kg/m³", 5000.0F)}, "kind", {2}) +
                            onlyFor({value("thickness", "Thickness", 0.00001F, 100.0F, 0.01F, "m", 0.05F)}, "kind", {0, 2}) +
                            onlyFor({value("radius", "Radius", 0.00001F, 100.0F, 0.01F, "m", 0.05F)}, "kind", {1}) +
                            onlyFor({value("stretch", "Stretch Stiffness", 0.01F, 1.0e8F, 5000.0F, "N/m", 20000.0F), value("bend", "Bending Stiffness", 0.0F, 1.0e5F, 0.0005F, "N·m", 0.05F)}, "kind", {0}) +
                            onlyFor({value("pull", "Stretch Stiffness", 0.01F, 1.0e10F, 50000.0F, "N", 200000.0F), value("ropeBend", "Bending Stiffness", 0.0F, 1.0e6F, 0.001F, "N·m²", 0.1F),
                                     value("ropeTwist", "Torsion Stiffness", 0.0F, 1.0e6F, 0.001F, "N·m²", 0.1F), value("tear", "Tears at (0 = never)", 0.0F, 1.0e9F, 0.0F, "N", 5000.0F)},
                                    "kind", {1}) +
                            onlyFor({value("young", "Young's Modulus", 1.0F, 1.0e9F, 20000.0F, "Pa", 200000.0F), number(QStringLiteral("poisson"), tr("Volume Preservation (Poisson)"), 0.0F, 0.495F, 0.45F)}, "kind", {2}) +
                            Parameters{value("damping", "Damping", 0.0F, 1000.0F, 0.1F, "1/s", 5.0F), value("friction", "Friction", 0.0F, 10.0F, 0.5F, "", 2.0F), value("drag", "Air Drag", 0.0F, 100.0F, 1.0F, "x", 3.0F)}) +
              onlyFor(inSection(tr("Course"), vector("from", "From", 10000.0F, {0.0F, 2.0F, 0.0F}, "m") + vector("to", "To", 10000.0F, {1.0F, 2.0F, 0.0F}, "m") +
                                                  Parameters{value("length", "Length (0 = straight)", 0.0F, 100000.0F, 0.0F, "m", 10.0F)}),
                      "kind", {1}) +
              inSection(tr("Start"), vector("velocity", "Initial Velocity", 10000.0F, {0.0F, 0.0F, 0.0F}, "m/s", 50.0F)) + inSection(tr("Group"), {group("group", "Group ID", 1.0F, 1.0F)})) +
            onlyFor(inSection(tr("Look"), Parameters{color(QStringLiteral("color"), tr("Color"), {0.35F, 0.26F, 0.17F}, 1.0F), share("roughness", "Roughness", 0.8F)}), "kind", {1}),
        {deformableIn(EffectPorts::Main, "Deformables Before", false), sceneIn(EffectPorts::Second, "Geometry"), fieldIn(EffectPorts::Mask, "Strength")}, EffectStream::Deformable, deformables,
        tr("Something that bends. Cloth: a surface of the Geometry as it lies, cut finer until its edges are as long as Detail. Rope: from one point to another, longer than "
           "straight it hangs between them; it resists bending and torsion and tears where it is pulled harder than Tears at. Soft Body: the inside of a closed Geometry, "
           "Neo-Hookean, near 0.5 it keeps its volume; parts thinner than Detail need a smaller one. Several objects: one after another."));

    add(catalog, "simulation.deformablePin", "DeformerPin", SimulationOp::DeformablePin,
        fixed(inSection(tr("Pin"), Parameters{choice(QStringLiteral("place"), tr("Holds What Is in a"), {tr("Sphere"), tr("Box"), tr("Start of the Rope"), tr("End of the Rope")})} +
                                       onlyFor(vector("position", "Position", 10000.0F, {0.0F, 2.0F, 0.0F}, "m") + size("Size", {0.1F, 0.1F, 0.1F}), "place", {0, 1}) +
                                       Parameters{choice(QStringLiteral("to"), tr("Holds It to"), {tr("The World"), tr("Its Animated Geometry"), tr("A Rigid Body")}),
                                                  toggle(QStringLiteral("clamp"), tr("Clamp the Direction of a Rope"), false)})) +
            inSection(tr("Motion"), vector("move", "Move", 10000.0F, {0.0F, 0.0F, 0.0F}, "m") + vector("turn", "Turn", 100000.0F, {0.0F, 0.0F, 0.0F}, "°", 180.0F) +
                                        Parameters{toggle(QStringLiteral("holds"), tr("Holds"), true)}) +
            inSection(tr("Group"), {actsOn()}),
        {deformableIn(EffectPorts::Main, "Deformables")}, EffectStream::Deformable, deformables,
        tr("Holds the points of the objects before it that lie in its shape when the simulation starts: where they are, on their animated Geometry, or on the rigid body "
           "nearest to them, which then feels the pull. Move and Turn carry them along; with a key on Holds it lets go."));

    add(catalog, "simulation.deformerSolver", "XPBDDeformerSolver", SimulationOp::DeformerSolver,
        inSection(tr("Solver"), vector("gravity", "Gravity", 1000.0F, {0.0F, -9.81F, 0.0F}, "m/s²", 20.0F) + fixed({count("substeps", "Substeps a Frame", 1.0F, 400.0F, 20.0F)})) +
            inSection(tr("Wind"), vector("wind", "Wind", 1000.0F, {0.0F, 0.0F, 0.0F}, "m/s", 20.0F) +
                                      Parameters{value("gusts", "Gusts", 0.0F, 10.0F, 0.3F, "x", 1.0F), value("gustSize", "Size of Gusts", 0.001F, 10000.0F, 1.0F, "m", 5.0F),
                                                 value("flow", "Wind of the Volume", 0.0F, 100.0F, 1.0F, "x", 2.0F)}) +
            inSection(tr("Contact"), Parameters{toggle(QStringLiteral("ground"), tr("Ground"), true)} +
                                         onlyFor({value("height", "Height", -10000.0F, 10000.0F, 0.0F, "m", 10.0F), value("groundFriction", "Ground Friction", 0.0F, 10.0F, 1.0F, "x", 2.0F)}, "ground", {1}) +
                                         Parameters{toggle(QStringLiteral("collide"), tr("Among Themselves"), true), value("push", "Push on Rigid Bodies", 0.0F, 10.0F, 1.0F, "x", 2.0F)}),
        {deformableIn(EffectPorts::Main, "Deformables"), rigidIn(EffectPorts::Second, "Rigid Bodies", false), volumeIn(EffectPorts::Mask, "Wind", false), fieldIn(EffectPorts::Motion, "Wind Field")}, EffectStream::Deformable, deformables,
        tr("Cloth, ropes and soft bodies on the GPU (extended position based dynamics): their stiffness does not depend on Substeps, but stiff things and heavy bodies on light cloth need more of them. "
           "Rigid Bodies push them and feel them; the flow of a VolumeSolver blows them along. What moves more than its thickness in a substep can slip through. A container has one."));

}

} // namespace EffectLibrary
