# HostImport 语义 B owner 审批 brief

- 状态：**待 owner 书面批准，补丁未应用到任何组件、未更新 pin/submodule、未构造镜像、未执行设备操作。**
- 补丁：`metal/patches/adreno740-hostimport-semantic-b.patch`（134 行）
- 补丁 SHA-256：`f2f1ef2349046742c48a05c6b7eff9bdbc41fb130571d7d1551c2b40ac32c883`
- 目标源码 pin：`UniXNU/Adreno740` @ `2962e289c9690aeb668072c170679e6fb28bf8de`（tree `76d86591a0f060d619e12d6c99291af4718ebf59`）。Query/BoImport 与 AGX 外部方法 wrapper 实际位于共享 `Adreno740`；`AdrenoMetal` 组件 pin/submodule 保持不动。
- 对照方案：`metal/reports/hostimport-absorb-plan.md`（语义 B 与入口矩阵）。本次没有重新解释硬件能力，也没有修改 `AdrenoMetal` 的现有 patch/pin。

## 1. 改了什么

1. `NativeAdrenoABI.h`（仅注释，无布局/版本变化）
   - 明确 `NativeAdrenoParamsHostImport` 表示“当前外部方法连接可对其调用任务执行 BoImport”；核心、mailbox、直连 service 清零。
2. `NativeAdrenoUserClient.cpp`
   - `query()` 不再无条件加入 `NativeAdrenoParamsHostImport`；保留其余既有 flags 与 `max_bo_bytes` 计算。
   - 核心 `dispatch(16)` 保持 `kIOReturnUnsupported`，不因为 Query 改动而假装支持无 task 导入。
3. `NativeAdrenoUserClient.h`
   - 更新 `query()` 注释：核心只回答核心自身能保证的 flags；HostImport 由带 task 的 wrapper 在成功 Query 回复中声明。
4. `NativeAdrenoPublish.cpp`
   - `AGXDeviceUserClient::runTimed` 的 BoImport 分支与 Query 成功后处理共用同一能力条件：`live_ && !handoffOnly_ && !kernel_ && core_`，并要求当前存在调用任务（`current_task()`）；不满足时 16 拒绝、Query 回复保持 HostImport=0。
   - Query 仅在 `runCore` 成功返回且输出记录尺寸正确时，由 wrapper 置 `NativeAdrenoParamsHostImport`；direct selector 与 `{NTNL,1}` tunnel 都经过 `runTimed`，无需分支区分。
   - mailbox 轮询器直接调用 `runCore`，不经过该 Query 后处理；独立 `NativeAdrenoGpuClient` 直接调用核心 `dispatch`，两者都得到核心默认清零与 16 拒绝。
5. `tests/test_userclient.cpp`
   - 核心 Query 直接调用与 `dispatch(Query)` 均断言 `NativeAdrenoParamsHostImport == 0`。
   - 保留 `importBo()` 直接调用成功与 `dispatch(16)` 返回 `kIOReturnUnsupported` 的区分测试。
6. `tests/hostsim/host_gpu_service.cpp`
   - 将 hostsim 显式区分为 AGX-like 支持 profile（默认，保留此前 hostsim/Turnip 行为）与 `HOSTSIM_HOST_IMPORT=0` 不支持 profile；Query 的 HostImport 位只由 hostsim 自己的包装层声明，不继承核心 Query。

## 2. 为什么

- 修正现有矛盾：核心 `query()` 无条件宣称 HostImport，而核心 `dispatch(16)` 显式拒绝，mailbox 与独立 `NativeAdrenoGpuClient` 也无法执行 16。
- 采用语义 B 后，Query 回答的是“当前连接的入口能否为 calling task 导入”，而不是“核心 dispatch 是否有 16 case”。
- AGX wrapper 本来就持有 `current_task()` 并实现带 task 的 16 路径，因此由它在成功的 Query 回复上置位；核心/mailbox/独立 service 不再误报。
- 明确排除 `handoffOnly_` 与 `kernel_` 连接：这两类在 owner 单独决策前不得默认获得导入能力；若要放开，必须另案修改同一能力条件并补测试。

## 3. 失败模式与边界

