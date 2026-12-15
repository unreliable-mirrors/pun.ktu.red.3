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

void set_error(std::string* error, std::string message)
{
    if (error != nullptr)
        *error = std::move(message);
}

class OrtModel final : public Model {
public:
    OrtModel(Ort::Session session, bool speaker, bool lengths, bool scales, bool durations)
        : session_(std::move(session)), speaker_(speaker), lengths_(lengths), scales_(scales), durations_(durations)
    {
    }

    bool durations() const noexcept override { return durations_; }

    std::optional<Spoken> run(std::span<const std::int64_t> ids, float noise_scale, float length_scale,
                              float noise_w, std::int64_t speaker, std::string* error) override
    {
        try {
            const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            std::vector<std::int64_t> input(ids.begin(), ids.end());
            std::int64_t length = static_cast<std::int64_t>(input.size());
            float scale[3] = {noise_scale, length_scale, noise_w};
            std::int64_t sid = speaker;
            const std::int64_t input_shape[2] = {1, length};
            const std::int64_t one[1] = {1};
            const std::int64_t three[1] = {3};
            std::vector<Ort::Value> values;
            std::vector<const char*> names;
            values.push_back(Ort::Value::CreateTensor<std::int64_t>(memory, input.data(), input.size(), input_shape, 2));
            names.push_back("input");
            if (lengths_) {
                values.push_back(Ort::Value::CreateTensor<std::int64_t>(memory, &length, 1, one, 1));
                names.push_back("input_lengths");
            }
            if (scales_) {
                values.push_back(Ort::Value::CreateTensor<float>(memory, scale, 3, three, 1));
                names.push_back("scales");
            }
            if (speaker_) {
                values.push_back(Ort::Value::CreateTensor<std::int64_t>(memory, &sid, 1, one, 1));
                names.push_back("sid");
            }
            const char* outputs[2] = {"output", duration_tensor};
            auto out = session_.Run(Ort::RunOptions{nullptr}, names.data(), values.data(), values.size(), outputs,
                                    durations_ ? 2 : 1);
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
            if (durations_)
                if (auto frames = floats(1); frames && frames->size() == ids.size())
                    spoken.frames = std::move(*frames);
            return spoken;
        } catch (const std::exception& e) {
            set_error(error, std::string("the voice's model failed: ") + e.what());
            return std::nullopt;
        }
    }

private:
    Ort::Session session_;
    bool speaker_;
    bool lengths_;
    bool scales_;
    bool durations_;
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
            return fail("the voice's model isn't there: " + file.filename().string());
        const auto data = read_file(file);
        if (!data)
            return fail("the voice's model doesn't read: " + file.filename().string());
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
        bool input = false;
        bool speaker = false;
        bool lengths = false;
        bool scales = false;
        Ort::AllocatorWithDefaultOptions allocator;
        for (std::size_t i = 0; i < session.GetInputCount(); ++i) {
            const auto name = session.GetInputNameAllocated(i, allocator);
            const std::string_view n = name.get();
            input = input || n == "input";
            speaker = speaker || n == "sid";
            lengths = lengths || n == "input_lengths";
            scales = scales || n == "scales";
        }
        bool output = false;
        bool frames = false;
        for (std::size_t i = 0; i < session.GetOutputCount(); ++i) {
            const auto name = session.GetOutputNameAllocated(i, allocator);
            output = output || std::string_view(name.get()) == "output";
            frames = frames || std::string_view(name.get()) == duration_tensor;
        }
        if (!input || !output)
            return fail("not a Piper voice's model (no input or output): " + file.filename().string());
        return std::make_unique<OrtModel>(std::move(session), speaker, lengths, scales, frames);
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
