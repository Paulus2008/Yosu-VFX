#include "OfxProperties.h"

#include <algorithm>
#include <type_traits>

const std::vector<OfxProperties::Value>* OfxProperties::find(std::string_view name) const {
    const auto found = values_.find(name);
    return found == values_.end() ? nullptr : &found->second;
}

int OfxProperties::count(std::string_view name) const {
    const std::vector<Value>* values = find(name);
    return values ? static_cast<int>(values->size()) : 0;
}

double OfxProperties::number(std::string_view name, int index, double otherwise) const {
    double value = 0.0;
    return read(std::string(name).c_str(), index, &value) == kOfxStatOK ? value : otherwise;
}

int OfxProperties::integer(std::string_view name, int index, int otherwise) const {
    int value = 0;
    return read(std::string(name).c_str(), index, &value) == kOfxStatOK ? value : otherwise;
}

std::string OfxProperties::text(std::string_view name, int index) const {
    char* value = nullptr;
    return read(std::string(name).c_str(), index, &value) == kOfxStatOK && value ? std::string(value) : std::string();
}

void* OfxProperties::pointer(std::string_view name) const {
    void* value = nullptr;
    return read(std::string(name).c_str(), 0, &value) == kOfxStatOK ? value : nullptr;
}

bool OfxProperties::holds(std::string_view name, std::string_view value) const {
    const std::vector<Value>* values = find(name);
    return values && std::any_of(values->begin(), values->end(), [value](const Value& each) {
        const auto* text = std::get_if<std::string>(&each);
        return text && *text == value;
    });
}

OfxStatus OfxProperties::write(const char* name, int index, Value value) {
    constexpr int Most = 1 << 16; // a plugin with a wild index
    if (!name || index < 0 || index >= Most) {
        return kOfxStatErrBadIndex;
    }
    // Names nobody asks for are kept too: plugins set those of other hosts.
    std::vector<Value>& values = values_[name];
    if (static_cast<std::size_t>(index) >= values.size()) {
        values.resize(static_cast<std::size_t>(index) + 1, value);
    }
    values[static_cast<std::size_t>(index)] = std::move(value);
    return kOfxStatOK;
}

template <typename T>
OfxStatus OfxProperties::read(const char* name, int index, T* value) const {
    const std::vector<Value>* values = name ? find(name) : nullptr;
    if (!values) {
        return kOfxStatErrUnknown;
    }
    if (index < 0 || static_cast<std::size_t>(index) >= values->size()) {
        return kOfxStatErrBadIndex;
    }
    const Value& found = (*values)[static_cast<std::size_t>(index)];
    if constexpr (std::is_same_v<T, char*>) {
        const auto* text = std::get_if<std::string>(&found);
        *value = text ? const_cast<char*>(text->c_str()) : nullptr;
        return text ? kOfxStatOK : kOfxStatErrValue;
    } else if constexpr (std::is_same_v<T, void*>) {
        void* const* pointer = std::get_if<void*>(&found);
        *value = pointer ? *pointer : nullptr;
        return pointer ? kOfxStatOK : kOfxStatErrValue;
    } else {
        // Whole numbers and others stand for each other.
        if (const int* whole = std::get_if<int>(&found)) {
            *value = static_cast<T>(*whole);
            return kOfxStatOK;
        }
        if (const double* number = std::get_if<double>(&found)) {
            *value = static_cast<T>(*number);
            return kOfxStatOK;
        }
        return kOfxStatErrValue;
    }
}

template OfxStatus OfxProperties::read(const char*, int, char**) const;
template OfxStatus OfxProperties::read(const char*, int, void**) const;
template OfxStatus OfxProperties::read(const char*, int, double*) const;
template OfxStatus OfxProperties::read(const char*, int, int*) const;

OfxStatus OfxProperties::clear(const char* name) {
    const auto found = name ? values_.find(std::string_view(name)) : values_.end();
    if (found == values_.end()) {
        return kOfxStatErrUnknown;
    }
    found->second.clear();
    return kOfxStatOK;
}

namespace {

template <typename T>
OfxProperties::Value valueOf(T value) {
    if constexpr (std::is_same_v<T, const char*>) {
        return std::string(value ? value : "");
    } else {
        return OfxProperties::Value(value);
    }
}

template <typename T>
OfxStatus setOne(OfxPropertySetHandle set, const char* name, int index, T value) {
    return set ? OfxProperties::of(set)->write(name, index, valueOf(value)) : kOfxStatErrBadHandle;
}

template <typename T, typename Array>
OfxStatus setMany(OfxPropertySetHandle set, const char* name, int count, Array values) {
    if (!set) {
        return kOfxStatErrBadHandle;
    }
    for (int index = 0; index < count; ++index) {
        if (const OfxStatus status = setOne<T>(set, name, index, values[index]); status != kOfxStatOK) {
            return status;
        }
    }
    return kOfxStatOK;
}

template <typename T>
OfxStatus getOne(OfxPropertySetHandle set, const char* name, int index, T* value) {
    return set && value ? OfxProperties::of(set)->read(name, index, value) : kOfxStatErrBadHandle;
}

template <typename T>
OfxStatus getMany(OfxPropertySetHandle set, const char* name, int count, T* values) {
    for (int index = 0; index < count; ++index) {
        if (const OfxStatus status = getOne(set, name, index, values ? values + index : nullptr); status != kOfxStatOK) {
            return status;
        }
    }
    return kOfxStatOK;
}

} // namespace

const OfxPropertySuiteV1& OfxProperties::suite() {
    static const OfxPropertySuiteV1 suite = [] {
        OfxPropertySuiteV1 made{};
        made.propSetPointer = [](OfxPropertySetHandle set, const char* name, int index, void* value) { return setOne(set, name, index, value); };
        made.propSetString = [](OfxPropertySetHandle set, const char* name, int index, const char* value) { return setOne(set, name, index, value); };
        made.propSetDouble = [](OfxPropertySetHandle set, const char* name, int index, double value) { return setOne(set, name, index, value); };
        made.propSetInt = [](OfxPropertySetHandle set, const char* name, int index, int value) { return setOne(set, name, index, value); };
        made.propSetPointerN = [](OfxPropertySetHandle set, const char* name, int count, void* const* values) { return setMany<void*>(set, name, count, values); };
        made.propSetStringN = [](OfxPropertySetHandle set, const char* name, int count, const char* const* values) { return setMany<const char*>(set, name, count, values); };
        made.propSetDoubleN = [](OfxPropertySetHandle set, const char* name, int count, const double* values) { return setMany<double>(set, name, count, values); };
        made.propSetIntN = [](OfxPropertySetHandle set, const char* name, int count, const int* values) { return setMany<int>(set, name, count, values); };
        made.propGetPointer = getOne<void*>;
        made.propGetString = getOne<char*>;
        made.propGetDouble = getOne<double>;
        made.propGetInt = getOne<int>;
        made.propGetPointerN = getMany<void*>;
        made.propGetStringN = getMany<char*>;
        made.propGetDoubleN = getMany<double>;
        made.propGetIntN = getMany<int>;
        made.propReset = [](OfxPropertySetHandle set, const char* name) { return set ? of(set)->clear(name) : kOfxStatErrBadHandle; };
        made.propGetDimension = [](OfxPropertySetHandle set, const char* name, int* count) {
            if (!set || !name || !count) {
                return kOfxStatErrBadHandle;
            }
            *count = of(set)->count(name);
            return of(set)->find(name) ? kOfxStatOK : kOfxStatErrUnknown;
        };
        return made;
    }();
    return suite;
}
