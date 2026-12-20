#include "llama_runner.hpp"

#include <windows.h>

#include <ggml-backend.h>
#include <llama.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace llavon::typo {
namespace {

// Enough for the largest request in one batch unless it is full of text that
// the model spells in bytes.
constexpr std::uint32_t maximum_batch = 2048;

struct ModelDeleter {
    void operator()(llama_model* model) const noexcept { llama_model_free(model); }
};
struct ContextDeleter {
    void operator()(llama_context* context) const noexcept { llama_free(context); }
};

std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

void log_errors(ggml_log_level level, const char* text, void*) {
    if (level == GGML_LOG_LEVEL_ERROR) std::fputs(text, stderr);
}

ggml_backend_dev_t find_device(enum ggml_backend_dev_type type) {
    ggml_backend_dev_t best = nullptr;
    std::size_t best_memory = 0;
    for (std::size_t index = 0; index < ggml_backend_dev_count(); ++index) {
        const auto device = ggml_backend_dev_get(index);
        ggml_backend_dev_props props{};
        ggml_backend_dev_get_props(device, &props);
        if (props.type != type || (best && props.memory_total <= best_memory)) continue;
        best = device;
        best_memory = props.memory_total;
    }
    return best;
}

// ggml keeps its backends for the life of the process, so this happens once.
void load_backends(const std::filesystem::path& directory) {
    static std::mutex mutex;
    static bool loaded = false;
    const std::lock_guard lock(mutex);
    if (loaded) return;
    llama_log_set(log_errors, nullptr);
    // ggml would also load whatever library this variable names. It reads the
    // environment of the shared C runtime, not the one linked into this program.
    using PutEnvironment = int(__cdecl*)(const char*, const char*);
    if (const HMODULE runtime = GetModuleHandleW(L"ucrtbase.dll")) {
        if (const auto put = reinterpret_cast<PutEnvironment>(
                reinterpret_cast<void*>(GetProcAddress(runtime, "_putenv_s")))) {
            put("GGML_BACKEND_PATH", "");
        }
    }
    ggml_backend_load_all_from_path(utf8(std::filesystem::absolute(directory)).c_str());
    if (!find_device(GGML_BACKEND_DEVICE_TYPE_CPU))
        throw std::runtime_error("no usable ggml backend in the libraries directory");
    llama_backend_init();
    loaded = true;
}

Device describe(ggml_backend_dev_t device, bool gpu) {
    ggml_backend_dev_props props{};
    ggml_backend_dev_get_props(device, &props);
    Device result;
    result.name = props.description ? props.description : "";
    result.name.erase(result.name.find_last_not_of(' ') + 1);
    result.id = gpu && props.device_id ? props.device_id : "";
    result.gpu = gpu;
    return result;
}

// Rows usually begin alike. Each distinct beginning becomes one node, which is
// computed once and belongs to the sequences of all its rows.
class PrefixTree {
public:
    struct Node {
        int token = 0;
        std::size_t depth = 0;
        bool output = false;
        std::vector<llama_seq_id> sequences;
        std::vector<std::size_t> children;
    };

    // False, with nothing changed, when there would be too many nodes.
    bool add(const Row& row, llama_seq_id sequence, std::size_t maximum_nodes) {
        std::vector<std::size_t> path;
        path.reserve(row.tokens.size());
        const auto* siblings = &roots_;
        for (const int token : row.tokens) {
            const auto found =
                std::ranges::find(*siblings, token, [this](std::size_t node) { return nodes_[node].token; });
            if (found == siblings->end()) break;
            path.push_back(*found);
            siblings = &nodes_[*found].children;
        }
        if (row.tokens.size() - path.size() > maximum_nodes - nodes_.size()) return false;
        while (path.size() < row.tokens.size()) {
            const auto index = nodes_.size();
            // Parents come first, so positions increase along every sequence.
            nodes_.push_back({row.tokens[path.size()], path.size(), false, {}, {}});
            (path.empty() ? roots_ : nodes_[path.back()].children).push_back(index);
            path.push_back(index);
        }
        for (const auto node : path) nodes_[node].sequences.push_back(sequence);
        for (const auto output : row.outputs) nodes_[path.at(output)].output = true;
        paths_.push_back(std::move(path));
        return true;
    }

