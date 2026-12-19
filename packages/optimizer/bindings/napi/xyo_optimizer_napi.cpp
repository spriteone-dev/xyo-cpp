// Node-API (N-API) binding for @spriteone-dev/xyo-optimizer.
// Built without C++ exceptions or RTTI (-fno-exceptions -fno-rtti).
#include "xyo_optimizer/sb3_minify.hpp"
#include "xyo_optimizer/sb3_rewrite.hpp"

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

void readInt(napi_env env, napi_value obj, const char* key, int& dst) {
    napi_value v = nullptr;
    if (!getProp(env, obj, key, &v)) return;
    int32_t i = dst;
    if (napi_get_value_int32(env, v, &i) == napi_ok) dst = i;
}

void readSize(napi_env env, napi_value obj, const char* key, size_t& dst) {
    napi_value v = nullptr;
    if (!getProp(env, obj, key, &v)) return;
    double d = 0.0;
    if (napi_get_value_double(env, v, &d) == napi_ok && d >= 0.0) {
        dst = static_cast<size_t>(d);
    }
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

bool readByteSlice(napi_env env, napi_value v, const uint8_t*& ptr, size_t& len) {
    bool isTypedArray = false;
    bool isBuffer = false;
    napi_is_typedarray(env, v, &isTypedArray);
    napi_is_buffer(env, v, &isBuffer);
    if (isBuffer) {
        void* bufData = nullptr;
        if (napi_get_buffer_info(env, v, &bufData, &len) != napi_ok) return false;
        ptr = static_cast<const uint8_t*>(bufData);
        return true;
    }
    if (isTypedArray) {
        napi_typedarray_type type;
        size_t byteLength = 0;
        void* data = nullptr;
        napi_value ab = nullptr;
        size_t offset = 0;
        if (napi_get_typedarray_info(env, v, &type, &byteLength, &data, &ab, &offset) != napi_ok ||
            type != napi_uint8_array) {
            return false;
        }
        ptr = static_cast<const uint8_t*>(data);
        len = byteLength;
        return true;
    }
    return false;
}

napi_value makeUint8Array(napi_env env, const std::vector<uint8_t>& bytes) {
    void* copyPtr = nullptr;
    napi_value ab = nullptr;
    napi_create_arraybuffer(env, bytes.size(), &copyPtr, &ab);
    if (!bytes.empty() && copyPtr) {
        std::memcpy(copyPtr, bytes.data(), bytes.size());
    }
    napi_value u8 = nullptr;
    napi_create_typedarray(env, napi_uint8_array, bytes.size(), ab, 0, &u8);
    return u8;
}

xyo::optimizer::Sb3RewriteOptions parseRewriteOptions(
    napi_env env, napi_value obj, xyo::optimizer::Sb3RewriteOptions opt) {
    if (isUndefinedOrNull(env, obj)) return opt;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, obj, &t) != napi_ok || t != napi_object) return opt;

    readBool(env, obj, "warp", opt.warp);
    readSize(env, obj, "warpMinBlocks", opt.warpMinBlocks);
    readBool(env, obj, "inlineTemps", opt.inlineTemps);
    readBool(env, obj, "inlineProcedures", opt.inlineProcedures);
    readBool(env, obj, "unrollLoops", opt.unrollLoops);
    readBool(env, obj, "foldConstants", opt.foldConstants);
    readBool(env, obj, "optimizeRecurrences", opt.optimizeRecurrences);
    readSize(env, obj, "unrollLimit", opt.unrollLimit);
    readSize(env, obj, "unrollBodyLimit", opt.unrollBodyLimit);
    readBool(env, obj, "unrollNonWarp", opt.unrollNonWarp);
    readSize(env, obj, "inlineLimitBlocks", opt.inlineLimitBlocks);
    readSize(env, obj, "maxBlocks", opt.maxBlocks);
    readBool(env, obj, "minify", opt.minify);
    readBool(env, obj, "minifyAggressive", opt.minifyAggressive);
    return opt;
}

xyo::optimizer::Sb3MinifyOptions parseMinifyOptions(napi_env env, napi_value obj) {
    xyo::optimizer::Sb3MinifyOptions opt;
    if (isUndefinedOrNull(env, obj)) return opt;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, obj, &t) != napi_ok || t != napi_object) return opt;

    readBool(env, obj, "compress", opt.compress);
    readInt(env, obj, "level", opt.level);
    readBool(env, obj, "compactIds", opt.compactIds);
    readBool(env, obj, "dropUnusedAssets", opt.dropUnusedAssets);
    readBool(env, obj, "dropOrphanBlocks", opt.dropOrphanBlocks);
    readBool(env, obj, "dropUnusedVariables", opt.dropUnusedVariables);
    readBool(env, obj, "stripComments", opt.stripComments);
    return opt;
}

