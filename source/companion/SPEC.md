# Near-miss typo suggestions for the Llavon Bopomofo IME — implementation spec

Goal: the user types ㄇㄟˋ for ㄇㄟˊ and the IME shows 我妹有錢. When the user pauses, a small hint
`妹有 → 沒有　Tab` appears; plain Tab applies it, anything else ignores it. Nothing is ever changed silently.

S = the work folder of that time. In this repo S/tf is `source/companion`, S/typo is `source/reference`, and S/build and S/dl are in `source/`.

| Path | What |
|---|---|
| S/ime_typo | the IME source, git repo; the frontend change goes here. |
| S/ime_typo/ipc/include/llavon-ipc/typo_protocol.hpp | FROZEN wire protocol (header-only) |
| S/ime_typo/frontend/src/core/suggestion.hpp | FROZEN frontend interfaces |
| S/tf/engine/typo_engine.hpp | FROZEN engine interface |
| S/tf | the companion program: engine/, server/, eval/, data/, third/llama |
| S/dl/src_imecore | ime-core source (BSD-2), reuse `src/engine/tokenizer.*`, `unicode_segmentation.hpp`, `bopomofo/`, `encoding_tables.cpp` etc. |
| S/dl/src_llama, S/dl/src_ggml | exact sources of the DLLs that are used, for reading only |
| S/tf/hint | the hint window and its pipe server, finished |
| S/tf/third/llama | inc/ (headers), *.lib (import libs), rt/ (the DLLs) |
| S/typo/base.py, lm.py | PyTorch reference of the algorithm; S/tf/data/golden.jsonl its answers |

"FROZEN" files may only be changed for a defect that makes the spec impossible.

## Why a separate companion
The installed service exe is not touched. `llavon-typo.exe` loads its own copy of the same GGUF and answers on its own pipe.
The frontend DLL only connects; it never launches anything. No pipe = the feature is silently off and typing is exactly as before.

## Build
* MSVC 14.44 (14.51 fails on an unrelated deprecation). `S/tf/fe.bat <x64|x86> <build-dir-name> <target...>` configures and builds
  frontend targets into S/build/<name>-<arch>; call from Git Bash as `cmd //c ".\\fe.bat x64 mybuild target1 target2"` in S/tf.
  Use your own build-dir name. Run tests with `ctest --test-dir`, or run the exe with LLAVON_IME_TABLES_DIR=S/ime_typo/ime-core/table.
* Companion: `S/tf/co.bat <build-dir-name> <target...>` (x64, static CRT, /W4 /WX, C++23) builds S/tf/CMakeLists.txt, which adds engine/, server/, eval/ when their CMakeLists.txt exist.
* Static prefix with reflect-cpp, yyjson, utf8cpp, ctre: S/build/prefix-x64 and -x86.
* Git Bash quirk: inside .bat files `find` may resolve to GNU find; use full paths. Never use a bare `find /c`.

## Companion: engine (S/tf/engine, S/tf/eval)
Prompt of the model: `<BOS> context <BPMF_START> composition <SEP_01> answer`; composition = per position a syllable token, or the character token for a fixed one.
Output characters are the tokens [32, 13431); all probabilities are log-softmax over exactly that range.

