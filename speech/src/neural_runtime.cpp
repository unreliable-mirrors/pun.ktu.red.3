// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// ONNX Runtime, loaded at run time (issue #348, ADR 0412): the shared library
// beside the program, opened by its full path, and its one exported function,
// OrtGetApiBase. Everything else goes through the table that returns, as
// Microsoft's C++ API does with ORT_API_MANUAL_INIT. The library is never
// unloaded, and the environment is never destroyed: the program's end takes
// them, so nothing of the runtime runs while the process shuts down.

#include "neural.hpp"

#if PUN_NEURAL_RUNTIME
 #define ORT_API_MANUAL_INIT
 #include <onnxruntime_cxx_api.h>
 #undef ORT_API_MANUAL_INIT
 #ifdef _WIN32
  #ifndef NOMINMAX
   #define NOMINMAX
  #endif
  #ifndef WIN32_LEAN_AND_MEAN
   #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
 #else
  #include <dlfcn.h>
 #endif
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <thread>

namespace pun::speech {

namespace {

#if PUN_NEURAL_RUNTIME
std::mutex runtime_mutex;
std::atomic<bool> loaded{false};
Ort::Env* environment = nullptr; // never destroyed: see above

std::filesystem::path from_utf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
#endif

} // namespace

const char* neural_runtime_file() noexcept
{
#if !PUN_NEURAL_RUNTIME
    return "";
#elif defined(_WIN32)
    return "onnxruntime.dll";
#elif defined(__APPLE__)
    return "libonnxruntime.1.32.0.dylib";
#else
    return "libonnxruntime.so.1.32.0";
#endif
}

bool load_neural_runtime(const std::string& library, std::string* error)
{
    const auto fail = [&](std::string message) {
        if (error != nullptr)
            *error = std::move(message);
        return false;
    };
#if !PUN_NEURAL_RUNTIME
    (void)library;
    return fail("this build has no NEURAL voices");
#else
    try {
        const std::lock_guard lock(runtime_mutex);
        if (loaded)
            return true;
        const std::filesystem::path file = from_utf8(library);
        using GetApiBase = const OrtApiBase*(ORT_API_CALL*)();
        GetApiBase get = nullptr;
 #ifdef _WIN32
        // Its full path, and its own folder first for what it needs: never
        // the older onnxruntime.dll Windows has in System32.
        HMODULE module = LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module == nullptr)
            return fail("ONNX Runtime isn't there or doesn't load (" + std::to_string(GetLastError()) + "): " + library);
        get = reinterpret_cast<GetApiBase>(reinterpret_cast<void*>(GetProcAddress(module, "OrtGetApiBase")));
 #else
        void* module = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (module == nullptr) {
            const char* why = dlerror();
            return fail(std::string("ONNX Runtime isn't there or doesn't load: ") + (why != nullptr ? why : library));
        }
        get = reinterpret_cast<GetApiBase>(dlsym(module, "OrtGetApiBase"));
 #endif
        if (get == nullptr)
            return fail("not ONNX Runtime (no OrtGetApiBase): " + library);
        const OrtApiBase* base = get();
        const OrtApi* api = base != nullptr ? base->GetApi(ORT_API_VERSION) : nullptr;
        if (api == nullptr)
            return fail(std::string("ONNX Runtime ") + (base != nullptr ? base->GetVersionString() : "?")
                        + " is older than this program needs (API " + std::to_string(ORT_API_VERSION) + ")");
        Ort::InitApi(api);
        environment = new Ort::Env(ORT_LOGGING_LEVEL_ERROR, "pun.ktu.red.3");
        loaded = true;
        return true;
    } catch (const std::exception& e) {
        return fail(std::string("ONNX Runtime: ") + e.what());
    }
#endif
}

bool neural_runtime_loaded() noexcept
{
#if PUN_NEURAL_RUNTIME
    return loaded;
#else
    return false;
#endif
}