- **Turnip 能力声明**：若 AGX wrapper 的 Query 后处理条件过严（例如 kernel/handoff 连接），这些连接的 Turnip 会关闭 `EXT_external_memory_host`；这是保守失败，不会虚假宣称支持。若过宽（例如漏掉 `current_task()` 或连接状态检查），会重新出现“Query 宣称可用但 16 失败”。
- **连接状态竞争**：Query 能力位在核心 Query 成功后在 `g.lock` 内按 `live_`/`handoffOnly_`/`kernel_`/task 判定；`clientClose` 置 `live_ = false` 后不会新置位。未 open、Query 失败、关闭中的连接不会得到成功 flags。
- **无 task 路径**：核心 `dispatch(16)` 仍返回 unsupported；wrapper BoImport 在 `current_task()` 为空时拒绝且不写输出；mailbox 与独立 service 的 16 仍不可达。
- **hostsim profile**：默认仍模拟 AGX-like 支持入口（保持此前 hostsim 行为）；需要负例时设置 `HOSTSIM_HOST_IMPORT=0`，该 profile 下 Query 清零、16 被核心拒绝。它不是硬件或真实内核 wrapper 的证明。
- **不改变的能力边界**：本补丁不实现 IOSurface 导入、GPU 映射、提交、渲染、呈现或桌面 GPU 加速；HostImport=1 只说明该连接具备调用 `importBo` 的入口路径，不保证参数、pin、资源或权限必然成功。
- **测试环境限制**：云端沙箱无 `Adreno740` 源码树、`UniXNU` 完整源码树、C++ 编译器与设备；本结果只有静态补丁检查与既有 Python 静态检查，没有内核编译或真机验证。

## 4. 测试与真实结果

在任务沙箱中执行：

```sh
# 1) 针对干净 Adreno740 pin 2962e28 的临时 worktree
git apply --check metal/patches/adreno740-hostimport-semantic-b.patch   # APPLY_CHECK_OK, rc=0
git apply metal/patches/adreno740-hostimport-semantic-b.patch
git diff --check                                                        # rc=0

# 2) 仓库内既有与新增静态检查
python3 metal/tests/check_evidence_boundaries.py                        # rc=0
python3 metal/tests/check_hostimport_semantic_b.py                      # rc=0

# 3) 临时拼出 AdrenoMetal(b25e48e + 现有 a730 patch) 与已应用语义 B 的 Adreno740，
#    运行既有 ABI 契约检查
UNIXNU=/tmp/checkroot/UniXNU python3 metal/tests/check_abi_contract.py  # rc=0
```

实际输出摘要：

- `APPLY_CHECK_OK`；`DIFF_CHECK_OK`；补丁 diffstat 为 6 files changed, 31 insertions(+), 9 deletions(-)。
- `check_abi_contract.py`：`PASS abi-enum`、`PASS dispatch`、`PASS sizes`、`PASS tunnel`、`PASS mirror`、`PASS profile-source`，四个既有 `GAP` 如实保留，`PASS abi-contract`。
- `check_evidence_boundaries.py`：4 类证据的硬件/Metal/IOSurface 成功标志均保持 `false`。
- 新增 `check_hostimport_semantic_b.py`：确认核心 Query 清除 HostImport、wrapper Query/16 共用 live/task/handoff/kernel 条件、独立 service 未被改动、host 测试期待核心清零。
- **未运行**：完整内核/镜像构建、`Adreno740` C++ host 测试编译（沙箱无编译器）、arm64 对象检查、任何真机或日志操作。

## 5. 回滚方式

- 本任务没有修改任何组件 pin、submodule、`unixnu.lock` 或 `components.toml`；在 owner 批准并应用到组件前，直接丢弃补丁即可。
- 若后续获批应用到 `Adreno740` 工作树/分支，回滚使用 `git apply -R metal/patches/adreno740-hostimport-semantic-b.patch`（或撤销对应提交）；不要用 force-push、rebase 或改写共享历史。
- 若获批后更新组件 pin，回滚同时恢复原组件 pin（当前 `2962e289c9690aeb668072c170679e6fb28bf8de`）并按集成流程复核。

## 6. 仍需 owner 书面批准的事项

1. 是否批准语义 B 作为 `NativeAdrenoParamsHostImport` 的正式契约，并批准将该补丁应用到 `Adreno740`（由组件/集成 owner 更新 pin 与构建窗口）。
2. 是否同意本补丁对 `kernel_` 与 `handoffOnly_` 连接默认不置 HostImport 且拒绝 16；若需要支持其一，需要单独批准新的能力条件与测试。
3. 是否接受当前 hostsim 的双 profile 方式（默认 AGX-like 支持；`HOSTSIM_HOST_IMPORT=0` 不支持）。
4. 在 owner 书面批准并完成真实组件应用、宿主测试与 S4 复核前，本补丁保持为待审批候选，不合并、不 push、不上设备。