    std::vector<Node>& nodes() noexcept { return nodes_; }
    std::size_t rows() const noexcept { return paths_.size(); }
    // The node of a row's token.
    std::size_t node(std::size_t row, std::size_t token) const { return paths_[row][token]; }

private:
    std::vector<Node> nodes_;
    std::vector<std::size_t> roots_;
    std::vector<std::vector<std::size_t>> paths_;
};

}  // namespace

struct LlamaRunner::Impl {
    std::unique_ptr<llama_model, ModelDeleter> model;
    std::unique_ptr<llama_context, ContextDeleter> context;
    ggml_backend_dev_t gpu = nullptr;
    Device device;
    TokenRange output;
    TokenRange head;  // what the context computes: output and some neighbours
    std::size_t maximum_rows = 0;
    std::vector<int> shared;  // what sequence 0 holds
    bool failed = false;      // something went wrong in the backend before

    llama_memory_t memory() const { return llama_get_memory(context.get()); }

    void reset() noexcept {
        failed = true;
        shared.clear();
        llama_memory_clear(memory(), false);
    }

    void decode(std::vector<PrefixTree::Node>& nodes) {
        const auto count = nodes.size();
        if (count == 0 || count > llama_n_batch(context.get())) throw std::length_error("invalid batch size");
        std::vector<llama_token> tokens(count);
        std::vector<llama_pos> positions(count);
        std::vector<std::int32_t> sequence_counts(count);
        std::vector<llama_seq_id*> sequences(count);
        std::vector<std::int8_t> outputs(count);
        for (std::size_t index = 0; index < count; ++index) {
            auto& node = nodes[index];
            tokens[index] = node.token;
            positions[index] = static_cast<llama_pos>(shared.size() + node.depth);
            sequence_counts[index] = static_cast<std::int32_t>(node.sequences.size());
            sequences[index] = node.sequences.data();
            outputs[index] = node.output ? 1 : 0;
        }
        llama_batch batch{};
        batch.n_tokens = static_cast<std::int32_t>(count);
        batch.token = tokens.data();
        batch.pos = positions.data();
        batch.n_seq_id = sequence_counts.data();
        batch.seq_id = sequences.data();
        batch.logits = outputs.data();
        const int result = llama_decode(context.get(), batch);
        llama_synchronize(context.get());
        if (result != 0) throw std::runtime_error("llama_decode failed with " + std::to_string(result));
    }

    void share(std::span<const int> prefix) {
        const auto same = std::ranges::mismatch(shared, prefix).in1 - shared.begin();
        if (static_cast<std::size_t>(same) < shared.size()) {
            if (!llama_memory_seq_rm(memory(), 0, static_cast<llama_pos>(same), -1))
                throw std::runtime_error("llama cannot rewind its cache");
            shared.resize(static_cast<std::size_t>(same));
        }
        if (prefix.size() + maximum_batch > llama_n_ctx_seq(context.get()))
            throw std::length_error("the context exceeds the cache");
        while (shared.size() < prefix.size()) {
            const auto chunk = prefix.subspan(shared.size()).first(
                std::min<std::size_t>(prefix.size() - shared.size(), llama_n_batch(context.get())));
            PrefixTree tree;
            tree.add({{chunk.begin(), chunk.end()}, {}}, 0, chunk.size());
            decode(tree.nodes());
            shared.insert(shared.end(), chunk.begin(), chunk.end());
        }
    }

