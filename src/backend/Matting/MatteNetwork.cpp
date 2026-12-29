#include "MatteNetwork.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("Matting", text); }

struct Layer {
    QByteArray type;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::map<int, int> values; // the integer parameters

    int value(int key, int fallback) const {
        const auto found = values.find(key);
        return found == values.end() ? fallback : found->second;
    }
};

std::vector<Layer> readLayers(const QString& path) {
    std::vector<Layer> layers;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.readLine().trimmed() != "7767517") {
        return layers;
    }
    file.readLine(); // layer and blob count
    while (!file.atEnd()) {
        const QList<QByteArray> words = file.readLine().simplified().split(' ');
        if (words.size() < 4) {
            continue;
        }
        Layer layer;
        layer.type = words[0];
        const int inputs = words[2].toInt();
        const int outputs = words[3].toInt();
        if (inputs < 0 || outputs < 0 || words.size() < 4 + qint64(inputs) + outputs) {
            return {};
        }
        for (int i = 0; i < inputs; ++i) {
            layer.inputs.push_back(words[4 + i].toStdString());
        }
        for (int i = 0; i < outputs; ++i) {
            layer.outputs.push_back(words[4 + inputs + i].toStdString());
        }
        for (qsizetype i = 4 + inputs + outputs; i < words.size(); ++i) {
            const qsizetype equal = words[i].indexOf('=');
            bool isInteger = false;
            const int value = words[i].mid(equal + 1).toInt(&isInteger);
            if (equal > 0 && isInteger) {
                layer.values.emplace(words[i].left(equal).toInt(), value);
            }
        }
        layers.push_back(std::move(layer));
    }
    return layers;
}

// Channels of `blob` from the first convolution that reads it, 0 = unknown.
// A recurrent state is joined with as many channels of its own size before
// that (ConvGRU): half of what the convolution reads.
int channelsOf(const std::vector<Layer>& layers, const std::string& blob) {
    std::map<std::string, int> share{{blob, 1}}; // blob -> 1 / its part of the channels
    for (const Layer& layer : layers) { // stored in execution order
        for (const std::string& input : layer.inputs) {
            const auto found = share.find(input);
            if (found == share.end()) {
                continue;
            }
            if (layer.type == "Split" || layer.type == "Padding") {
                for (const std::string& output : layer.outputs) {
                    share.emplace(output, found->second);
                }
            } else if (layer.type == "Concat") {
                share.emplace(layer.outputs.front(), found->second * static_cast<int>(layer.inputs.size()));
            } else if (layer.type.startsWith("Convolution")) {
                const int kernel = layer.value(1, 1);
                const int filters = layer.value(0, 0) * kernel * layer.value(11, kernel);
                if (filters > 0) {
                    return layer.value(6, 0) / filters * layer.value(7, 1) / found->second;
                }
            }
        }
    }
    return 0;
}

bool contains(const std::string& name, std::initializer_list<const char*> parts) {
    return std::any_of(parts.begin(), parts.end(),
                       [&](const char* part) { return name.find(part) != std::string::npos; });
}

std::string lower(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

// r1i, r1, r1o, state1 ...: the number of the state, or -1.
int stateNumber(const std::string& name) {
    const std::string text = lower(name);
    for (int i = 0; i < static_cast<int>(MatteNetwork::StateCount); ++i) {
        const std::string number = std::to_string(i + 1);
        if (text == "r" + number || text == "r" + number + "i" || text == "r" + number + "o" ||
            text == "state" + number) {
            return i;
        }
    }
    return -1;
}

// in0, out10: the number, or -1.
int numberOf(const std::string& name, const std::string& prefix) {
    if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0 ||
        !std::all_of(name.begin() + static_cast<std::ptrdiff_t>(prefix.size()), name.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return -1;
    }
    return std::stoi(name.substr(prefix.size()));
}

void sortByNumber(std::vector<std::string>& names, const std::string& prefix) {
    std::stable_sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) {
        return numberOf(a, prefix) < numberOf(b, prefix);
    });
}

} // namespace

