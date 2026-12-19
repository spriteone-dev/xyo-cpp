// Node-API (N-API) binding for @spriteone-dev/xyo-fmt.
// Built without C++ exceptions or RTTI (-fno-exceptions -fno-rtti).
#include "xyo_fmt/sb3_format.hpp"

#include <node_api.h>

#include <cstring>
#include <string>

namespace {

bool isUndefinedOrNull(napi_env env, napi_value v) {
    if (!v) return true;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, v, &t) != napi_ok) return true;
    return t == napi_undefined || t == napi_null;
}

bool getProp(napi_env env, napi_value obj, const char* key, napi_value* out) {
    bool has = false;
    if (napi_has_named_property(env, obj, key, &has) != napi_ok || !has) return false;
    if (napi_get_named_property(env, obj, key, out) != napi_ok) return false;
    return !isUndefinedOrNull(env, *out);
}

void readBool(napi_env env, napi_value obj, const char* key, bool& dst) {
    napi_value v = nullptr;
    if (!getProp(env, obj, key, &v)) return;
    bool b = dst;
    if (napi_get_value_bool(env, v, &b) == napi_ok) dst = b;
}

void readDouble(napi_env env, napi_value obj, const char* key, double& dst) {
    napi_value v = nullptr;
    if (!getProp(env, obj, key, &v)) return;
    double d = dst;
    if (napi_get_value_double(env, v, &d) == napi_ok) dst = d;
}

void readInt(napi_env env, napi_value obj, const char* key, int& dst) {
    napi_value v = nullptr;
    if (!getProp(env, obj, key, &v)) return;
    int32_t i = dst;
    if (napi_get_value_int32(env, v, &i) == napi_ok) dst = i;
}

bool readString(napi_env env, napi_value v, std::string& out) {
    size_t len = 0;
    if (napi_get_value_string_utf8(env, v, nullptr, 0, &len) != napi_ok) return false;
    out.resize(len);
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, v, out.data(), len + 1, &copied) != napi_ok) return false;
    out.resize(copied);
    return true;
}

xyo::fmt::FormatOptions parseOptions(napi_env env, napi_value obj) {
    xyo::fmt::FormatOptions opt;
    if (isUndefinedOrNull(env, obj)) return opt;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, obj, &t) != napi_ok || t != napi_object) return opt;

    napi_value modeVal = nullptr;
    if (getProp(env, obj, "mode", &modeVal)) {
        std::string mode;
        if (readString(env, modeVal, mode)) {
            if (mode == "single-column" || mode == "SingleColumn") {
                opt.mode = xyo::fmt::LayoutMode::SingleColumn;
            } else if (mode == "by-category" || mode == "ByCategory") {
                opt.mode = xyo::fmt::LayoutMode::ByCategory;
            } else {
                opt.mode = xyo::fmt::LayoutMode::Columns;
            }
        }
    }

    readDouble(env, obj, "gridSize", opt.gridSize);
    readDouble(env, obj, "columnGap", opt.columnGap);
    readDouble(env, obj, "rowGap", opt.rowGap);
    readDouble(env, obj, "startX", opt.startX);
    readDouble(env, obj, "startY", opt.startY);
    readDouble(env, obj, "columnOverlapTolerance", opt.columnOverlapTolerance);
    readBool(env, obj, "deleteOrphans", opt.deleteOrphans);
    readBool(env, obj, "deleteUnusedProcedures", opt.deleteUnusedProcedures);
    readBool(env, obj, "shiftAttachedComments", opt.shiftAttachedComments);
    readBool(env, obj, "alignFloatingComments", opt.alignFloatingComments);
    readBool(env, obj, "compress", opt.compress);
    readInt(env, obj, "compressLevel", opt.compressLevel);
    return opt;
}

void setSizeProp(napi_env env, napi_value obj, const char* key, size_t val) {
    napi_value v = nullptr;
    napi_create_double(env, static_cast<double>(val), &v);
    napi_set_named_property(env, obj, key, v);
}

void setBoolProp(napi_env env, napi_value obj, const char* key, bool val) {
    napi_value v = nullptr;
    napi_get_boolean(env, val, &v);
    napi_set_named_property(env, obj, key, v);
}

void setStrProp(napi_env env, napi_value obj, const char* key, const std::string& val) {
    napi_value v = nullptr;
    napi_create_string_utf8(env, val.data(), val.size(), &v);
    napi_set_named_property(env, obj, key, v);
}