namespace neural {

#if PUN_NEURAL_RUNTIME

namespace {

// VITS's durations, rounded up to whole frames, in Piper's export.
constexpr const char* duration_tensor = "/Ceil_output_0";

// A file's name as UTF-8 (issue #400): .string() is the ANSI code page's on
// Windows, and throws on a name outside it.
std::string name_of(const std::filesystem::path& file)
{
    const std::u8string s = file.filename().u8string();
    return std::string(s.begin(), s.end());
}

void set_error(std::string* error, std::string message)
{
    if (error != nullptr)
        *error = std::move(message);
}

// One of the model's inputs, as it declares it.
struct InputInfo {
    std::string name;
    ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
    std::vector<std::int64_t> shape; // -1: any
};

class OrtModel final : public Model {
public:
    OrtModel(Ort::Session session, std::vector<InputInfo> inputs, std::string durations_output)
        : session_(std::move(session)), inputs_(std::move(inputs)), durations_output_(std::move(durations_output))
    {
    }

    bool durations() const noexcept override { return !durations_output_.empty(); }

    std::optional<Spoken> run(const ModelInput& in, std::string* error) override
    {
        try {
            const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            const auto length = static_cast<std::int64_t>(in.ids.size());
            std::vector<std::int64_t> ids(in.ids.begin(), in.ids.end());
            std::int64_t lengths[1] = {length};
            float scales[3] = {in.noise_scale, in.length_scale, in.noise_w};
            std::int64_t sid[1] = {in.speaker};
            std::int64_t lid[1] = {in.language};
            std::vector<std::int64_t> prosody(static_cast<std::size_t>(length) * 3, 0);
            if (in.prosody.size() == prosody.size())
                std::ranges::copy(in.prosody, prosody.begin());
            // Zeros for the inputs not known here, each its own buffer.
            std::vector<std::vector<std::byte>> zeros;

            std::vector<Ort::Value> values;
            std::vector<const char*> names;
            for (const InputInfo& input : inputs_) {
                const std::string_view n = input.name;
                const auto tensor = [&]<typename T>(T* data, std::size_t count, std::initializer_list<std::int64_t> shape) {
                    values.push_back(Ort::Value::CreateTensor<T>(memory, data, count, shape.begin(), shape.size()));
                };
                if (n == "input") {
                    tensor(ids.data(), ids.size(), {1, length});
                } else if (n == "input_lengths") {
                    tensor(lengths, 1, {1});
                } else if (n == "scales") {
                    tensor(scales, 3, {3});
                } else if (n == "sid") {
                    tensor(sid, 1, {1});
                } else if (n == "lid") {
                    tensor(lid, 1, {1});
                } else if (n == "prosody_features") {
                    tensor(prosody.data(), prosody.size(), {1, length, 3});
                } else {
                    // Declared, not known: zeros of its type, its free sizes 1
                    // (piper-plus's speaker_embedding [1, 192], its mask off).
                    std::vector<std::int64_t> shape = input.shape;
                    std::size_t count = 1;
                    for (auto& d : shape) {
                        d = d > 0 ? d : 1;
                        count *= static_cast<std::size_t>(d);
                    }
                    std::size_t size = 0;
                    switch (input.type) {
                    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT: size = sizeof(float); break;
                    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64: size = sizeof(std::int64_t); break;
                    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32: size = sizeof(std::int32_t); break;
                    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL: size = sizeof(bool); break;
                    default: break;
                    }
                    if (size == 0 || count > (std::size_t{1} << 24)) {
                        set_error(error, "the voice's model needs an input this program doesn't know: " + input.name);
                        return std::nullopt;
                    }
                    auto& buffer = zeros.emplace_back(count * size, std::byte{0});
                    values.push_back(Ort::Value::CreateTensor(memory, buffer.data(), buffer.size(), shape.data(),
                                                              shape.size(), input.type));
                }
                names.push_back(input.name.c_str());
            }
            const char* outputs[2] = {"output", durations_output_.c_str()};
            auto out = session_.Run(Ort::RunOptions{nullptr}, names.data(), values.data(), values.size(), outputs,
                                    durations() ? 2 : 1);
            const auto floats = [&](std::size_t i) -> std::optional<std::vector<float>> {
                if (i >= out.size() || !out[i].IsTensor())
                    return std::nullopt;
                const auto info = out[i].GetTensorTypeAndShapeInfo();
                if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
                    return std::nullopt;
                const float* data = out[i].GetTensorData<float>();
                return std::vector<float>(data, data + info.GetElementCount());
            };
            Spoken spoken;
            auto audio = floats(0);
            if (!audio) {
                set_error(error, "the voice's model gave no audio");
                return std::nullopt;
            }
            spoken.audio = std::move(*audio);
            if (durations())
                if (auto frames = floats(1); frames && frames->size() == in.ids.size()) {
                    // piper-plus's "durations" are VITS's before rounding up:
                    // whole frames, as the decoder makes them.
                    if (durations_output_ != duration_tensor)
                        for (float& f : *frames)
                            f = std::ceil(f);
                    spoken.frames = std::move(*frames);
                }
            return spoken;
        } catch (const std::exception& e) {
            set_error(error, std::string("the voice's model failed: ") + e.what());
            return std::nullopt;
        }
    }

private:
    Ort::Session session_;
    std::vector<InputInfo> inputs_;
    std::string durations_output_; // "" without
};

std::optional<std::string> read_file(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::string data;
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > (std::uint64_t{1} << 31))
        return std::nullopt; // a protobuf is at most 2 GB
    data.resize(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!in.read(data.data(), size))
        return std::nullopt;
    return data;
}

} // namespace