napi_value buildRewriteStats(napi_env env, const xyo::optimizer::Sb3RewriteStats& s) {
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    setSizeProp(env, obj, "procsScanned", s.procsScanned);
    setSizeProp(env, obj, "procsWarped", s.procsWarped);
    setSizeProp(env, obj, "procsInlined", s.procsInlined);
    setSizeProp(env, obj, "loopsUnrolled", s.loopsUnrolled);
    setSizeProp(env, obj, "foldOps", s.foldOps);
    setSizeProp(env, obj, "recurrencesOptimized", s.recurrencesOptimized);
    setSizeProp(env, obj, "tempsInlined", s.tempsInlined);
    setSizeProp(env, obj, "blocksBefore", s.blocksBefore);
    setSizeProp(env, obj, "blocksAfter", s.blocksAfter);
    setSizeProp(env, obj, "projectJsonIn", s.projectJsonIn);
    setSizeProp(env, obj, "projectJsonOut", s.projectJsonOut);
    setSizeProp(env, obj, "outputBytes", s.outputBytes);

    napi_value logArr = nullptr;
    napi_create_array_with_length(env, s.log.size(), &logArr);
    for (size_t i = 0; i < s.log.size(); ++i) {
        napi_value sv = nullptr;
        napi_create_string_utf8(env, s.log[i].data(), s.log[i].size(), &sv);
        napi_set_element(env, logArr, static_cast<uint32_t>(i), sv);
    }
    napi_set_named_property(env, obj, "log", logArr);
    return obj;
}

napi_value buildMinifyStats(napi_env env, const xyo::optimizer::Sb3MinifyStats& s) {
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    setSizeProp(env, obj, "inputBytes", s.inputBytes);
    setSizeProp(env, obj, "outputBytes", s.outputBytes);
    setSizeProp(env, obj, "projectJsonIn", s.projectJsonIn);
    setSizeProp(env, obj, "projectJsonOut", s.projectJsonOut);
    setSizeProp(env, obj, "blocksBefore", s.blocksBefore);
    setSizeProp(env, obj, "blocksAfter", s.blocksAfter);
    setSizeProp(env, obj, "commentsBefore", s.commentsBefore);
    setSizeProp(env, obj, "commentsAfter", s.commentsAfter);
    setSizeProp(env, obj, "variablesBefore", s.variablesBefore);
    setSizeProp(env, obj, "variablesAfter", s.variablesAfter);
    setSizeProp(env, obj, "assetsBefore", s.assetsBefore);
    setSizeProp(env, obj, "assetsAfter", s.assetsAfter);
    setSizeProp(env, obj, "assetsDropped", s.assetsDropped);
    setSizeProp(env, obj, "assetsDeduped", s.assetsDeduped);
    setSizeProp(env, obj, "zipCompressed", s.zipCompressed);
    setSizeProp(env, obj, "zipStored", s.zipStored);
    return obj;
}

napi_value runRewrite(napi_env env, napi_callback_info info, bool optimizePreset) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_type_error(env, nullptr, "Expected (data, options?)");
        return nullptr;
    }

    const uint8_t* ptr = nullptr;
    size_t len = 0;
    if (!readByteSlice(env, argv[0], ptr, len)) {
        napi_throw_type_error(env, nullptr, "data must be a Uint8Array or Buffer");
        return nullptr;
    }

    auto base = optimizePreset ? xyo::optimizer::defaultOptimizeOptions()
                               : xyo::optimizer::Sb3RewriteOptions{};
    auto opts = parseRewriteOptions(env, argc >= 2 ? argv[1] : nullptr, base);
    auto res = xyo::optimizer::rewriteSb3(ptr, len, opts);

    napi_value out = nullptr;
    napi_create_object(env, &out);
    setBoolProp(env, out, "ok", res.ok);
    setStrProp(env, out, "error", res.error);
    napi_set_named_property(env, out, "data", makeUint8Array(env, res.data));
    napi_set_named_property(env, out, "stats", buildRewriteStats(env, res.stats));
    return out;
}

napi_value napiRewriteSb3(napi_env env, napi_callback_info info) {
    return runRewrite(env, info, false);
}

napi_value napiOptimizeSb3(napi_env env, napi_callback_info info) {
    return runRewrite(env, info, true);
}

napi_value napiMinifySb3(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_type_error(env, nullptr, "minifySb3 expects (data, options?)");
        return nullptr;
    }

    const uint8_t* ptr = nullptr;
    size_t len = 0;
    if (!readByteSlice(env, argv[0], ptr, len)) {
        napi_throw_type_error(env, nullptr, "data must be a Uint8Array or Buffer");
        return nullptr;
    }

    auto opts = parseMinifyOptions(env, argc >= 2 ? argv[1] : nullptr);
    auto res = xyo::optimizer::minifySb3(ptr, len, opts);

    napi_value out = nullptr;
    napi_create_object(env, &out);
    setBoolProp(env, out, "ok", res.ok);
    setStrProp(env, out, "error", res.error);
    napi_set_named_property(env, out, "data", makeUint8Array(env, res.data));
    napi_set_named_property(env, out, "stats", buildMinifyStats(env, res.stats));
    return out;
}

napi_value initModule(napi_env env, napi_value exports) {
    napi_property_descriptor props[] = {
        {"rewriteSb3", nullptr, napiRewriteSb3, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"optimizeSb3", nullptr, napiOptimizeSb3, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"minifySb3", nullptr, napiMinifySb3, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props);
    return exports;
}

} // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, initModule)
