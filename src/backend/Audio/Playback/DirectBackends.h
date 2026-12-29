#pragma once

#include "DirectOutput.h"

#include "backend/Audio/Record/AudioInput.h"

#include <chrono>
#include <memory>

// The kinds of direct output behind DirectOutput::create().

// macOS: every device of Core Audio.
std::unique_ptr<DirectOutput> createCoreAudioOutput();

// Windows: WASAPI in exclusive mode: every device Windows knows.
std::unique_ptr<DirectOutput> createWasapiOutput();

namespace asio {
class Drivers;
}
// Windows: studio interfaces through the ASIO driver of their maker, often the only way
// to more than two of their outputs. `drivers` null: the installed ones.
// A driver that does not answer within `patience` is given up.
std::unique_ptr<DirectOutput> createAsioOutput(std::shared_ptr<const asio::Drivers> drivers = nullptr,
                                               std::chrono::milliseconds patience = std::chrono::seconds(5));
// Their inputs. Beside an output on the same device both are one stream.
std::unique_ptr<AudioInput> createAsioInput(std::shared_ptr<const asio::Drivers> drivers = nullptr,
                                            std::chrono::milliseconds patience = std::chrono::seconds(5));