napi_value buildStats(napi_env env, const xyo::fmt::FormatStats& s) {
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    setSizeProp(env, obj, "targetsProcessed", s.targetsProcessed);
    setSizeProp(env, obj, "scriptsTotal", s.scriptsTotal);
    setSizeProp(env, obj, "scriptsMoved", s.scriptsMoved);
    setSizeProp(env, obj, "columnsTotal", s.columnsTotal);
    setSizeProp(env, obj, "orphansFound", s.orphansFound);
    setSizeProp(env, obj, "orphansDeleted", s.orphansDeleted);
    setSizeProp(env, obj, "unusedProcsFound", s.unusedProcsFound);
    setSizeProp(env, obj, "unusedProcsDeleted", s.unusedProcsDeleted);
    setSizeProp(env, obj, "commentsShifted", s.commentsShifted);
    setBoolProp(env, obj, "changed", s.changed);

    napi_value targets = nullptr;
    napi_create_array_with_length(env, s.targets.size(), &targets);
    for (size_t i = 0; i < s.targets.size(); ++i) {
        const auto& t = s.targets[i];
        napi_value to = nullptr;
        napi_create_object(env, &to);
        setStrProp(env, to, "targetName", t.targetName);
        setSizeProp(env, to, "scriptsTotal", t.scriptsTotal);
        setSizeProp(env, to, "scriptsMoved", t.scriptsMoved);
        setSizeProp(env, to, "columnsCreated", t.columnsCreated);
        setSizeProp(env, to, "orphansFound", t.orphansFound);
        setSizeProp(env, to, "orphansDeleted", t.orphansDeleted);
        setSizeProp(env, to, "unusedProcsFound", t.unusedProcsFound);
        setSizeProp(env, to, "unusedProcsDeleted", t.unusedProcsDeleted);
        setSizeProp(env, to, "commentsShifted", t.commentsShifted);
        napi_set_element(env, targets, static_cast<uint32_t>(i), to);
    }
    napi_set_named_property(env, obj, "targets", targets);
    return obj;
}

napi_value napiFormatProjectJson(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_type_error(env, nullptr, "formatProjectJson expects (jsonText, options?)");
        return nullptr;
    }

    std::string input;
    if (!readString(env, argv[0], input)) {
        napi_throw_type_error(env, nullptr, "jsonText must be a string");
        return nullptr;
    }

    auto opts = parseOptions(env, argc >= 2 ? argv[1] : nullptr);
    auto res = xyo::fmt::formatProjectJson(input, opts);

    napi_value out = nullptr;
    napi_create_object(env, &out);
    setBoolProp(env, out, "ok", res.ok);
    setStrProp(env, out, "error", res.error);
    setStrProp(env, out, "json", res.json);
    napi_set_named_property(env, out, "stats", buildStats(env, res.stats));
    return out;
}

napi_value napiFormatSb3(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_type_error(env, nullptr, "formatSb3 expects (data, options?)");
        return nullptr;
    }

    bool isTypedArray = false;
    bool isBuffer = false;
    napi_is_typedarray(env, argv[0], &isTypedArray);
    napi_is_buffer(env, argv[0], &isBuffer);

    const uint8_t* ptr = nullptr;
    size_t len = 0;
    if (isBuffer) {
        void* bufData = nullptr;
        if (napi_get_buffer_info(env, argv[0], &bufData, &len) != napi_ok) {
            napi_throw_type_error(env, nullptr, "Failed to read Buffer");
            return nullptr;
        }
        ptr = static_cast<const uint8_t*>(bufData);
    } else if (isTypedArray) {
        napi_typedarray_type type;
        size_t byteLength = 0;
        void* data = nullptr;
        napi_value arraybuf = nullptr;
        size_t byteOffset = 0;
        if (napi_get_typedarray_info(env, argv[0], &type, &byteLength, &data, &arraybuf, &byteOffset) != napi_ok ||
            type != napi_uint8_array) {
            napi_throw_type_error(env, nullptr, "data must be a Uint8Array or Buffer");
            return nullptr;
        }
        ptr = static_cast<const uint8_t*>(data);
        len = byteLength;
    } else {
        napi_throw_type_error(env, nullptr, "data must be a Uint8Array or Buffer");
        return nullptr;
    }

    auto opts = parseOptions(env, argc >= 2 ? argv[1] : nullptr);
    auto res = xyo::fmt::formatSb3(ptr, len, opts);

    napi_value out = nullptr;
    napi_create_object(env, &out);
    setBoolProp(env, out, "ok", res.ok);
    setStrProp(env, out, "error", res.error);

    void* copyPtr = nullptr;
    napi_value ab = nullptr;
    napi_create_arraybuffer(env, res.data.size(), &copyPtr, &ab);
    if (!res.data.empty() && copyPtr) {
        std::memcpy(copyPtr, res.data.data(), res.data.size());
    }
    napi_value u8 = nullptr;
    napi_create_typedarray(env, napi_uint8_array, res.data.size(), ab, 0, &u8);
    napi_set_named_property(env, out, "data", u8);
    napi_set_named_property(env, out, "stats", buildStats(env, res.stats));
    return out;
}

napi_value initModule(napi_env env, napi_value exports) {
    napi_property_descriptor props[] = {
        {"formatProjectJson", nullptr, napiFormatProjectJson, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"formatSb3", nullptr, napiFormatSb3, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props);
    return exports;
}

} // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, initModule)
