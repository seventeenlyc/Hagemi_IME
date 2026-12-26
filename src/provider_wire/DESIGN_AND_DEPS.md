# HAGEMI-IME-001-PROVIDER-WIRE — 设计、依赖与返工说明（rework_count: 1）

- **任务 ID**：`HAGEMI-IME-001-PROVIDER-WIRE`
- **仓库与基线**：`seventeenlyc/Hagemi_IME`，`ai/HAGEMI-IME-001 @ a22e9595a04afe89074ef11a7d9300cb33dd871faa0198a2ab45ae6c0597d1c1`
- **隔离目录**：`src/provider_wire/`（未修改其他项目文件，未触碰 GitHub）
- **返工轮次**：`rework_count: 1`（唯一返工）
- **状态**：`待 QA 验证`

## 1. 官方 API 契约参考（核验日期：2026-12-26）

1. **OpenAI Chat Completions**
   - 文档 URL：`https://developers.openai.com/api/reference/resources/chat`
   - 核验日期：`2026-12-26`
   - 外层非执行元数据白名单：`id`、`object`（必须为 `"chat.completion"`）、`created`（非负整数）、`model`、`system_fingerprint`（string|null）、`service_tier`（string|null）、`usage`（仅允许 `prompt_tokens`、`completion_tokens`、`total_tokens`、`prompt_tokens_details`、`completion_tokens_details` 及有界非负整数字段）。
   - `choices[0]` 契约：`choices` 数组长度必须为 `1`；`index` 必填且必须为整数 `0`；`finish_reason` 必填且必须为 `"stop"`（拒绝 `length`、`content_filter`、`tool_calls`、`function_call` 等）；`logprobs` 如存在须为 `null`；`message.role` 必填且必须为 `"assistant"`；`message.content` 必填且为字符串；`message.refusal` 如存在须为 `null`（非 null 按 `RefusalRejected` 失败关闭）；拒绝 `tool_calls`、`function_call` 及未知字段。
2. **Gemini API `generateContent`**
   - 文档 URL：`https://aistudio.google.com/api-reference/generate-content`
   - 核验日期：`2026-12-26`
   - 外层非执行元数据白名单：`usageMetadata`（仅允许有界非负整数字段）、`modelVersion`、`responseId`、`promptFeedback`（含 `blockReason` 非空且非 `BLOCK_REASON_UNSPECIFIED` 时按 `SafetyBlocked` 失败关闭）。
   - `candidates[0]` 契约：`candidates` 数组长度必须为 `1`；`index` 在单候选响应中可省略（若存在必须为整数 `0`）；`finishReason` 必填且必须为 `"STOP"`（拒绝 `MAX_TOKENS`、`SAFETY`、`RECITATION`、`BLOCKLIST`、`PROHIBITED_CONTENT`、`SPII` 等）；`safetyRatings` 中任一项 `blocked == true` 时按 `SafetyBlocked` 失败关闭；`content.role` 可省略（若存在必须为 `"model"`）；`content.parts` 长度必须为 `1` 且仅含字符串字段 `text`（拒绝 `functionCall`、`functionResponse`、`executableCode`、`codeExecutionResult` 及未知字段）。

## 2. JSON 依赖锁定（保持不变）

- **选型**：`nlohmann/json` **`v3.12.0`**
- **发布页**：`https://github.com/nlohmann/json/releases`（commit `55f9368`，`2025-04-11`）
- **单头文件 `json.hpp` SHA-256**：`aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63`（已由 QA 实测一致）
- **许可证**：MIT License（`https://github.com/nlohmann/json/blob/develop/LICENSE.MIT`），兼容项目 `GPL-3.0`。
- `CMakeLists.txt` 保持 `find_package(nlohmann_json 3.12.0 EXACT CONFIG REQUIRED)`，严禁隐式 `FetchContent` 或联网下载。

## 3. 返工修复清单逐项说明

1. **SAX 真类型栈与预算限制**：`detail::StrictBoundsSax` 维护 `object`/`array` 栈帧，仅在 `Array` 帧直接值出现时计数数组元素（修复此前将对象字段和子孙节点误算作数组元素导致 `multiple choices rejected` 失败的缺陷）；逐对象使用 `unordered_set` 拒绝重复键（包含 JSON 转义等价键，如 `candidates` 与 `\u0063andidates`）；限制总键数（128）、总值数（256）、每对象成员数（24）、每数组元素数（16）、深度（8）、字符串数（96）、单字符串字节（2048）与响应总字节（16384）。深度测试改为合法嵌套 JSON `{"a":{"a":...}}`。所有键查询改用 `find_field()` 判空，严禁裸调 `.at()`，消除 `out_of_range` 等异常逃逸。
2. **严格结束原因、角色、索引与整包候选校验**：仅接受 OpenAI `finish_reason="stop"` / `role="assistant"` / `index=0` 及 Gemini `finishReason="STOP"` / 可选 `role="model"` / 可选 `index=0`；拒绝 `length`、`MAX_TOKENS`、`SAFETY`、`content_filter`、`refusal`、工具与函数调用及缺失字段。`validate_and_dedup_candidates()` 对合法空 `candidates: []` 返回 `Ok` + 0 条；若任一候选含非法 UTF-8、控制字符、BiDi/不可见格式字符、纯空白或超长，整包失败关闭返回 `InvalidCandidate` + 0 条；合法重复候选稳定去重；输出永远为纯文本，非命令。
3. **官方允许外层元数据与内部严格 Schema 分离**：新增基于官方 API 文档的合成完整响应 fixture（含 `id`/`object`/`created`/`model`/`usage` 及 `usageMetadata`/`modelVersion`/`responseId`/`safetyRatings`），拒绝未知/可执行字段，`blocked: true` 或 `promptFeedback.blockReason` 失败关闭。
4. **请求构造与默认关闭云调用**：Gemini 请求增加显式 `systemInstruction` 要求输出 `{"candidates":[...]}` 并保留 `responseMimeType: "application/json"`；`model_id` 经校验后保留在 `WireRequestResult::model_id` 独立字段中，不在此处拼接路径；两者均有可配置且受限于 `[16, 256]` 的输出 token 预算（OpenAI `max_completion_tokens` / Gemini `maxOutputTokens`）；`cloud_calls_enabled` 默认为 `false`（未显式开启时返回 `CloudDisabled`）。关于凭据承诺已修正为：仅保证无凭据字段、不从凭据库读取、不记录原文，不对任意输入字符串内容做绝对承诺。
5. **回归测试与宏无副作用**：`REQUIRE` 先求值并缓存布尔结果避免重复求值副作用，且不受 `-DNDEBUG` 影响。完整覆盖 QA 复现的所有缺陷用例。

