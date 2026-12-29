#pragma once

#include "third_party/openfx/ofxProperty.h"

#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// A set of properties, what OpenFX describes everything with. A handle is a pointer to
// one. Plugins may read one from several threads; written it is by one alone.
class OfxProperties final {
public:
    using Value = std::variant<void*, std::string, double, int>;

    OfxPropertySetHandle handle() noexcept { return reinterpret_cast<OfxPropertySetHandle>(this); }
    static OfxProperties* of(OfxPropertySetHandle handle) noexcept { return reinterpret_cast<OfxProperties*>(handle); }
    static const OfxPropertySuiteV1& suite();

    void set(std::string_view name, std::initializer_list<Value> values) { values_[std::string(name)] = values; }
    // One by one: a literal 0 is a number here, not a null pointer to text.
    void set(std::string_view name, int value) { set(name, {Value(value)}); }
    void set(std::string_view name, double value) { set(name, {Value(value)}); }
    void set(std::string_view name, void* value) { set(name, {Value(value)}); }
    void set(std::string_view name, const char* value) { set(name, {Value(std::string(value))}); }
    void setEmpty(std::string_view name) { values_[std::string(name)].clear(); }

    int count(std::string_view name) const;
    double number(std::string_view name, int index = 0, double otherwise = 0.0) const;
    int integer(std::string_view name, int index = 0, int otherwise = 0) const;
    std::string text(std::string_view name, int index = 0) const;
    void* pointer(std::string_view name) const;
    bool holds(std::string_view name, std::string_view value) const;

    // For the suite.
    OfxStatus write(const char* name, int index, Value value);
    template <typename T>
    OfxStatus read(const char* name, int index, T* value) const;
    OfxStatus clear(const char* name);

private:
    const std::vector<Value>* find(std::string_view name) const;

    std::map<std::string, std::vector<Value>, std::less<>> values_;
};