`analyse(context, entries)`:
1. Context = Tokenizer::tokenize_context, keep the last maximum_context_tokens. Entries become PaddingEntry{fixed, shown, reading}; use Tokenizer::encode_composition so literal runs (BPE) are right. An entry is *checkable* when it is not fixed, its reading is in the table, and `shown` is an output character. Only the last maximum_checked of them are hypothesised.
2. Mask stage. For every checkable slot i: feed `[BPMF_START] composition-with-<MASK>(id 10)-at-i [SEP_01] answer tokens before i`, where the answer is the SHOWN text, and take the logits after it. mask_margin(q) = logsumexp(chars of q) - logsumexp(chars of the typed reading), for every similar reading q. Keep the best `hypotheses` over all slots; remember q's best character.
3. Conversion stage. Row 0 is the typed composition, rows 1..k the hypotheses. Decode each greedily, constrained per slot to the characters of its reading, by draft verification: the draft is the shown text (with q's best character at i); all rows go in one batch; after a mismatch fix the first wrong slot and repeat with the unfinished rows (bounded number of rounds). Slots where row 0 differs from the shown text were changed by something the companion does not know (custom names, ranking preferences, a tuned model): keep the shown character there in every hypothesis.
4. Text stage. Score shown text and every hypothesis text as plain text after the context, all in ONE batch: sum of log P over output-character tokens; literal tokens are fed but not scored. text_margin = score(hypothesis) - score(shown).
5. Sort by text_margin.

Keep `<BOS> context` in sequence 0 across calls (re-use the longest common prefix, rewind otherwise) and share it with llama_memory_seq_cp under kv_unified=true; every other sequence is removed after use. Because logits after the last context token are needed, share all but the last prefix token and start every row with it. Split rows over several batches when they do not fit. After any backend failure the cache state must be reset so the next call is correct.

Context params: output_start/output_count restrict the head; the range must be widened to multiples of 16 rows (see `aligned_head` in src_imecore/src/engine/llama_backend.hpp and the comment there) and the extra logits ignored. No log text of llama/ggml on stdout; errors to stderr.
Libraries: ggml_backend_load_all_from_path(options.libraries) only, never the default search. Device: the discrete GPU with the most total memory, chosen through ggml device type/props; otherwise the CPU. Vulkan pipeline cache through the `ggml_backend_vk_set_pipeline_cache_directory` / `ggml_backend_vk_save_pipeline_cache` procs like src_imecore does, with options.pipeline_cache. For the CPU, do not set split_mode NONE with an empty device list (model loading fails). use_mmap=false.
Verify: vocabulary size equals the tokenizer's, finite logits.

ADDED after measuring: Similarity::Slip, a reading with one symbol more or less (S/tf/data/slips.json), with its own places (`slips`, 2) beside `hypotheses` and a higher threshold (`slip_extra`). Measured on S/tf/score (18088 cases): normal 6.0/+2.0, careful 8.0/+2.0, eager 4.5/+2.0.

ADDED in 0.3: Similarity::Same, typed right but converted to another character of the reading. The input method chooses from left to right and never sees what follows; the text stage does. The shown composition is one more row of the mask stage; its logits give log P(other character) - log P(shown one) for every character of every checkable reading. The best `same` (5) of all slots become hypotheses with places of their own. Their conversion keeps that character (`pinned`) and converts the rest again. No such hypothesis for a slot where the model wants another character than the shown one by more than device_noise: something else chose it. `decide` asks for `same` instead of `margin`, plus same_extra() for the pairs 的→地, 的→得 (-3.0) and 在→再 (-1.5), and takes the hypothesis with the largest text_margin - margin (Same: text_margin - what is asked of it); slip_extra and tail_extra have to be reached but do not lower the rank. Bopomofo symbols, which the table lists among the characters of some readings, are never suggested. Normal 2.5, careful 4.0, eager 2.0.

similar(r), apart from slips: exactly the relation in S/tf/data/similar.json (there the first tone is unmarked; in C++ it is a trailing space). Build it from rules (see neigh() in base.py), not from that file.
Table keys: look at S/ime_typo/ime-core/table/bopomofo_char.json and tokenizer-v2.json; characters of a reading that the tokenizer has no output token for are skipped.

eval/llavon-typo-eval.exe: `--model --tables --libraries [--cpu] [--cache DIR] --in cases.jsonl --out results.jsonl`.
Input line: {"id":..., "context":"", "readings":["ㄨㄛˇ", "ㄐㄧㄣ", "="...], "shown": null | "text"}; first tone unmarked; "=" means a fixed entry whose character is taken from "shown" (then shown must be given). shown null → convert() first.
Output line: {"id", "shown", "ms", "hyp":[{"index","reading","kind","mask","margin","text"}...]} with reading unmarked first tone. Flush progress to stderr only.

## Companion: server (S/tf/server) → llavon-typo.exe (GUI subsystem, no console)
* Checking goes through an abstract `Checker { virtual std::optional<Suggestion> check(const std::u16string& context, const std::vector<Entry>&, const Thresholds&) ; }` created by a factory, so that the pipe server is testable with a fake. The engine adapter lives in main.cpp only.
* Pipe `llavon::ipc::session_pipe_name(pipe_base_name)` through PipeListener/PipeSecurity from S/ime_typo/ipc (same access rules as the service; sandboxed hosts must be able to connect). Byte stream, protocol framing. Every process in which the user types Chinese keeps one connection open: support 128 clients, reject beyond that. A client may stay silent forever between messages, but once a message has started it must complete within 5 s. Invalid message → close that client only. One request at a time per client; checks are serialised over all clients.
* The model loads on a background thread; until it is ready, or while switched off, answer Status::Unavailable at once. After 15 minutes without a request release the model (and its GPU memory); the next request answers Unavailable and starts loading again. The frontend then asks again after 0.6, 1.2, 2.4 and 4.8 s as long as the check is still wanted, so the first sentence after a break gets its hint late rather than never. A failed load is retried no more often than once a minute. GPU failure at load or run → one retry on the CPU.
* Model: %ProgramData%\Llavon IME\models\<content of current.revision>\llavon-ime-v2-250m-Q4_K_M.gguf, resolved exactly like installed_base_model_path() in S/ime_typo/service/src/main.cpp. Tables: <Llavon install>\tables; install dir from `--llavon DIR`, else from the registration of the official input method, else %ProgramFiles%\Llavon IME. Libraries: the exe's own directory. Options for tests: --model --tables --libraries --pipe NAME --data DIR --cpu --no-tray.
* Settings in %LOCALAPPDATA%\Llavon Typo\settings.ini ([typo] enabled=1, sensitivity=normal|careful|eager, device=auto|cpu), written by the tray menu, read at start. Missing or broken values → defaults. Sensitivity picks a Thresholds value from one table in one place (numbers will be tuned later). Pipeline cache: %LOCALAPPDATA%\Llavon Typo\vulkan-cache.
* Tray icon (Traditional Chinese, Taiwan wording) with tooltip「近音糾錯」+ state; menu: 開啟近音糾錯 (check mark), 敏感度 ▸ 保守／標準／積極, 只用 CPU（不佔顯示卡） (check mark), 結束. Re-add the icon on TaskbarCreated. The icon is drawn at run time or embedded; no external file. DPI aware.
* One instance per session (named mutex); a second start exits quietly. `--quit` asks the running instance to exit and waits up to 10 s. Exits cleanly on WM_ENDSESSION/WM_QUERYENDSESSION. Process priority below normal.
* PRIVACY: the text being typed must never be written anywhere: no log of context, readings, characters or suggestions, not even in debug builds, no crash dump configuration. A small rotating log (≤256 KB) of start, device, load time, errors is fine: %LOCALAPPDATA%\Llavon Typo\log.txt.

## Frontend core (S/ime_typo/frontend: core/buffer.hpp, core/composition_host.hpp, core/composition_controller.*, tsf/key_router.*)
CompositionHost additionally derives from HintView (defaults keep old hosts compiling). CompositionController gets `set_suggestions(SuggestionBackend*)`, `on_suggestion(SuggestionResult)`, `bool tab_available(DocumentId) const`, `void take_tab(DocumentId, E2eTrace = {})`, `void dismiss_suggestion()`.

*Entries for a check* (`CompositionBuffer`): `fixed` when the entry has no reading, was manually selected, was decided through a hint before (accepted or undone; new flag on BopomofoPos), or is `chosen` although its reading has more than one character in the table (a custom name). Other entries, including `chosen` ones whose reading has a single character, are sent with their reading and shown character. No check when a syllable is unfinished, invalid or pending, with fewer than 2 or more than 64 entries, or when everything is fixed.

*When*: after a conversion (or a held-back one, once the list closes) leaves the composition settled, its preceding text is known, no candidate list is open, suggestions_allowed() is true, and this buffer revision has not been checked. At most one check is outstanding; `cancel()` on every user edit.

*A result* counts only if it answers the current check, nothing was edited since, no candidate list is open, index/size match and the entry is not fixed and its reading or character differs. Then, inside run_edit and after checking all that again, build the hint and call show_hint(); only if it returns true does the hint become live. The same (entry, reading) is offered at most twice.

*Hint text*: the changed span (smallest range covering all positions that differ; widened by one to the right, else left, when it is a single position and there is another) as `舊 → 新　Tab` (U+2192 with a normal space on each side, U+3000 before Tab). When the span is longer than 6 positions use the suggested position and one neighbour on each side. The hint is a promise: Tab gives exactly the announced text inside the span and changes nothing outside it. A suggestion whose changed neighbour is not a character of that neighbour's reading gives no hint.

*Any* key or event that changes content, caret, document, focus or opens the list, and every way a composition can end (commit, seal, discard, reset, document_closed, shutdown, backend loss) makes the hint disappear: hide_hint() is called and Tab has no effect any more. There must be no path on which a visible hint outlives its composition or Tab applies something that is not visible (tie hiding to the lifetime of the state rather than to remembering calls).

*Tab on a live hint*: replace the entry's reading with the suggested one (rebuild it through accept() symbol by symbol so table validation applies; if it does not become a complete syllable containing the character, do nothing), choose the suggested character so that later conversions keep it, NOT manually_selected, mark it decided, same id, new version, new revision. The other entries of the span that differ get the announced character chosen the same way. Everything is visible at once and nothing is converted again before the next edit. A key repeat of Tab (held down) does nothing. The training sample must end up with the corrected reading.
*Tab again* directly afterwards, before any other edit: restore all original entries (reading, candidates, choice), the corrected one marked decided so it is not suggested again, new version and revision, update(). An undo is offered once per accept. A newer live hint has priority over undo.
*Otherwise* Tab stays action::Ignore. Router: `KeyContext::tab_available`; only plain Tab (no Shift/Ctrl/Alt) and only with the list closed gives the new `action::TakeSuggestion`.

Enter never waits for a check and commits what is shown.

## Frontend worker (S/ime_typo/frontend/src/engine/typo_worker.hpp/.cpp)
`TypoWorker : SuggestionBackend`, ctor (post_to_ui like EngineWorker, result callback, Options{pipe_name, pause = 350 ms, reconnect = 5 s, answer_timeout = 2 s}). check()/cancel() never block, are called on the UI thread. One thread, started by the first check(). It waits until the newest request is `pause` old, connects if necessary (connect_service_pipe-like access and SQOS flags, never launching, at most one attempt per `reconnect`), sends, reads the bounded answer, and posts a result only if that request is still the newest and not cancelled. Context longer than maximum_context: the last part, not starting inside a surrogate pair. Timeout, invalid answer, wrong id or broken pipe → disconnect, no result. Destruction returns promptly in every state (connecting, waiting, reading from a stalled server) and no callback runs afterwards; follow the UiState/weak_ptr pattern in engine_worker.cpp. All overlapped I/O is finished before its OVERLAPPED goes away. Nothing may throw out of the thread or out of noexcept functions.

## Frontend integration (textService.*, candidateUiClient.*)
* TypoWorker created in start_engine_worker(), destroyed in stop_engine_worker() before ui_dispatcher_; failure to create it only disables the feature.
* suggestions_allowed: not for epochs in private_scopes_ that are private, not when the thread manager runs UI-less (TF_TMF_UIELEMENTENABLEDONLY), not while the text service has lost the foreground.
* (CHANGED: the service's popup truncates after four characters, so the companion draws the hint.) show_hint: runs inside the edit; measures the span with GetTextExt using the edit cookie like CandidateUiController::query_anchor_rect; shows it with `tsf::HintClient` (frontend/src/tsf/hint_client.hpp, finished and tested; protocol in ipc/include/llavon-ipc/typo_hint_protocol.hpp). Not while the candidate list is active. Any failure → false. CandidateUiClient stays untouched.
* hide_hint: HintClient::hide(), which closes the connection; the connection IS the hint.
* HintView (core/suggestion.hpp) additionally gets `virtual bool hint_visible() noexcept { return true; }` with the comment "Whether the hint of the last successful show_hint is on the screen right now."; TextService answers HintClient::visible(). CompositionController::tab_available() is false for a live hint that is not visible (the undo after an accepted hint does not need it), and take_tab() checks it again. This is part of the integration; add tests for it to suggestion_tests.cpp.
* Companion side: S/tf/hint (static library target `typo-hint`, finished and tested, build with co.bat) has `HintServer(pipe_name)` with set_enabled(). main.cpp owns one on `session_pipe_name(hint_pipe_base_name)` (with a private `--pipe NAME` it is `NAME-hint`), disabled together with the feature from the tray and destroyed at exit; a failure to create it is logged and leaves the program running. Wiring this into S/tf/server is part of the integration if the server part does not have it yet.
* dismiss_suggestion() on losing focus or foreground (both OnSetFocus overloads).
* perform(): action::TakeSuggestion.
* The left Shift change already in the tree stays. (Since 0.2: only when HKCU\Software\Llavon Typo, LeftShiftKeepsMode, is 1; see `typo_install.hpp`.)

## Data files (S/tf/data/*.tsv)
`domain<TAB>context<TAB>text<TAB>readings`, UTF-8, no header; readings separated by spaces, one per character of text, first tone unmarked, neutral tone as a trailing ˙, `=` for punctuation or Latin characters in text. Check with `python -I S/tf/data/validate.py FILE`.