## 4. 构建与测试命令及实测结果

### 4.1 离线核心测试（沙箱 `g++ 12.2.0` 实测通过）

```bash
# Debug
g++ -std=c++17 -g -O0 -Wall -Wextra -Wpedantic -I. tests/test_provider_wire_core.cpp -o /tmp/test_pw_dbg && /tmp/test_pw_dbg

# Release (-DNDEBUG)
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -I. tests/test_provider_wire_core.cpp -o /tmp/test_pw_rel && /tmp/test_pw_rel

# UBSan
g++ -std=c++17 -g -O1 -fsanitize=undefined -fno-omit-frame-pointer -Wall -Wextra -Wpedantic -I. tests/test_provider_wire_core.cpp -o /tmp/test_pw_ubsan && /tmp/test_pw_ubsan
```

实测输出：
- Debug：`test_provider_wire_core: ALL CHECKS PASSED (Release-safe REQUIRE)`（退出码 `0`）
- Release（`-DNDEBUG`）：`test_provider_wire_core: ALL CHECKS PASSED (Release-safe REQUIRE)`（退出码 `0`）
- UBSan：`test_provider_wire_core: ALL CHECKS PASSED (Release-safe REQUIRE)`（退出码 `0`）

### 4.2 完整适配器测试（待豆龙在同版本 `nlohmann/json v3.12.0` 环境验证）

```bash
cmake -S src/provider_wire -B build/provider_wire-dbg -DCMAKE_BUILD_TYPE=Debug
cmake --build build/provider_wire-dbg
ctest --test-dir build/provider_wire-dbg --output-on-failure

cmake -S src/provider_wire -B build/provider_wire-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build/provider_wire-rel
ctest --test-dir build/provider_wire-rel --output-on-failure
```

## 5. 未验证范围声明

- 当前离线沙箱未安装 `cmake` 与 `nlohmann/json v3.12.0`，因此 `provider_wire_adapter.hpp` 与 `tests/test_provider_wire.cpp` 的 Debug / Release / UBSan 编译与运行结果 **尚未在本机实测**，需豆龙在同版本锁定依赖环境中独立重新编译并验证全部回归用例。
- 未包含 HTTP、真实网络调用、凭据库访问、密钥、麦克风、TSF、真实用户数据或 Agent/ASR/Live。


## 6. Integration QA / 豆龙接管修复（2026-12-26）
- 原 r1 核心 Debug/Release/UBSan 通过；完整适配器初次三配置测试均在 Gemini 指令断言失败：测试直接查找 JSON 编码正文中的未转义字符串。修复为解析请求并校验实际 systemInstruction 字段，而非降低断言。
- 补充 Gemini 常见有界 token modality 元数据及单个非 thought 文本 part 的可选不透明标记；禁止实际 thought 内容、工具和未知字段。不执行响应。限制 Gemini model 路径为单段（可带 models/ 前缀）、禁止点段；上下文最多 128 Unicode codepoint 和 256 bytes，拒绝额外不可见字符/非字符与不合法拼音分隔符。
- 独立合成完整响应、边界和 3000 组确定性字节扰动验证：错误必须无候选，合法结果始终限 0–3 条。完整 r1 回归与新断言均本地独立复测。
- 集成的依赖下载仅是显式构建准备步骤，运行阶段不联网。官方 v3.12.0 单头及 MIT 许可原文哈希已核验。CMake 必须指定单头路径并通过 SHA-256 校验（不自动下载、不接受不同版本）；之前的 find_package 说明为原交付历史。

```sh
python3 scripts/fetch_provider_json.py --output-dir build/provider-json
cmake -S src/provider_wire -B build-provider-wire -DCMAKE_BUILD_TYPE=Debug -DHAGEMI_PROVIDER_JSON_INCLUDE="$PWD/build/provider-json"
cmake --build build-provider-wire --config Debug
ctest --test-dir build-provider-wire -C Debug --output-on-failure
cmake -S src/provider_wire -B build-provider-wire-release -DCMAKE_BUILD_TYPE=Release -DHAGEMI_PROVIDER_JSON_INCLUDE="$PWD/build/provider-json"
cmake --build build-provider-wire-release --config Release
ctest --test-dir build-provider-wire-release -C Release --output-on-failure
```

这仍是离线、默认拒绝的协议层，不含真实 HTTP、凭据、Provider 实例连接或费用验证。模型特定兼容性、token 费用与实际响应须后续验证。