std::optional<MatteNetwork> MatteNetwork::read(const QString& paramFile, QString* error) {
    const QString name = QFileInfo(paramFile).fileName();
    const std::vector<Layer> layers = readLayers(paramFile);
    std::vector<std::string> inputs;
    std::vector<std::string> outputs; // produced, read by no layer
    std::set<std::string> used;
    for (const Layer& layer : layers) {
        used.insert(layer.inputs.begin(), layer.inputs.end());
    }
    for (const Layer& layer : layers) {
        for (const std::string& output : layer.outputs) {
            if (layer.type == "Input") {
                inputs.push_back(output);
            } else if (used.count(output) == 0) {
                outputs.push_back(output);
            }
        }
    }
    if (inputs.empty() || outputs.empty()) {
        *error = tr("%1 is no readable ncnn model.").arg(name);
        return std::nullopt;
    }
    sortByNumber(inputs, "in");
    sortByNumber(outputs, "out");

    MatteNetwork net;
    std::vector<std::string> unnamed;
    for (const std::string& input : inputs) {
        const std::string text = lower(input);
        if (const int state = stateNumber(input); state >= 0) {
            net.states[static_cast<std::size_t>(state)] = input;
        } else if (contains(text, {"trimap"})) {
            net.trimap = input;
        } else if (numberOf(input, "in") < 0 && contains(text, {"src2", "small", "_sm", "downsampled"})) {
            net.smallPicture = input;
        } else {
            unnamed.push_back(input);
        }
    }
    // By number: pictures first, then the states, else a trimap.
    if (unnamed.size() >= StateCount + 1 && !net.isTemporal()) {
        std::copy(unnamed.end() - StateCount, unnamed.end(), net.states.begin());
        unnamed.resize(unnamed.size() - StateCount);
    }
    if (!unnamed.empty()) {
        net.picture = unnamed.front();
        unnamed.erase(unnamed.begin());
    }
    if (!unnamed.empty() && net.isTemporal() && net.smallPicture.empty()) {
        net.smallPicture = unnamed.front();
        unnamed.erase(unnamed.begin());
    } else if (!unnamed.empty() && net.trimap.empty() && !net.isTemporal()) {
        net.trimap = unnamed.front();
        unnamed.erase(unnamed.begin());
    }
    const auto given = static_cast<std::size_t>(std::count_if(net.states.begin(), net.states.end(),
                                                              [](const std::string& s) { return !s.empty(); }));
    if (net.picture.empty() || !unnamed.empty() || (given != 0 && given != StateCount)) {
        QStringList names;
        for (const std::string& input : inputs) {
            names << QString::fromStdString(input);
        }
        *error = tr("%1 has inputs of an unknown kind (%2). Supported: a picture, a trimap, four recurrent states.")
                     .arg(name, names.join(QStringLiteral(", ")));
        return std::nullopt;
    }
    net.packedTrimap = net.trimap.empty() && channelsOf(layers, net.picture) == 4;

    for (const std::string& output : outputs) {
        const std::string text = lower(output);
        if (const int state = stateNumber(output); state >= 0) {
            net.nextStates[static_cast<std::size_t>(state)] = output;
        } else if (net.alpha.empty() && (text == "pha" || contains(text, {"alpha", "matte"}))) {
            net.alpha = output;
        }
    }
    if (net.isTemporal()) {
        if (net.nextStates[0].empty() && outputs.size() > StateCount) {
            std::copy(outputs.end() - StateCount, outputs.end(), net.nextStates.begin());
        }
        for (std::size_t i = 0; i < StateCount; ++i) {
            net.stateChannels[i] = channelsOf(layers, net.states[i]);
            if (net.nextStates[i].empty() || net.stateChannels[i] <= 0) {
                *error = tr("%1: the recurrent state %2 of the network is not recognized.").arg(name).arg(i + 1);
                return std::nullopt;
            }
        }
        if (net.alpha.empty()) { // foreground, alpha, ...; without a foreground the alpha alone
            net.alpha = outputs.size() > StateCount + 1 ? outputs[1] : outputs[0];
        }
    } else if (net.alpha.empty()) {
        net.alpha = outputs.back();
    }
    return net;
}