std::unique_ptr<Model> open_model(const std::filesystem::path& file, std::string* error, bool durations)
{
    const auto fail = [&](std::string message) -> std::unique_ptr<Model> {
        set_error(error, std::move(message));
        return nullptr;
    };
    if (!neural_runtime_loaded())
        return fail("no NEURAL voices here: ONNX Runtime isn't loaded");
    try {
        std::error_code e;
        if (!std::filesystem::is_regular_file(file, e))
            return fail("the voice's model isn't there: " + name_of(file));
        const auto data = read_file(file);
        if (!data)
            return fail("the voice's model doesn't read: " + name_of(file));
        // With the durations as an output, if the model has them.
        std::optional<std::string> patched = durations ? with_output(*data, duration_tensor) : std::nullopt;
        const std::string& model = patched ? *patched : *data;

        Ort::SessionOptions options;
        // A worker thread of its own beside the audio: a few cores, and they
        // sleep when there is nothing to do rather than spin.
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        options.SetIntraOpNumThreads(static_cast<int>(std::clamp(cores / 4u, 1u, 4u)));
        options.SetInterOpNumThreads(1);
        options.AddConfigEntry("session.intra_op.allow_spinning", "0");
        options.AddConfigEntry("session.inter_op.allow_spinning", "0");
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        Ort::Session session(*environment, model.data(), model.size(), options);
        std::vector<InputInfo> inputs;
        bool input = false;
        Ort::AllocatorWithDefaultOptions allocator;
        for (std::size_t i = 0; i < session.GetInputCount(); ++i) {
            const auto name = session.GetInputNameAllocated(i, allocator);
            InputInfo info;
            info.name = name.get();
            const auto type = session.GetInputTypeInfo(i);
            if (type.GetONNXType() == ONNX_TYPE_TENSOR) {
                const auto tensor = type.GetTensorTypeAndShapeInfo();
                info.type = tensor.GetElementType();
                info.shape = tensor.GetShape();
            }
            input = input || info.name == "input";
            inputs.push_back(std::move(info));
        }
        bool output = false;
        std::string durations_output;
        for (std::size_t i = 0; i < session.GetOutputCount(); ++i) {
            const auto name = session.GetOutputNameAllocated(i, allocator);
            const std::string_view n = name.get();
            output = output || n == "output";
            // The rounded-up durations patched in (Piper's export, and
            // piper-plus's, which has them), else piper-plus's "durations".
            if (durations && n == "durations")
                durations_output = n;
            else if (durations && n == duration_tensor && durations_output.empty())
                durations_output = n;
        }
        if (!input || !output)
            return fail("not a Piper voice's model (no input or output): " + name_of(file));
        return std::make_unique<OrtModel>(std::move(session), std::move(inputs), std::move(durations_output));
    } catch (const std::exception& e) {
        return fail(std::string("the voice's model doesn't load: ") + e.what());
    }
}

#else

std::unique_ptr<Model> open_model(const std::filesystem::path&, std::string* error, bool)
{
    if (error != nullptr)
        *error = "this build has no NEURAL voices";
    return nullptr;
}


#endif

} // namespace neural
} // namespace pun::speech