    void run(std::span<const Row> rows, const Visitor& visit) {
        for (std::size_t first = 0; first < rows.size();) {
            PrefixTree tree;
            while (first + tree.rows() < rows.size() && tree.rows() < maximum_rows) {
                const auto sequence = static_cast<llama_seq_id>(tree.rows() + 1);
                if (!tree.add(rows[first + tree.rows()], sequence, llama_n_batch(context.get()))) break;
            }
            if (tree.rows() == 0) throw std::length_error("a token sequence exceeds the batch size");
            const auto last_sequence = static_cast<llama_seq_id>(tree.rows());
            for (llama_seq_id sequence = 1; sequence <= last_sequence; ++sequence)
                llama_memory_seq_cp(memory(), 0, sequence, -1, -1);
            decode(tree.nodes());
            for (std::size_t row = 0; row < tree.rows(); ++row) {
                const auto& outputs = rows[first + row].outputs;
                for (std::size_t index = 0; index < outputs.size(); ++index) {
                    const auto* logits = llama_get_logits_ith(
                        context.get(), static_cast<std::int32_t>(tree.node(row, outputs[index])));
                    if (!logits) throw std::runtime_error("llama returned no logits");
                    visit(first + row, index, {logits + (output.first - head.first), output.count});
                }
            }
            for (llama_seq_id sequence = 1; sequence <= last_sequence; ++sequence)
                llama_memory_seq_rm(memory(), sequence, -1, -1);
            first += tree.rows();
        }
    }

    ggml_status prepare(std::uint32_t tokens, std::uint32_t outputs, bool full, bool compile,
                        std::size_t& missing) const {
        ggml_backend_graph_prepare_result result{};
        const auto status = llama_prepare_pipelines(context.get(), tokens, outputs, full, compile, &result);
        missing += result.compile_required;
        return status;
    }
};

LlamaRunner::LlamaRunner(const EngineOptions& options, std::size_t vocabulary, TokenRange output,
                         std::size_t maximum_rows)
    : impl_(std::make_unique<Impl>()) {
    if (output.count == 0 || output.first >= vocabulary || output.count > vocabulary - output.first)
        throw std::runtime_error("invalid output token range");
    if (!std::filesystem::is_regular_file(options.model)) throw std::runtime_error("the model file does not exist");
    load_backends(options.libraries);

    auto parameters = llama_model_default_params();
    parameters.use_mmap = false;
    // Always given explicitly: without a list llama would use every GPU.
    std::array<ggml_backend_dev_t, 2> devices{};
    if (!options.cpu_only && llama_supports_gpu_offload()) devices[0] = find_device(GGML_BACKEND_DEVICE_TYPE_GPU);
    parameters.devices = devices.data();
    parameters.n_gpu_layers = 0;
    if (devices[0]) {
        impl_->gpu = devices[0];
        parameters.n_gpu_layers = -1;
        parameters.split_mode = LLAMA_SPLIT_MODE_NONE;
        parameters.main_gpu = 0;
        // Only before the first pipeline of this process; later calls keep the cache in use.
        using Configure = bool (*)(ggml_backend_dev_t, const char*);
        const auto configure = reinterpret_cast<Configure>(ggml_backend_reg_get_proc_address(
            ggml_backend_dev_backend_reg(impl_->gpu), "ggml_backend_vk_set_pipeline_cache_directory"));
        if (configure && !options.pipeline_cache.empty())
            configure(impl_->gpu, utf8(std::filesystem::absolute(options.pipeline_cache)).c_str());
    }
    impl_->device = describe(impl_->gpu ? impl_->gpu : find_device(GGML_BACKEND_DEVICE_TYPE_CPU), impl_->gpu != nullptr);

    impl_->model.reset(llama_model_load_from_file(utf8(std::filesystem::absolute(options.model)).c_str(), parameters));
    if (!impl_->model) throw std::runtime_error("llama cannot load the model on " + impl_->device.name);
    const auto tokens = llama_vocab_n_tokens(llama_model_get_vocab(impl_->model.get()));
    if (tokens <= 0 || static_cast<std::size_t>(tokens) != vocabulary)
        throw std::runtime_error("the model has " + std::to_string(tokens) + " tokens, the tokenizer " +
                                 std::to_string(vocabulary));

    // The CPU backend interleaves quantized rows in groups of up to 16 and
    // computes a part of the output weights correctly only in whole groups.
    constexpr std::size_t group = 16;
    impl_->output = output;
    impl_->head.first = output.first / group * group;
    impl_->head.count =
        std::min(vocabulary, (output.first + output.count + group - 1) / group * group) - impl_->head.first;
    impl_->maximum_rows = maximum_rows;

    auto context = llama_context_default_params();
    context.output_start = static_cast<std::uint32_t>(impl_->head.first);
    context.output_count = static_cast<std::uint32_t>(impl_->head.count);
    // The begin token is one more than the context, but the last token of the
    // prefix is part of the rows.
    context.n_ctx = maximum_batch + static_cast<std::uint32_t>(options.maximum_context_tokens);
    context.n_batch = maximum_batch;
    context.n_ubatch = maximum_batch;
    context.n_seq_max = static_cast<std::uint32_t>(maximum_rows + 1);
    context.kv_unified = true;
    context.n_threads = options.cpu_threads;
    context.n_threads_batch = options.cpu_threads;
    impl_->context.reset(llama_init_from_model(impl_->model.get(), context));
    if (!impl_->context) throw std::runtime_error("llama cannot create a context on " + impl_->device.name);
}

LlamaRunner::~LlamaRunner() {
    // After a lost device ggml's cleanup throws in a destructor, which would
    // end the process. Leaking the dead context leaves the CPU to go on with.
    if (impl_->gpu && impl_->failed) {
        // Only what makes the cleanup throw is a reason to leak: work that was
        // submitted and can no longer be waited for.
        bool lost = !impl_->context;
        try {
            if (!lost) llama_synchronize(impl_->context.get());
        } catch (...) {
            lost = true;
        }
        if (lost) {
            static_cast<void>(impl_.release());
            return;
        }
    }
    save_pipelines();
}

const Device& LlamaRunner::device() const noexcept { return impl_->device; }

std::uint32_t LlamaRunner::batch_tokens() const noexcept { return llama_n_batch(impl_->context.get()); }

void LlamaRunner::share(std::span<const int> prefix) {
    try {
        impl_->share(prefix);
    } catch (...) {
        impl_->reset();
        throw;
    }
}

void LlamaRunner::run(std::span<const Row> rows, const Visitor& visit) {
    try {
        impl_->run(rows, visit);
    } catch (...) {
        impl_->reset();
        throw;
    }
}

void LlamaRunner::prepare() {
    if (!impl_->gpu) return;
    std::vector<std::uint32_t> sizes;
    for (std::uint32_t size = 1; size < 8; ++size) sizes.push_back(size);
    for (std::uint32_t size = 8; size <= batch_tokens(); size *= 2) sizes.push_back(size);
    std::size_t compiled = 0;
    for (const auto size : sizes) {
        for (const auto outputs : {1u, size}) {
            for (const bool full : {false, true}) {
                if (impl_->prepare(size, outputs, full, true, compiled) != GGML_STATUS_SUCCESS) {
                    impl_->failed = true;
                    throw std::runtime_error("the GPU cannot compile the model's pipelines");
                }
            }
        }
    }
}

std::size_t LlamaRunner::missing_pipelines(std::uint32_t tokens, std::uint32_t outputs) {
    std::size_t missing = 0;
    if (!impl_->gpu) return missing;
    for (const bool full : {false, true}) {
        const auto status = impl_->prepare(tokens, outputs, full, false, missing);
        if (status != GGML_STATUS_SUCCESS && status != GGML_STATUS_ABORTED)
            throw std::runtime_error("cannot look at the pipelines");
    }
    return missing;
}

void LlamaRunner::save_pipelines() noexcept {
    if (!impl_->gpu) return;
    using Save = void (*)(ggml_backend_dev_t);
    if (const auto save = reinterpret_cast<Save>(ggml_backend_reg_get_proc_address(
            ggml_backend_dev_backend_reg(impl_->gpu), "ggml_backend_vk_save_pipeline_cache"))) {
        save(impl_->gpu);
    }
}

}  // namespace llavon::typo
